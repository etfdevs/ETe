/*
* Huge thanks to breadsticks! Wouldn't have been able to do any of this
* without his patience nor guidance.
*/

/* kindly adapted from XPC32 and breadsticks */

#include "client.h"
#include "../qcommon/cm_local.h"

// if you dare to exceed this...
#define MAX_FACE_VERTS 64
#define MIN_WALK_NORMAL 0.7f
#define MAX_VIS_BRUSH_CLUSTERS 4

typedef enum {
	TRIGGER_BRUSH = 0,
	CLIP_BRUSH,
	SLICK_BRUSH,
	NUM_VIS_BRUSH_TYPES
} visBrushType_t;

typedef struct {
	int numVerts;
	polyVert_t *verts;
	vec3_t mins;
	vec3_t maxs;
} visFace_t;

typedef struct visBrushNode_s {
	int numFaces;
	visFace_t *faces;

	vec3_t mins;
	vec3_t maxs;

	int numClusters;
	int clusters[MAX_VIS_BRUSH_CLUSTERS];
	qboolean pvsAlways;

	// Drawn in insertion order; the order has no effect on the result.
	struct visBrushNode_s *next;
} visBrushNode_t;

// Chunked bump allocator used for all visible-brush geometry.
// Blocks never move, so pointers into the arena stay valid for the whole
// map session; everything is bulk-freed on shutdown/map change.
#define VIS_ARENA_INITIAL_BLOCK	(64 * 1024)
#define VIS_ARENA_MAX_BLOCK		(8 * 1024 * 1024)
#define VIS_ARENA_ALIGNMENT		8

typedef struct visArenaBlock_s {
	struct visArenaBlock_s *next;
	size_t size;
	size_t used;
	// payload follows, aligned to VIS_ARENA_ALIGNMENT
} visArenaBlock_t;

typedef struct {
	visArenaBlock_t *head;
	visArenaBlock_t *tail;
	size_t totalSize;
	size_t totalUsed;
} visArena_t;

static visArena_t visArena;

static void *visArena_Alloc(visArena_t *arena, size_t size) {
	const size_t align = VIS_ARENA_ALIGNMENT;
	const size_t payload = (size + align - 1) & ~(align - 1);
	const size_t payloadOffset = (sizeof(visArenaBlock_t) + align - 1) & ~(align - 1);
	visArenaBlock_t *blk = arena->tail;
	byte *p;

	if (blk == NULL || blk->size - blk->used < payload) {
		size_t blkSize = payload;

		if (blk != NULL) {
			size_t grown = blk->size * 2;
			if (grown > VIS_ARENA_MAX_BLOCK)
				grown = VIS_ARENA_MAX_BLOCK;
			if (blkSize < grown)
				blkSize = grown;
		} else if (blkSize < VIS_ARENA_INITIAL_BLOCK) {
			blkSize = VIS_ARENA_INITIAL_BLOCK;
		}

		blk = Z_TagMalloc(payloadOffset + blkSize, TAG_GENERAL);
		if (blk == NULL)
			return NULL;
		blk->next = NULL;
		blk->size = blkSize;
		blk->used = 0;

		if (arena->tail != NULL)
			arena->tail->next = blk;
		else
			arena->head = blk;
		arena->tail = blk;
		arena->totalSize += blkSize;
	}

	p = (byte *)blk + payloadOffset + blk->used;
	blk->used += payload;
	arena->totalUsed += payload;
	return p;
}

static void visArena_FreeAll(visArena_t *arena) {
	visArenaBlock_t *blk = arena->head;
	while (blk != NULL) {
		visArenaBlock_t *next = blk->next;
		Z_Free(blk);
		blk = next;
	}
	arena->head = NULL;
	arena->tail = NULL;
	arena->totalSize = 0;
	arena->totalUsed = 0;
}


