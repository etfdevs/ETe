/*
===========================================================================

Wolfenstein: Enemy Territory GPL Source Code
Copyright (C) 1999-2010 id Software LLC, a ZeniMax Media company.

This file is part of the Wolfenstein: Enemy Territory GPL Source Code.

===========================================================================
*/

#include "tr_local.h"

/*
==============================================================================

Renderer-side support for the client-owned Nuklear UI.

UI textures are plain RGBA Vulkan images owned by this file. They are not
registered in the world image hash, so replacing the font atlas/cursor (for
example after changing the UI scale) can delete the old textures immediately.

The client hands the renderer a renderer-agnostic indexed triangle batch with
per-command texture and scissor rectangles. Drawing uses the generic
single-texture pipeline with vertex colors, matching the OpenGL fixed-function
UI pass.

==============================================================================
*/

#define MAX_UI_TEXTURES 8
#define UI_MAX_VERTICES 32768
#define UI_MAX_BATCH_VERTEXES ( SHADER_MAX_VERTEXES - 1 )

typedef struct {
	image_t		image;
	char		name[MAX_QPATH];
	qboolean	active;
} uiTexture_t;

static uiTexture_t s_uiTextures[MAX_UI_TEXTURES];
static int s_uiGeneration;
static uint32_t s_uiPipeline = ~0U;
static int s_uiVertMap[UI_MAX_VERTICES];
static qboolean s_uiVertMapInit;

uint32_t VK_PushUniform( const vkUniform_t *uniform );

/*
==============
R_UI_DestroyTextureSlot

Destroys the Vulkan image/view for a slot. The descriptor set is kept so the
same slot can be reused without exhausting the descriptor pool; the caller
must make sure the GPU is idle first.
==============
*/
static void R_UI_DestroyTextureSlot( uiTexture_t *slot ) {
	if ( slot->image.handle == VK_NULL_HANDLE && slot->image.view == VK_NULL_HANDLE ) {
		slot->active = qfalse;
		return;
	}

	if ( vk.device != VK_NULL_HANDLE ) {
		vk_destroy_image_resources( &slot->image.handle, &slot->image.view );
	} else {
		slot->image.handle = VK_NULL_HANDLE;
		slot->image.view = VK_NULL_HANDLE;
	}

	slot->active = qfalse;
}

/*
==============
R_UI_Init

Called for every R_Init(). Clears any textures that survived a map load and
bumps the generation so the client re-uploads the font atlas and cursor.
==============
*/
void R_UI_Init( void ) {
	int i;
	qboolean any = qfalse;

	for ( i = 0; i < MAX_UI_TEXTURES; i++ ) {
		if ( s_uiTextures[i].image.handle != VK_NULL_HANDLE ||
			s_uiTextures[i].image.view != VK_NULL_HANDLE ) {
			any = qtrue;
			break;
		}
	}

	if ( any && vk.device != VK_NULL_HANDLE ) {
		vk_wait_idle();
	}

	for ( i = 0; i < MAX_UI_TEXTURES; i++ ) {
		R_UI_DestroyTextureSlot( &s_uiTextures[i] );
		Com_Memset( &s_uiTextures[i], 0, sizeof( s_uiTextures[i] ) );
	}

	s_uiGeneration++;
	s_uiPipeline = ~0U;

	for ( i = 0; i < UI_MAX_VERTICES; i++ ) {
		s_uiVertMap[i] = -1;
	}
	s_uiVertMapInit = qtrue;
}

/*
==============
R_UI_Shutdown

Called from RE_Shutdown() before vk_release_resources() resets the descriptor
pool and frees the image memory chunks. Releasing the image resources here is
required because UI images are not part of tr.images[].
==============
*/
void R_UI_Shutdown( void ) {
	int i;
	qboolean any = qfalse;

	for ( i = 0; i < MAX_UI_TEXTURES; i++ ) {
		if ( s_uiTextures[i].image.handle != VK_NULL_HANDLE ||
			s_uiTextures[i].image.view != VK_NULL_HANDLE ) {
			any = qtrue;
			break;
		}
	}

	if ( any && vk.device != VK_NULL_HANDLE ) {
		vk_wait_idle();
	}

	for ( i = 0; i < MAX_UI_TEXTURES; i++ ) {
		R_UI_DestroyTextureSlot( &s_uiTextures[i] );
		// The descriptor pool is reset by vk_release_resources().
		Com_Memset( &s_uiTextures[i], 0, sizeof( s_uiTextures[i] ) );
	}

	s_uiPipeline = ~0U;
}