static void add_triggers(void);
static void add_clips(void);
static void add_slicks(void);
static void gen_visible_brush(int brushnum, const vec3_t origin, visBrushType_t type, const vec4_t color);
static qboolean intersect_planes(const cplane_t *p1, const cplane_t *p2, const cplane_t *p3, vec3_t p);
static qboolean point_in_brush(const vec3_t point, const cbrush_t *brush);
static int winding_cmp(const void *a, const void *b);
static void add_vert_to_face(visFace_t *face, int maxVerts, const vec3_t vert, const vec4_t color, const vec2_t tex_coords);
static float *get_uv_coords(vec2_t uv, const vec3_t vert, const vec3_t normal);
static void setup_frustum(const refdef_t *rd);
static void setup_pvs(const vec3_t vieworg);
static void compute_node_pvs(visBrushNode_t *node);
static qboolean node_in_pvs(const visBrushNode_t *node);
static qboolean cull_bounds(const vec3_t mins, const vec3_t maxs);
static qboolean bounds_in_frustum(const vec3_t mins, const vec3_t maxs);
static void draw(visBrushNode_t *brush, qhandle_t shader);
static void tc_vis_meminfo_f(void);


static visBrushNode_t *trigger_head = NULL;
static visBrushNode_t *clip_head = NULL;
static visBrushNode_t *slick_head = NULL;

static size_t visBrushTypeAlloc[NUM_VIS_BRUSH_TYPES];
static const char * const visBrushTypeNames[NUM_VIS_BRUSH_TYPES] = { "trigger", "clip", "slick" };
static qboolean tcVisMemInfoRegistered = qfalse;

static qboolean trigger_built = qfalse;
static qboolean clip_built = qfalse;
static qboolean slick_built = qfalse;

/* needed for winding_cmp */
static vec3_t w_center, w_normal, w_ref_vec;
static float w_ref_vec_len;

static cvar_t *triggers_draw;
static cvar_t *clips_draw;
static cvar_t *slicks_draw;

static cvar_t *trigger_shader_setting;
static cvar_t *clip_shader_setting;
static cvar_t *slick_shader_setting;

static qhandle_t trigger_shader;
static qhandle_t clip_shader;
static qhandle_t slick_shader;

static const vec4_t trigger_color = { 0, 128, 0, 255 };
static const vec4_t clip_color = { 128, 0, 0, 255 };
static const vec4_t clipweap_color       = { 96, 0, 96, 255 };
static const vec4_t clipweap_metal_color = { 37, 58, 61, 255 };
static const vec4_t clipweap_wood_color  = { 33, 33, 0, 255 };
static const vec4_t slick_color = { 0, 64, 128, 255 };

static cplane_t vis_frustum[6];
static const byte *vis_pvs;

void tc_vis_shutdown(void) {
	if ( tcVisMemInfoRegistered ) {
		Cmd_RemoveCommand( "tcVisMemInfo" );
		tcVisMemInfoRegistered = qfalse;
	}

	visArena_FreeAll(&visArena);
	Com_Memset(visBrushTypeAlloc, 0, sizeof(visBrushTypeAlloc));

	trigger_head = NULL;
	clip_head = NULL;
	slick_head = NULL;

	trigger_built = qfalse;
	clip_built = qfalse;
	slick_built = qfalse;

	trigger_shader = 0;
	clip_shader = 0;
	slick_shader = 0;
	vis_pvs = NULL;
}

void tc_vis_init(void) {
	tc_vis_shutdown();

	if (!tcVisMemInfoRegistered) {
		Cmd_AddCommand("tcVisMemInfo", tc_vis_meminfo_f);
		tcVisMemInfoRegistered = qtrue;
	}

	triggers_draw = Cvar_Get("r_drawTriggers", "0", CVAR_ARCHIVE_ND | CVAR_CHEAT);
	clips_draw = Cvar_Get("r_drawClips", "0", CVAR_ARCHIVE_ND | CVAR_CHEAT);
	slicks_draw = Cvar_Get("r_drawSlicks", "0", CVAR_ARCHIVE_ND | CVAR_CHEAT);

	trigger_shader_setting = Cvar_Get("r_drawTriggersShader", "<tcRender>", CVAR_ARCHIVE_ND | CVAR_LATCH);
	clip_shader_setting = Cvar_Get("r_drawClipsShader", "<tcRender>", CVAR_ARCHIVE_ND | CVAR_LATCH);
	slick_shader_setting = Cvar_Get("r_drawSlicksShader", "<tcRender>", CVAR_ARCHIVE_ND | CVAR_LATCH);

	trigger_shader = re.RegisterShader(trigger_shader_setting->string);
	clip_shader = re.RegisterShader(clip_shader_setting->string);
	slick_shader = re.RegisterShader(slick_shader_setting->string);

	// Most players never enable these debug overlays. Build them lazily on
	// first use instead of doing brush intersection work on every map load.
	if (triggers_draw->integer) {
		add_triggers();
		trigger_built = qtrue;
	}
	if (clips_draw->integer) {
		add_clips();
		clip_built = qtrue;
	}
	if (slicks_draw->integer) {
		add_slicks();
		slick_built = qtrue;
	}
}

void tc_vis_render(const refdef_t *rd) {
	if ( cls.glconfig.vidWidth == 0 || (Key_GetCatcher() & KEYCATCH_UI) )
		return;

	if ( !cls.rendererStarted || !re.RegisterShader || !re.AddPolyToScene || !re.IsMainScene )
		return;

	if ( (rd->x != 0 || rd->y != 0) ||
		(rd->rdflags & RDF_NOWORLDMODEL) ||
		(rd->rdflags & RDF_SKYBOXPORTAL) ||
		(rd->rdflags & RDF_DRAWINGSKY) )
		return;

	if ( !re.IsMainScene() )
		return;

	if ( !triggers_draw->integer && !clips_draw->integer && !slicks_draw->integer )
		return;

	setup_frustum(rd);
	setup_pvs(rd->vieworg);

	if (triggers_draw->integer) {
		if (!trigger_built) {
			add_triggers();
			trigger_built = qtrue;
		}
		draw(trigger_head, trigger_shader);
	}
	if (clips_draw->integer) {
		if (!clip_built) {
			add_clips();
			clip_built = qtrue;
		}
		draw(clip_head, clip_shader);
	}
	if (slicks_draw->integer) {
		if (!slick_built) {
			add_slicks();
			slick_built = qtrue;
		}
		draw(slick_head, slick_shader);
	}
}

static void tc_vis_meminfo_f(void) {
	int i, blocks = 0;
	size_t totalBrushes = 0;
	visArenaBlock_t *blk;

	for (blk = visArena.head; blk != NULL; blk = blk->next)
		blocks++;

	Com_Printf("visible brush geometry:\n");
	for (i = 0; i < NUM_VIS_BRUSH_TYPES; i++) {
		Com_Printf("%9zu bytes (%6.2f MB) in %s brushes\n", visBrushTypeAlloc[i], visBrushTypeAlloc[i] / (1024.0 * 1024.0), visBrushTypeNames[i]);
		totalBrushes += visBrushTypeAlloc[i];
	}
	Com_Printf("%9zu bytes (%6.2f MB) total in visible brushes\n", totalBrushes, totalBrushes / (1024.0 * 1024.0));
	Com_Printf("\n");
	Com_Printf("%9zu bytes (%6.2f MB) total arena\n", visArena.totalSize, visArena.totalSize / (1024.0 * 1024.0));
	Com_Printf("%9zu bytes (%6.2f MB) arena used\n", visArena.totalUsed, visArena.totalUsed / (1024.0 * 1024.0));
	Com_Printf("%9zu bytes (%6.2f MB) arena unused\n", visArena.totalSize - visArena.totalUsed, (visArena.totalSize - visArena.totalUsed) / (1024.0 * 1024.0));
	Com_Printf("%i arena blocks\n", blocks);
}