/*
==============
RE_CreateUITexture

Uploads an RGBA texture (normally the Nuklear font atlas or cursor) and
returns a renderer-local handle. Unlike R_CreateImage(), this does not touch
the shader/image hashes and can be destroyed individually.
==============
*/
qhandle_t RE_CreateUITexture( const char *name, const byte *rgba, int width, int height ) {
	uiTexture_t *slot;
	VkDescriptorSet descriptor;
	int i;

	if ( !tr.registered || !rgba || width <= 0 || height <= 0 ) {
		return 0;
	}

	for ( i = 0; i < MAX_UI_TEXTURES; i++ ) {
		if ( !s_uiTextures[i].active ) {
			break;
		}
	}

	if ( i == MAX_UI_TEXTURES ) {
		ri.Printf( PRINT_WARNING, "RE_CreateUITexture: too many UI textures\n" );
		return 0;
	}

	slot = &s_uiTextures[i];
	if ( slot->image.handle != VK_NULL_HANDLE || slot->image.view != VK_NULL_HANDLE ) {
		if ( vk.device != VK_NULL_HANDLE ) {
			vk_wait_idle();
		}
		R_UI_DestroyTextureSlot( slot );
	}

	descriptor = slot->image.descriptor;
	Com_Memset( &slot->image, 0, sizeof( slot->image ) );
	slot->image.descriptor = descriptor;

	Q_strncpyz( slot->name, ( name && name[0] ) ? name : "*ui", sizeof( slot->name ) );
	slot->image.imgName = slot->name;
	slot->image.imgName2 = slot->name;
	slot->image.width = width;
	slot->image.height = height;
	slot->image.uploadWidth = width;
	slot->image.uploadHeight = height;
	slot->image.flags = IMGFLAG_NOSCALE | IMGFLAG_CLAMPTOEDGE;
	slot->image.internalFormat = VK_FORMAT_R8G8B8A8_UNORM;
	slot->image.wrapClampMode = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;

	vk_create_image( &slot->image, width, height, 1 );
	vk_upload_image_data( &slot->image, 0, 0, width, height, 1, (byte *)rgba,
		width * height * 4, qfalse );

	slot->active = qtrue;

	return (qhandle_t)( i + 1 );
}

/*
==============
RE_DestroyUITexture
==============
*/
void RE_DestroyUITexture( qhandle_t handle ) {
	uiTexture_t *slot;

	if ( handle <= 0 || handle > MAX_UI_TEXTURES ) {
		return;
	}

	slot = &s_uiTextures[handle - 1];
	if ( !slot->active ) {
		return;
	}

	if ( vk.device != VK_NULL_HANDLE ) {
		vk_wait_idle();
	}
	R_UI_DestroyTextureSlot( slot );
}

/*
==============
RE_GetUIGeneration
==============
*/
int RE_GetUIGeneration( void ) {
	return s_uiGeneration;
}

static VkDescriptorSet R_UI_GetTextureDescriptor( qhandle_t handle ) {
	if ( handle <= 0 || handle > MAX_UI_TEXTURES ) {
		return VK_NULL_HANDLE;
	}
	if ( !s_uiTextures[handle - 1].active ) {
		return VK_NULL_HANDLE;
	}

	return s_uiTextures[handle - 1].image.descriptor;
}

typedef struct {
	VkDescriptorSet	texture;
	int				scissorX0;
	int				scissorY0;
	int				scissorX1;
	int				scissorY1;
	int				touched[UI_MAX_BATCH_VERTEXES];
	int				touchedCount;
	qboolean		uniformPushed;
	qboolean		pipelineBound;
} uiDrawState_t;

static void R_UI_ResetBatch( uiDrawState_t *state ) {
	int i;

	for ( i = 0; i < state->touchedCount; i++ ) {
		s_uiVertMap[state->touched[i]] = -1;
	}
	state->touchedCount = 0;
	tess.numVertexes = 0;
	tess.numIndexes = 0;
}