// ripped from breadsticks
static void add_triggers(void) {
	const char *entities = cm.entityString;
	for (;; ) {
		qboolean is_trigger = qfalse;
		int model = -1;
		vec3_t origin = { 0 };
		const char *token;

		token = COM_Parse(&entities);
		if (!entities)
			break;

		if (token[0] != '{')
			Com_Error(ERR_DROP, "map is borked\n");

		for (;;)
		{
			token = COM_Parse(&entities);

			if (token[0] == '}')
				break;

			if (!Q_stricmp(token, "model")) {
				token = COM_Parse(&entities);
				if (token[0] == '*')
					model = atoi(token + 1);
			}

			if (!Q_stricmp(token, "classname")) {
				token = COM_Parse(&entities);
				is_trigger = !!Q_stristr(token, "trigger");
			}

			if (!Q_stricmp(token, "origin")) {
				token = COM_Parse(&entities);
				sscanf(token, "%f %f %f", &origin[0], &origin[1], &origin[2]);
			}
		}

		if (is_trigger && model > 0 && model < cm.numSubModels) {
			const cLeaf_t *leaf = &cm.cmodels[model].leaf;
			int i;
			for (i = 0; i < leaf->numLeafBrushes; i++) {
				gen_visible_brush(cm.leafbrushes[leaf->firstLeafBrush + i], origin, TRIGGER_BRUSH, trigger_color);
			}
		}
	}
}

static void add_clips(void) {
	int i, s;
	for (i = 0; i < cm.numBrushes; i++) {
		const cbrush_t *brush = &cm.brushes[i];
		if (!brush->numsides)
			continue;
		// need to exclude ladders here explicitly since common/ladder is also CONTENTS_PLAYERCLIP
		if ((brush->contents & CONTENTS_PLAYERCLIP) && !(brush->sides->surfaceFlags & SURF_LADDER)) {
			gen_visible_brush(i, vec3_origin, CLIP_BRUSH, clip_color);
		}
		// this should match weaponclips, although it might also match other shaders.
		// weaponclips don't have a specific content/surfaceparm, so in reality this is just a hack
		// to match parameters used in weaponclip shaders
		for (s = 0; s < brush->numsides; s++)
		{
			const cbrushside_t *side = &brush->sides[s];
			if (!(brush->contents & CONTENTS_SOLID) || (side->surfaceFlags & SURF_SLICK))
			{
				continue;
			}
			if ((side->surfaceFlags & SURF_NODRAW) && (side->surfaceFlags & SURF_NOMARKS) && (brush->contents & CONTENTS_TRANSLUCENT))
			{
				// weaponclip found, see if its metal, wood or other
				if (side->surfaceFlags & SURF_METAL)
				{
					gen_visible_brush(i, vec3_origin, CLIP_BRUSH, clipweap_metal_color);
					break;
				}
				else if (side->surfaceFlags & SURF_WOOD)
				{
					gen_visible_brush(i, vec3_origin, CLIP_BRUSH, clipweap_wood_color);
					break;
				}
				else
				{
					gen_visible_brush(i, vec3_origin, CLIP_BRUSH, clipweap_color);
					break;
				}
			}
		}
	}
}

static ID_INLINE qboolean angleSlick(const cplane_t *plane) {
	return (plane->normal[2] < MIN_WALK_NORMAL && plane->normal[2] > 0);
}

static void add_slicks(void) {
	int i, s;
	for (i = 0; i < cm.numBrushes; i++) {
		const cbrush_t *brush = &cm.brushes[i];
		if (!(brush->contents & CONTENTS_SOLID)) {
			continue;
		}
		for (s = 0; s < brush->numsides; s++) {
			const cbrushside_t *side = &brush->sides[s];
			if ((side->surfaceFlags & SURF_SLICK) ||
			    (!(side->surfaceFlags & SURF_NODRAW) && !(side->surfaceFlags & SURF_SKY) && angleSlick(side->plane))) {
				gen_visible_brush(i, vec3_origin, SLICK_BRUSH, slick_color);
				break;
			}
		}
	}
}

static void gen_visible_brush(int brushnum, const vec3_t origin, visBrushType_t type, const vec4_t color) {
	int i, sideCap;
	const cbrush_t *brush = &cm.brushes[brushnum];
	visBrushNode_t *node;
	visBrushNode_t **head = NULL;
	size_t facesSize, vertsSize, allocSize;
	polyVert_t *vertPool;
	int validFaces = 0;

	if ( !brush->numsides )
		return;

	sideCap = brush->numsides;
	if (sideCap > MAX_FACE_VERTS)
		sideCap = MAX_FACE_VERTS;
	if (sideCap < 3)
		sideCap = 3;

	facesSize = (size_t)brush->numsides * sizeof(visFace_t);
	vertsSize = (size_t)brush->numsides * sideCap * sizeof(polyVert_t);
	allocSize = sizeof(*node) + facesSize + vertsSize;
	node = visArena_Alloc(&visArena, allocSize);
	if (!node)
		return;
	visBrushTypeAlloc[type] += allocSize;
	node->numFaces = brush->numsides;
	node->faces = (visFace_t *)(node + 1);
	vertPool = (polyVert_t *)((byte *)node->faces + facesSize);
	for (i = 0; i < node->numFaces; i++) {
		node->faces[i].numVerts = 0;
		node->faces[i].verts = vertPool + (size_t)i * sideCap;
	}

	for (i = 0; i < brush->numsides; i++) {
		const cplane_t *p1 = brush->sides[i].plane;
		int j;
		for (j = i + 1; j < brush->numsides; j++) {
			const cplane_t *p2 = brush->sides[j].plane;
			int k;
			for (k = j + 1; k < brush->numsides; k++) {
				vec3_t p, v1, v2, v3;
				vec2_t uv;
				const cplane_t *p3 = brush->sides[k].plane;
				if (!intersect_planes(p1, p2, p3, p))
					continue;

				if (!point_in_brush(p, brush))
					continue;

				// translate point to be relative to provided origin
				// looking at you FM
				VectorAdd(p, origin, p);

				// fix z-fighting by slightly moving vertices outwards
				VectorScale(p1->normal, .0625f, v1);
				VectorScale(p2->normal, .0625f, v2);
				VectorScale(p3->normal, .0625f, v3);
				VectorAdd(p, v1, v1);
				VectorAdd(p, v2, v2);
				VectorAdd(p, v3, v3);

				if (type != SLICK_BRUSH || (brush->sides->surfaceFlags & SURF_SLICK) || angleSlick(p1))
					add_vert_to_face(&node->faces[i], sideCap, v1, color, get_uv_coords(uv, p, p1->normal));
				if (type != SLICK_BRUSH || (brush->sides->surfaceFlags & SURF_SLICK) || angleSlick(p2))
					add_vert_to_face(&node->faces[j], sideCap, v2, color, get_uv_coords(uv, p, p2->normal));
				if (type != SLICK_BRUSH || (brush->sides->surfaceFlags & SURF_SLICK) || angleSlick(p3))
					add_vert_to_face(&node->faces[k], sideCap, v3, color, get_uv_coords(uv, p, p3->normal));
			}
		}
	}

	// winding
	ClearBounds(node->mins, node->maxs);
	for (i = 0; i < node->numFaces; i++) {
		int j;
		visFace_t *face = &node->faces[i];
		if (!face->numVerts)
			continue;
		VectorCopy(brush->sides[i].plane->normal, w_normal);
		VectorClear(w_center);
		ClearBounds(face->mins, face->maxs);
		for (j = 0; j < face->numVerts; j++) {
			VectorAdd(w_center, face->verts[j].xyz, w_center);
			AddPointToBounds(face->verts[j].xyz, face->mins, face->maxs);
		}
		VectorScale(w_center, 1.0f / face->numVerts, w_center);
		VectorSubtract(face->verts[0].xyz, w_center, w_ref_vec);
		w_ref_vec_len = VectorLength(w_ref_vec);
		if (face->numVerts >= 2)
			qsort(face->verts, face->numVerts, sizeof(face->verts[0]), winding_cmp);
		if (face->numVerts >= 3) {
			validFaces++;
			AddPointToBounds(face->mins, node->mins, node->maxs);
			AddPointToBounds(face->maxs, node->mins, node->maxs);
		}
	}

	if (!validFaces)
		return;

	compute_node_pvs(node);

	switch (type)
	{
	case TRIGGER_BRUSH:
		head = &trigger_head;
		break;
	case CLIP_BRUSH:
		head = &clip_head;
		break;
	case SLICK_BRUSH:
		head = &slick_head;
		break;
	};
	assert(head);
	node->next = *head;
	*head = node;
}