static void R_UI_FlushBatch( uiDrawState_t *state ) {
	portalView_t savedPortal;
	int savedX, savedY, savedW, savedH;

	if ( tess.numVertexes <= 0 || tess.numIndexes <= 0 ) {
		R_UI_ResetBatch( state );
		return;
	}

	if ( vk.geometry_buffer_size_new ) {
		R_UI_ResetBatch( state );
		return;
	}

	if ( !state->uniformPushed ) {
		vkUniform_t uiUniform;

		Com_Memset( &uiUniform, 0, sizeof( uiUniform ) );
		uiUniform.glFogParams[3] = -1.0f;
		VK_PushUniform( &uiUniform );
		state->uniformPushed = qtrue;
	}

	if ( !state->pipelineBound ) {
		vk_bind_pipeline( s_uiPipeline );
		state->pipelineBound = qtrue;
	}

	// Force the descriptor range to include the texture set (and the uniform
	// set on the first draw) even if it happens to match a cached binding.
	vk_reset_descriptor( VK_DESC_TEXTURE0 );
	vk_update_descriptor( VK_DESC_TEXTURE0, state->texture );

	vk_bind_geometry( TESS_XYZ | TESS_RGBA0 | TESS_ST0 );
	vk_bind_index_ext( tess.numIndexes, tess.indexes );

	savedPortal = backEnd.viewParms.portalView;
	savedX = backEnd.viewParms.scissorX;
	savedY = backEnd.viewParms.scissorY;
	savedW = backEnd.viewParms.scissorWidth;
	savedH = backEnd.viewParms.scissorHeight;

	// Reuse the backend scissor path for each UI command. portalView selects
	// the explicit scissor fields and the Vulkan helper converts the stored
	// OpenGL-style bottom-left Y back to top-left.
	backEnd.viewParms.portalView = PV_PORTAL;
	backEnd.viewParms.scissorX = state->scissorX0;
	backEnd.viewParms.scissorY = glConfig.vidHeight - state->scissorY1;
	backEnd.viewParms.scissorWidth = state->scissorX1 - state->scissorX0;
	backEnd.viewParms.scissorHeight = state->scissorY1 - state->scissorY0;

	vk.cmd->depth_range = DEPTH_RANGE_COUNT;
	vk_draw_geometry( DEPTH_RANGE_NORMAL, qtrue );

	backEnd.viewParms.portalView = savedPortal;
	backEnd.viewParms.scissorX = savedX;
	backEnd.viewParms.scissorY = savedY;
	backEnd.viewParms.scissorWidth = savedW;
	backEnd.viewParms.scissorHeight = savedH;

	// Force the next draw to restore viewport/scissor from the real view.
	vk.cmd->depth_range = DEPTH_RANGE_COUNT;

	R_UI_ResetBatch( state );
}

static void R_UI_MapVertex( uiDrawState_t *state, const refUiVertex_t *verts, int index ) {
	int out = tess.numVertexes;

	s_uiVertMap[index] = out;
	state->touched[state->touchedCount++] = index;

	tess.xyz[out][0] = verts[index].x;
	tess.xyz[out][1] = verts[index].y;
	tess.xyz[out][2] = 0.0f;
	tess.xyz[out][3] = 1.0f;

	Com_Memcpy( tess.svars.colors[0][out].rgba, verts[index].rgba, 4 );
	tess.svars.texcoords[0][out][0] = verts[index].u;
	tess.svars.texcoords[0][out][1] = verts[index].v;

	tess.numVertexes = out + 1;
}