static qboolean intersect_planes(const cplane_t *p1, const cplane_t *p2, const cplane_t *p3, vec3_t p) {
	// thanks Real-Time Collision Detection
	int i;
	vec3_t u, v;
	float denom;
	CrossProduct(p2->normal, p3->normal, u);
	denom = DotProduct(p1->normal, u);

	// brushes with non-AA planes + AA bevel planes create invalid intersections
	// EPSILON 1e-5 too small => 1e-3
	if (fabsf(denom) < 1e-3)
		return qfalse;

	for (i = 0; i < 3; i++)
		p[i] = p3->dist * p2->normal[i] - p2->dist * p3->normal[i];

	CrossProduct(p1->normal, p, v);
	VectorMA(v, p1->dist, u, p);
	VectorScale(p, 1.0f / denom, p);
	return qtrue;
}

static qboolean point_in_brush(const vec3_t point, const cbrush_t *brush) {
	int i;
	for (i = 0; i < brush->numsides; i++) {
		const float d = DotProduct(point, brush->sides[i].plane->normal);
		// brushes with non-AA planes + AA bevel planes create too many intersections
		// EPSILON 1e-1 too big => 1e-3
		if (d - brush->sides[i].plane->dist > 1e-3)
			return qfalse;
	}
	return qtrue;
}

// This function was initially supposed to obtain the ccw angle from w_ref_vec
// for ac and bc and compare them. However, we don't really need the exact angle.
// We just need to know which point lies further ccw relative to the ref.
// So a linear substitute is instead used to preserve the monotone decrease of acos.
static int winding_cmp(const void *a, const void *b) {
	vec3_t ac, bc, n1, n2;

	float proj_ac, proj_bc;
	float a_diff, b_diff;

	VectorSubtract(((polyVert_t *)a)->xyz, w_center, ac);
	VectorSubtract(((polyVert_t *)b)->xyz, w_center, bc);

	proj_ac = DotProduct(ac, w_ref_vec) / VectorLength(ac);
	proj_bc = DotProduct(bc, w_ref_vec) / VectorLength(bc);

	a_diff = w_ref_vec_len - proj_ac;
	b_diff  = w_ref_vec_len - proj_bc;

	// todo: get rid of cross products
	CrossProduct(ac, w_ref_vec, n1);
	CrossProduct(bc, w_ref_vec, n2);

	if (DotProduct(n1, w_normal) < 0)
		a_diff = 4.f * w_ref_vec_len - a_diff;
	if (DotProduct(n2, w_normal) < 0)
		b_diff = 4.f * w_ref_vec_len - b_diff;

	if (a_diff < b_diff)
		return -1;
	if (a_diff > b_diff)
		return 1;

	return 0;
}

static void add_vert_to_face(visFace_t *face, int maxVerts, const vec3_t vert, const vec4_t color, const vec2_t tex_coords) {
	int i;
	if (face->numVerts >= maxVerts)
		return;

	// Plane triples can produce the same corner more than once when a brush
	// has bevel/duplicate planes. Keep the generated faces free of duplicates.
	for (i = 0; i < face->numVerts; i++) {
		if (fabsf(face->verts[i].xyz[0] - vert[0]) < 1e-3f &&
			fabsf(face->verts[i].xyz[1] - vert[1]) < 1e-3f &&
			fabsf(face->verts[i].xyz[2] - vert[2]) < 1e-3f)
			return;
	}

	VectorCopy(vert, face->verts[face->numVerts].xyz);
	face->verts[face->numVerts].modulate.rgba[0] = color[0];
	face->verts[face->numVerts].modulate.rgba[1] = color[1];
	face->verts[face->numVerts].modulate.rgba[2] = color[2];
	face->verts[face->numVerts].modulate.rgba[3] = color[3];
	face->verts[face->numVerts].st[0] = tex_coords[0];
	face->verts[face->numVerts].st[1] = tex_coords[1];
	face->numVerts++;
}

static float *get_uv_coords(vec2_t uv, const vec3_t vert, const vec3_t normal) {
	const float x = fabsf(normal[0]), y = fabsf(normal[1]), z = fabsf(normal[2]);
	if (x >= y && x >= z) {
		uv[0] = -vert[1] / 32.f;
		uv[1] = -vert[2] / 32.f;
	}
	else if (y > x && y >= z) {
		uv[0] = -vert[0] / 32.f;
		uv[1] = -vert[2] / 32.f;
	}
	else {
		uv[0] = -vert[0] / 32.f;
		uv[1] = -vert[1] / 32.f;
	}

	return uv;
}

/*
================
setup_frustum

Builds a conservative culling frustum from the refdef passed to
trap_R_RenderScene. tc_vis_render runs before RE_RenderScene, so the
renderer's tr.viewParms.frustum still belongs to the previous scene
(possibly a HUD/grenade scene).
================
*/
static void setup_frustum(const refdef_t *rd) {
	int i;
	float fovX = rd->fov_x;
	float fovY = rd->fov_y;
	float halfX, halfY, sinX, cosX, sinY, cosY;

	if (fovX < 1.0f)
		fovX = 1.0f;
	else if (fovX > 179.0f)
		fovX = 179.0f;
	if (fovY < 1.0f)
		fovY = 1.0f;
	else if (fovY > 179.0f)
		fovY = 179.0f;

	halfX = fovX * (M_PI / 360.0f);
	halfY = fovY * (M_PI / 360.0f);
	sinX = sinf(halfX);
	cosX = cosf(halfX);
	sinY = sinf(halfY);
	cosY = cosf(halfY);

	VectorScale(rd->viewaxis[0], sinX, vis_frustum[0].normal);
	VectorMA(vis_frustum[0].normal, cosX, rd->viewaxis[1], vis_frustum[0].normal);
	VectorScale(rd->viewaxis[0], sinX, vis_frustum[1].normal);
	VectorMA(vis_frustum[1].normal, -cosX, rd->viewaxis[1], vis_frustum[1].normal);

	VectorScale(rd->viewaxis[0], sinY, vis_frustum[2].normal);
	VectorMA(vis_frustum[2].normal, cosY, rd->viewaxis[2], vis_frustum[2].normal);
	VectorScale(rd->viewaxis[0], sinY, vis_frustum[3].normal);
	VectorMA(vis_frustum[3].normal, -cosY, rd->viewaxis[2], vis_frustum[3].normal);

	for (i = 0; i < 4; i++) {
		vis_frustum[i].type = PLANE_NON_AXIAL;
		vis_frustum[i].dist = DotProduct(rd->vieworg, vis_frustum[i].normal);
	}

	// Keep the far plane loose; the renderer computes its own dynamic far clip.
	VectorScale(rd->viewaxis[0], -1.0f, vis_frustum[4].normal);
	vis_frustum[4].type = PLANE_NON_AXIAL;
	vis_frustum[4].dist = DotProduct(rd->vieworg, vis_frustum[4].normal) - MAX_WORLD_COORD;

	VectorCopy(rd->viewaxis[0], vis_frustum[5].normal);
	vis_frustum[5].type = PLANE_NON_AXIAL;
	vis_frustum[5].dist = DotProduct(rd->vieworg, vis_frustum[5].normal) + 1.0f;

	for (i = 0; i < 6; i++) {
		SetPlaneSignbits(&vis_frustum[i]);
	}
}