/*
==============
R_UI_Draw

Draws a client-side Nuklear batch queued by RE_DrawUI(). The batch is split
into tess-sized pieces that fit the renderer's dynamic geometry buffer.
==============
*/
void R_UI_Draw( const drawUICommand_t *cmd ) {
	const refUiVertex_t *verts;
	const unsigned short *indices;
	const refUiDrawCommand_t *commands;
	uiDrawState_t state;
	Vk_Pipeline_Def def;
	int i, commandIndex;

	if ( !cmd || !vk.cmd || !vk.cmd->command_buffer ) {
		return;
	}
	if ( vk.renderPassIndex != RENDER_PASS_MAIN ) {
		return;
	}
	if ( cmd->numVertices <= 0 || cmd->numVertices > UI_MAX_VERTICES ||
		cmd->numIndices <= 0 || cmd->numCommands <= 0 ) {
		return;
	}

	verts = (const refUiVertex_t *)( (const byte *)cmd + cmd->vertexOffset );
	indices = (const unsigned short *)( (const byte *)cmd + cmd->indexOffset );
	commands = (const refUiDrawCommand_t *)( (const byte *)cmd + cmd->commandOffset );

	if ( !s_uiVertMapInit ) {
		for ( i = 0; i < UI_MAX_VERTICES; i++ ) {
			s_uiVertMap[i] = -1;
		}
		s_uiVertMapInit = qtrue;
	}

	if ( s_uiPipeline == ~0U ) {
		Com_Memset( &def, 0, sizeof( def ) );
		def.state_bits = GLS_DEPTHTEST_DISABLE |
			GLS_SRCBLEND_SRC_ALPHA |
			GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA;
		def.shader_type = TYPE_SIGNLE_TEXTURE;
		def.face_culling = CT_TWO_SIDED;
		def.primitives = TRIANGLE_LIST;
		s_uiPipeline = vk_find_pipeline_ext( 0, &def, qtrue );
	}

	Com_Memset( &state, 0, sizeof( state ) );

	tess.vboIndex = 0;
	tess.numVertexes = 0;
	tess.numIndexes = 0;
	tess.depthRange = DEPTH_RANGE_NORMAL;
	tess.svars.texcoordPtr[0] = tess.svars.texcoords[0];

	for ( commandIndex = 0; commandIndex < cmd->numCommands; commandIndex++ ) {
		const refUiDrawCommand_t *c = &commands[commandIndex];
		int firstIndex, numIndices, idx;
		int x0, y0, x1, y1;
		qboolean valid = qtrue;

		if ( c->numIndices <= 0 ) {
			continue;
		}

		if ( c->firstIndex < 0 || c->numIndices < 0 ||
			c->firstIndex + c->numIndices > cmd->numIndices ) {
			continue;
		}

		state.texture = R_UI_GetTextureDescriptor( c->texture );
		if ( state.texture == VK_NULL_HANDLE ) {
			continue;
		}

		x0 = c->scissorX;
		y0 = c->scissorY;
		x1 = x0 + c->scissorWidth;
		y1 = y0 + c->scissorHeight;

		if ( x0 < 0 ) {
			x0 = 0;
		}
		if ( y0 < 0 ) {
			y0 = 0;
		}
		if ( x1 > glConfig.vidWidth ) {
			x1 = glConfig.vidWidth;
		}
		if ( y1 > glConfig.vidHeight ) {
			y1 = glConfig.vidHeight;
		}
		if ( x1 <= x0 || y1 <= y0 ) {
			continue;
		}

		state.scissorX0 = x0;
		state.scissorY0 = y0;
		state.scissorX1 = x1;
		state.scissorY1 = y1;

		R_UI_ResetBatch( &state );

		firstIndex = c->firstIndex;
		numIndices = ( c->numIndices / 3 ) * 3;

		for ( idx = 0; idx < numIndices; idx += 3 ) {
			int src[3];
			int newVertices;
			int k;

			src[0] = indices[firstIndex + idx + 0];
			src[1] = indices[firstIndex + idx + 1];
			src[2] = indices[firstIndex + idx + 2];

			if ( src[0] < 0 || src[0] >= cmd->numVertices ||
				src[1] < 0 || src[1] >= cmd->numVertices ||
				src[2] < 0 || src[2] >= cmd->numVertices ) {
				valid = qfalse;
				break;
			}

			newVertices = ( s_uiVertMap[src[0]] < 0 );
			if ( src[1] != src[0] && s_uiVertMap[src[1]] < 0 ) {
				newVertices++;
			}
			if ( src[2] != src[0] && src[2] != src[1] && s_uiVertMap[src[2]] < 0 ) {
				newVertices++;
			}

			if ( tess.numVertexes + newVertices > UI_MAX_BATCH_VERTEXES ||
				tess.numIndexes + 3 > SHADER_MAX_INDEXES ) {
				R_UI_FlushBatch( &state );
				// The whole triangle was just remapped; re-evaluate capacity
				// with the empty batch map.
				newVertices = ( src[1] != src[0] ) + ( src[2] != src[0] && src[2] != src[1] ) + 1;
				if ( newVertices > UI_MAX_BATCH_VERTEXES ) {
					valid = qfalse;
					break;
				}
			}

			for ( k = 0; k < 3; k++ ) {
				if ( s_uiVertMap[src[k]] < 0 ) {
					R_UI_MapVertex( &state, verts, src[k] );
				}
				tess.indexes[tess.numIndexes++] = (glIndex_t)s_uiVertMap[src[k]];
			}
		}

		if ( valid ) {
			R_UI_FlushBatch( &state );
		} else {
			R_UI_ResetBatch( &state );
		}
	}
}