static void setup_pvs(const vec3_t vieworg) {
	int leafnum = CM_PointLeafnum(vieworg);
	if (leafnum >= 0 && leafnum < cm.numLeafs) {
		vis_pvs = CM_ClusterPVS(CM_LeafCluster(leafnum));
	} else {
		vis_pvs = cm.novis;
	}
	if (!vis_pvs)
		vis_pvs = cm.novis;
}

static void compute_node_pvs(visBrushNode_t *node) {
	int leafs[16];
	int lastLeaf = 0;
	int count, i, j;

	node->numClusters = 0;
	node->pvsAlways = qfalse;

	count = CM_BoxLeafnums(node->mins, node->maxs, leafs, ARRAY_LEN(leafs), &lastLeaf);
	if (count <= 0 || count >= ARRAY_LEN(leafs)) {
		node->pvsAlways = qtrue;
		return;
	}

	for (i = 0; i < count; i++) {
		int cluster = CM_LeafCluster(leafs[i]);
		if (cluster < 0)
			continue;
		if (cluster >= cm.numClusters) {
			node->pvsAlways = qtrue;
			return;
		}
		for (j = 0; j < node->numClusters; j++) {
			if (node->clusters[j] == cluster)
				break;
		}
		if (j < node->numClusters)
			continue;
		if (node->numClusters >= MAX_VIS_BRUSH_CLUSTERS) {
			node->pvsAlways = qtrue;
			return;
		}
		node->clusters[node->numClusters++] = cluster;
	}

	if (node->numClusters == 0)
		node->pvsAlways = qtrue;
}

static qboolean node_in_pvs(const visBrushNode_t *node) {
	int i;
	if (node->pvsAlways || !vis_pvs)
		return qtrue;

	for (i = 0; i < node->numClusters; i++) {
		const int cluster = node->clusters[i];
		if (vis_pvs[cluster >> 3] & (1 << (cluster & 7)))
			return qtrue;
	}
	return qfalse;
}

static qboolean cull_bounds(const vec3_t mins, const vec3_t maxs) {
	int i;
	for (i = 0; i < 6; i++) {
		if (BoxOnPlaneSide(mins, maxs, &vis_frustum[i]) == 2)
			return qtrue;
	}
	return qfalse;
}

static qboolean bounds_in_frustum(const vec3_t mins, const vec3_t maxs) {
	int i;
	for (i = 0; i < 6; i++) {
		if (BoxOnPlaneSide(mins, maxs, &vis_frustum[i]) != 1)
			return qfalse;
	}
	return qtrue;
}

static void draw(visBrushNode_t *brush, qhandle_t shader) {
	while (brush) {
		visBrushNode_t *node = brush;
		qboolean allInside;
		int i;
		brush = brush->next;

		if (!node_in_pvs(node))
			continue;
		if (cull_bounds(node->mins, node->maxs))
			continue;

		allInside = bounds_in_frustum(node->mins, node->maxs);
		for (i = 0; i < node->numFaces; ++i) {
			const visFace_t *face = &node->faces[i];
			if (face->numVerts < 3)
				continue;
			if (!allInside && cull_bounds(face->mins, face->maxs))
				continue;
			re.AddPolyToScene(shader, face->numVerts, face->verts);
		}
	}
}
