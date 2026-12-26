/*
===========================================================================

Wolfenstein: Enemy Territory GPL Source Code
Copyright (C) 1999-2010 id Software LLC, a ZeniMax Media company.

This file is part of the Wolfenstein: Enemy Territory GPL Source Code.

===========================================================================
*/

#include "nuklear_config.h"

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 5287) // Nuklear mixes enum types in bitwise expressions
#endif
#include "nuklear.h"
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include "client.h"
#include "cl_nuklear.h"

/*
==============================================================================

Client-side Nuklear UI.

The UI lives in the client so it is renderer agnostic: the renderer only gets
a plain indexed triangle batch (refUiDrawData_t) plus an RGBA texture upload
hook. The OpenGL1 backend is implemented in src/renderer/tr_ui.c and
src/renderer/tr_backend.c; Vulkan can implement the same five refexport_t
entry points later without changing any UI code.

==============================================================================
*/

#define UI_MAX_KEY_EVENTS		64
#define UI_MAX_CHAR_EVENTS		64
#define UI_MAX_BUTTON_EVENTS	32
#define UI_MAX_DRAW_COMMANDS	2048

typedef struct {
	enum nk_keys	key;
	nk_bool			down;
} uiKeyEvent_t;

typedef struct {
	enum nk_buttons	button;
	int				x, y;
	nk_bool			down;
} uiButtonEvent_t;

#define UI_ALLOC_MAGIC	0x5549554Du

typedef union {
	struct {
		size_t		size;
		uint32_t	magic;
	} hdr;
	double			alignDouble;
	void			*alignPtr;
} uiAllocHeader_t;

static qboolean			uiRegistered;
static qboolean			uiInitialized;
static qboolean			uiDrawable;
static qboolean			uiWasActive;
static qboolean			uiRebuildRequested;
static cvar_t			*ui_nuklear;
static cvar_t			*ui_nuklear_scale;
static cvar_t			*ui_nuklear_settings;
static cvar_t			*ui_nuklear_stats;

#define UI_SETTINGS_TAB_COUNT	6

typedef enum {
	UI_SETTINGS_TAB_CONTROLS = 0,
	UI_SETTINGS_TAB_CONTROL_OPTIONS,
	UI_SETTINGS_TAB_VIDEO,
	UI_SETTINGS_TAB_AUDIO,
	UI_SETTINGS_TAB_GAME,
	UI_SETTINGS_TAB_OTHER
} uiSettingsTab_t;

static const char *uiSettingsTabNames[UI_SETTINGS_TAB_COUNT] = {
	"Controls",
	"Control Options",
	"Video",
	"Audio",
	"Game",
	"Other"
};

/* Mark options that only exist in one renderer backend. */
typedef enum {
	UI_RENDERER_OPENGL = 1 << 0,
	UI_RENDERER_VULKAN = 1 << 1,
	UI_RENDERER_ALL = UI_RENDERER_OPENGL | UI_RENDERER_VULKAN
} uiRendererMask_t;

static int				uiSettingsTab;
static qhandle_t		uiWhiteTexture;
static int				uiWhiteGeneration;
static struct nk_context	uiCtx;

/*
==============================================================================
Key binding model

The stock ET controls menu (ui/options_controls.menu) is the source for the
action names.  Rows are grouped into four user-facing categories; the "Other"
category keeps its communication/interface/fire-team subheaders.
==============================================================================
*/

typedef enum {
	UI_BIND_CAT_MOVE = 0,
	UI_BIND_CAT_ATTACK,
	UI_BIND_CAT_WEAPONS,
	UI_BIND_CAT_OTHER,
	UI_BIND_CAT_COUNT
} uiBindCategory_t;

typedef struct {
	const char *action;
	const char *label;
	const char *description;
	const char *group;
	uiBindCategory_t category;
} uiBindDef_t;

static const char *uiBindCategoryNames[UI_BIND_CAT_COUNT] = {
	"Move / Look",
	"Attack",
	"Weapons",
	"Other"
};

static nk_bool uiBindCategoryOpen[UI_BIND_CAT_COUNT] = {
	nk_true, nk_true, nk_true, nk_true
};

typedef enum {
	UI_VIDEO_SEC_DISPLAY = 0,
	UI_VIDEO_SEC_QUALITY,
	UI_VIDEO_SEC_PERFORMANCE,
	UI_VIDEO_SEC_EFFECTS,
	UI_VIDEO_SEC_ADVANCED,
	UI_VIDEO_SEC_CAPTURE,
	UI_VIDEO_SEC_COUNT
} uiVideoSection_t;

static nk_bool uiVideoSectionOpen[UI_VIDEO_SEC_COUNT] = {
	nk_true, nk_true, nk_true, nk_true, nk_true, nk_true
};

static const uiBindDef_t uiBindDefs[] = {
	// Move / Look
	{ "+forward",		"Forward",				"Move forward",								NULL, UI_BIND_CAT_MOVE },
	{ "+back",			"Back",					"Move backward",							NULL, UI_BIND_CAT_MOVE },
	{ "+moveleft",		"Move Left",			"Strafe left",								NULL, UI_BIND_CAT_MOVE },
	{ "+moveright",		"Move Right",			"Strafe right",								NULL, UI_BIND_CAT_MOVE },
	{ "+leanleft",		"Lean Left",			"Lean left around corners",					NULL, UI_BIND_CAT_MOVE },
	{ "+leanright",		"Lean Right",			"Lean right around corners",				NULL, UI_BIND_CAT_MOVE },
	{ "+moveup",		"Jump",					"Jump",										NULL, UI_BIND_CAT_MOVE },
	{ "+movedown",		"Crouch",				"Crouch; hold with prone for a lower stance",	NULL, UI_BIND_CAT_MOVE },
	{ "+prone",			"Prone",				"Lie down",									NULL, UI_BIND_CAT_MOVE },
	{ "+speed",			"Walk",					"Walk slowly",								NULL, UI_BIND_CAT_MOVE },
	{ "+sprint",		"Sprint",				"Sprint while stamina lasts",				NULL, UI_BIND_CAT_MOVE },
	{ "+activate",		"Use / Activate",		"Use items, open doors, revive teammates",	NULL, UI_BIND_CAT_MOVE },
	{ "+left",			"Turn Left",			"Keyboard turn left",						NULL, UI_BIND_CAT_MOVE },
	{ "+right",			"Turn Right",			"Keyboard turn right",						NULL, UI_BIND_CAT_MOVE },
	{ "+lookup",		"Look Up",				"Keyboard look up",							NULL, UI_BIND_CAT_MOVE },
	{ "+lookdown",		"Look Down",			"Keyboard look down",						NULL, UI_BIND_CAT_MOVE },

	// Attack
	{ "+attack",		"Attack",				"Fire the current weapon",					NULL, UI_BIND_CAT_ATTACK },
	{ "weapalt",		"Switch to Alternate",	"Toggle the current weapon's alternate mode",	NULL, UI_BIND_CAT_ATTACK },
	{ "+reload",		"Reload Weapon",		"Reload the current weapon",				NULL, UI_BIND_CAT_ATTACK },
	{ "+zoom",			"Binocular Zoom",		"Use binoculars or scope zoom",				NULL, UI_BIND_CAT_ATTACK },

	// Weapons
	{ "weapnext",		"Next Weapon",			"Select the next weapon",					NULL, UI_BIND_CAT_WEAPONS },
	{ "weapprev",		"Previous Weapon",		"Select the previous weapon",				NULL, UI_BIND_CAT_WEAPONS },
	{ "weaponbank 1",	"Slot 1 - Melee",		"Select melee weapon",						NULL, UI_BIND_CAT_WEAPONS },
	{ "weaponbank 2",	"Slot 2 - One Handed",	"Select one-handed weapon",					NULL, UI_BIND_CAT_WEAPONS },
	{ "weaponbank 3",	"Slot 3 - Two Handed",	"Select two-handed weapon",					NULL, UI_BIND_CAT_WEAPONS },
	{ "weaponbank 4",	"Slot 4 - Grenade",		"Select grenade",							NULL, UI_BIND_CAT_WEAPONS },
	{ "weaponbank 5",	"Slot 5 - Special 1",	"Select special weapon 1",					NULL, UI_BIND_CAT_WEAPONS },
	{ "weaponbank 6",	"Slot 6 - Special 2",	"Select special weapon 2",					NULL, UI_BIND_CAT_WEAPONS },
	{ "weaponbank 7",	"Slot 7 - Special 3",	"Select special weapon 3",					NULL, UI_BIND_CAT_WEAPONS },

	// Other: communication
	{ "messagemode",	"Chat",					"Open public chat",							"Communication", UI_BIND_CAT_OTHER },
	{ "messagemode2",	"Team Chat",			"Open team chat",							"Communication", UI_BIND_CAT_OTHER },
	{ "messagemode3",	"Fire-Team Chat",		"Open fire-team chat",						"Communication", UI_BIND_CAT_OTHER },
	{ "mp_QuickMessage", "Quick Chat",			"Open the quick-chat menu",					"Communication", UI_BIND_CAT_OTHER },
	{ "mp_fireteammsg",	"Fire-Team Quick Chat",	"Open the fire-team quick-chat menu",		"Communication", UI_BIND_CAT_OTHER },

	// Other: interface
	{ "+scores",		"Show Scores",			"Show the scoreboard",						"Interface", UI_BIND_CAT_OTHER },
	{ "OpenLimboMenu",	"Show Limbo Menu",		"Open the limbo menu",						"Interface", UI_BIND_CAT_OTHER },
	{ "+mapexpand",		"Show Command Map",		"Show the command map",						"Interface", UI_BIND_CAT_OTHER },
	{ "MapZoomIn",		"Compass Map Zoom In",	"Zoom the compass map in",					"Interface", UI_BIND_CAT_OTHER },
	{ "MapZoomOut",		"Compass Map Zoom Out",	"Zoom the compass map out",					"Interface", UI_BIND_CAT_OTHER },
	{ "+stats",			"Player Stats",			"Show player statistics",					"Interface", UI_BIND_CAT_OTHER },
	{ "+topshots",		"Top Shots",			"Show top shots",							"Interface", UI_BIND_CAT_OTHER },

	// Other: voting and misc
	{ "vote yes",		"Vote Yes",				"Vote yes on the current poll",				"Voting & Misc", UI_BIND_CAT_OTHER },
	{ "vote no",		"Vote No",				"Vote no on the current poll",				"Voting & Misc", UI_BIND_CAT_OTHER },
	{ "autoScreenshot",	"Take Screenshot",		"Take a screenshot",						"Voting & Misc", UI_BIND_CAT_OTHER },
	{ "autoRecord",		"Record Replay",		"Start recording a demo/replay",			"Voting & Misc", UI_BIND_CAT_OTHER },

	// Other: fire teams
	{ "selectbuddy -2",	"Select All Members",	"Select all fire-team members",				"Fire-Teams", UI_BIND_CAT_OTHER },
	{ "selectbuddy 0",	"Select Member #1",		"Select fire-team member 1",				"Fire-Teams", UI_BIND_CAT_OTHER },
	{ "selectbuddy 1",	"Select Member #2",		"Select fire-team member 2",				"Fire-Teams", UI_BIND_CAT_OTHER },
	{ "selectbuddy 2",	"Select Member #3",		"Select fire-team member 3",				"Fire-Teams", UI_BIND_CAT_OTHER },
	{ "selectbuddy 3",	"Select Member #4",		"Select fire-team member 4",				"Fire-Teams", UI_BIND_CAT_OTHER },
	{ "selectbuddy 4",	"Select Member #5",		"Select fire-team member 5",				"Fire-Teams", UI_BIND_CAT_OTHER },
	{ "selectbuddy 5",	"Select Member #6",		"Select fire-team member 6",				"Fire-Teams", UI_BIND_CAT_OTHER },
	{ "selectbuddy -1",	"Deselect All",			"Deselect all fire-team members",			"Fire-Teams", UI_BIND_CAT_OTHER },
	{ "mp_fireteamadmin", "Fire-Team Admin",	"Open fire-team administration",			"Fire-Teams", UI_BIND_CAT_OTHER }
};

#define UI_BIND_DEF_COUNT	( (int)( sizeof( uiBindDefs ) / sizeof( uiBindDefs[0] ) ) )
#define UI_BIND_MAX_KEYS	MAX_KEYS

static int				uiBindPopupAction = -1;
static int				uiBindPopupShownAction = -1;
static int				uiBindPopupHideAction = -1;
static qboolean			uiTooltipShown;
static int				uiBindSelectedAction = -1;
static int				uiBindCaptureAction = -1;
static int				uiBindCaptureKey = -1;
static struct nk_rect	uiBindPopupBounds;
static struct nk_rect	uiSettingsBounds;

static int CL_Nuklear_CollectBindings( const char *action, int *keynums, int maxKeys ) {
	int count = 0;
	int i;

	for ( i = 0; i < MAX_KEYS; i++ ) {
		const char *binding = Key_GetBinding( i );

		if ( binding && *binding && !Q_stricmp( binding, action ) ) {
			if ( count < maxKeys ) {
				keynums[count] = i;
			}
			count++;
		}
	}

	return count;
}

static void CL_Nuklear_UnbindAction( const char *action ) {
	int i;

	for ( i = 0; i < MAX_KEYS; i++ ) {
		const char *binding = Key_GetBinding( i );

		if ( binding && *binding && !Q_stricmp( binding, action ) ) {
			Key_SetBinding( i, "" );
		}
	}
}

static void CL_Nuklear_CloseBindPopup( void ) {
	if ( uiInitialized && uiBindPopupAction >= 0 && uiBindPopupAction < UI_BIND_DEF_COUNT ) {
		uiBindPopupHideAction = uiBindPopupAction;
	}

	uiBindPopupAction = -1;
	uiBindPopupShownAction = -1;
	uiBindCaptureAction = -1;
	uiBindCaptureKey = -1;
}

static void CL_Nuklear_ApplyPendingBindHide( void ) {
	char title[160];
	const uiBindDef_t *def;

	if ( uiBindPopupHideAction < 0 ) {
		return;
	}

	if ( uiInitialized && uiBindPopupHideAction < UI_BIND_DEF_COUNT ) {
		def = &uiBindDefs[uiBindPopupHideAction];
		Com_sprintf( title, sizeof( title ), "All keys bound to %s", def->label );
		nk_window_show( &uiCtx, title, NK_HIDDEN );
	}

	uiBindPopupHideAction = -1;
}

static struct nk_buffer			uiCmds;
static struct nk_buffer			uiVerts;
static struct nk_buffer			uiIndices;
static struct nk_convert_config	uiConvert;
static struct nk_font_atlas		uiAtlas;
static struct nk_font			*uiFont;
static struct nk_draw_null_texture	uiNull;
static struct nk_cursor			uiCursors[NK_CURSOR_COUNT];
static qboolean					uiAtlasActive;
static qhandle_t				uiFontTexture;
static int						uiFontGeneration;
static float					uiFontHeight;

static int				uiMouseX;
static int				uiMouseY;
static qboolean			uiMouseMoved;
static float			uiWheel;
static qboolean			uiCtrlDown;

static uiKeyEvent_t		uiKeyEvents[UI_MAX_KEY_EVENTS];
static int				uiKeyEventCount;
static int				uiCharEvents[UI_MAX_CHAR_EVENTS];
static int				uiCharEventCount;
static uiButtonEvent_t	uiButtonEvents[UI_MAX_BUTTON_EVENTS];
static int				uiButtonEventCount;

static refUiDrawCommand_t	uiDrawCommands[UI_MAX_DRAW_COMMANDS];
static int					uiDrawCommandCount;

static struct nk_allocator	uiAllocator;

typedef enum {
	UI_DL_ACTION_NONE = 0,
	UI_DL_ACTION_CONFIRM,
	UI_DL_ACTION_SKIP,
	UI_DL_ACTION_ABORT
} uiDownloadAction_t;

static uiDownloadAction_t	uiDownloadPendingAction = UI_DL_ACTION_NONE;
static int					uiDlSampleStart;
static int					uiDlSampleTime;
static int					uiDlSampleCount;
static float				uiDlRate;
static qboolean				uiDlHaveRate;

static void CL_Nuklear_Toggle_f( void );
static void CL_Nuklear_SettingsToggle_f( void );
static void CL_Nuklear_StatsToggle_f( void );
static void CL_Nuklear_LoadCursors( void );
static qboolean CL_Nuklear_CollapsibleHeader( const char *title, nk_bool *open );
static struct nk_rect CL_Nuklear_ScrolledWidgetBounds( void );

/*
==============================================================================
Allocator
==============================================================================
*/

static void *CL_Nuklear_Alloc( nk_handle handle, void *old, nk_size size ) {
	uiAllocHeader_t *header;

	(void)handle;
	/*
	 * Important: Nuklear's alloc callback is not realloc().  nk_buffer_realloc
	 * allocates a fresh block, copies, and then calls free() on the old block
	 * itself.  The allocator must leave `old` alone (the default nk_malloc
	 * ignores it as well).
	 */
	(void)old;

	if ( !size ) {
		return NULL;
	}

	header = Z_Malloc( sizeof( *header ) + size );
	if ( !header ) {
		return NULL;
	}

	header->hdr.size = size;
	header->hdr.magic = UI_ALLOC_MAGIC;
	return header + 1;
}

static void CL_Nuklear_Free( nk_handle handle, void *old ) {
	uiAllocHeader_t *header;

	(void)handle;

	if ( old ) {
		header = (uiAllocHeader_t *)old - 1;
		if ( header->hdr.magic != UI_ALLOC_MAGIC ) {
			Com_Printf( "Nuklear allocator: double/invalid free %p (magic %08x)\n",
				old, header->hdr.magic );
			return;
		}
		header->hdr.magic = 0;
		Z_Free( header );
	}
}

static qboolean CL_Nuklear_EnsureWhiteTexture( int generation ) {
	static byte whitePixels[8 * 8 * 4];
	static qboolean whitePixelsInitialized;

	if ( !whitePixelsInitialized ) {
		Com_Memset( whitePixels, 255, sizeof( whitePixels ) );
		whitePixelsInitialized = qtrue;
	}

	if ( uiWhiteTexture && uiWhiteGeneration == generation ) {
		return qtrue;
	}

	if ( !re.CreateUITexture || !re.DestroyUITexture ) {
		return qfalse;
	}

	if ( generation != uiWhiteGeneration ) {
		uiWhiteTexture = 0;
	} else if ( uiWhiteTexture ) {
		re.DestroyUITexture( uiWhiteTexture );
		uiWhiteTexture = 0;
	}

	uiWhiteTexture = re.CreateUITexture(
		va( "*nuklearWhite_%i", generation ), whitePixels, 8, 8 );
	uiWhiteGeneration = generation;

	return uiWhiteTexture != 0;
}

/*
==============================================================================
Initialization
==============================================================================
*/

static float CL_Nuklear_Scale( void ) {
	float scale = 1.0f;

	if ( ui_nuklear_scale && ui_nuklear_scale->value > 0.0f ) {
		scale = ui_nuklear_scale->value;
	} else if ( cls.glconfig.vidHeight > 0 ) {
		scale = cls.glconfig.vidHeight / 1080.0f;
	}

	return Com_ClampFloat( 0.75f, 2.0f, scale );
}

static float CL_Nuklear_FontHeight( void ) {
	return floorf( 13.0f * CL_Nuklear_Scale() );
}

static void CL_Nuklear_SetupConvert( void ) {
	static const struct nk_draw_vertex_layout_element vertexLayout[] = {
		{ NK_VERTEX_POSITION, NK_FORMAT_FLOAT, NK_OFFSETOF( refUiVertex_t, x ) },
		{ NK_VERTEX_TEXCOORD, NK_FORMAT_FLOAT, NK_OFFSETOF( refUiVertex_t, u ) },
		{ NK_VERTEX_COLOR, NK_FORMAT_R8G8B8A8, NK_OFFSETOF( refUiVertex_t, rgba ) },
		{ NK_VERTEX_LAYOUT_END }
	};

	memset( &uiConvert, 0, sizeof( uiConvert ) );
	uiConvert.shape_AA = NK_ANTI_ALIASING_ON;
	uiConvert.line_AA = NK_ANTI_ALIASING_ON;
	uiConvert.vertex_layout = vertexLayout;
	uiConvert.vertex_size = sizeof( refUiVertex_t );
	uiConvert.vertex_alignment = NK_ALIGNOF( refUiVertex_t );
	uiConvert.circle_segment_count = 22;
	uiConvert.curve_segment_count = 22;
	uiConvert.arc_segment_count = 22;
	uiConvert.global_alpha = 1.0f;
	uiConvert.tex_null = uiNull;
}

static qboolean CL_Nuklear_BakeFont( void ) {
	const void *pixels;
	int width = 0, height = 0;
	int generation;
	float fontHeight;

	if ( !re.CreateUITexture || !re.GetUIGeneration ) {
		return qfalse;
	}

	fontHeight = CL_Nuklear_FontHeight();
	generation = re.GetUIGeneration();

	if ( uiFontTexture && generation == uiFontGeneration &&
		fontHeight == uiFontHeight ) {
		return qtrue;
	}

	// The renderer deletes its textures on R_Init; do not try to release a
	// stale handle from a previous generation.
	if ( generation != uiFontGeneration ) {
		uiFontTexture = 0;
	} else if ( uiFontTexture ) {
		if ( re.DestroyUITexture ) {
			re.DestroyUITexture( uiFontTexture );
		}
		uiFontTexture = 0;
	}

	if ( uiAtlasActive ) {
		Com_DPrintf( "Nuklear: clearing old font atlas\n" );
		nk_font_atlas_clear( &uiAtlas );
		uiAtlasActive = qfalse;
	}

	nk_font_atlas_init( &uiAtlas, &uiAllocator );
	nk_font_atlas_begin( &uiAtlas );

	uiFont = nk_font_atlas_add_default( &uiAtlas, fontHeight, NULL );
	if ( !uiFont ) {
		nk_font_atlas_clear( &uiAtlas );
		return qfalse;
	}

	pixels = nk_font_atlas_bake( &uiAtlas, &width, &height, NK_FONT_ATLAS_RGBA32 );
	if ( !pixels || width <= 0 || height <= 0 ) {
		nk_font_atlas_clear( &uiAtlas );
		return qfalse;
	}

	/*
	 * Nuklear's null texture (used for solid rectangles) is the custom
	 * white-pixel area of the atlas. Make sure a small block around it is
	 * fully opaque; some atlas/baking combinations leave the very first
	 * texel transparent, which makes all window backgrounds disappear.
	 */
	if ( uiAtlas.custom.w > 0 && uiAtlas.custom.h > 0 ) {
		int cx = uiAtlas.custom.x;
		int cy = uiAtlas.custom.y;
		int yy, xx;

		for ( yy = 0; yy < 3; yy++ ) {
			for ( xx = 0; xx < 3; xx++ ) {
				int px = cx + xx;
				int py = cy + yy;
				byte *p;

				if ( px < 0 || py < 0 || px >= width || py >= height ) {
					continue;
				}

				p = (byte *)pixels + ( py * width + px ) * 4;
				p[0] = 255;
				p[1] = 255;
				p[2] = 255;
				p[3] = 255;
			}
		}
	}

	uiFontTexture = re.CreateUITexture(
		va( "*nuklearFont_%i_%i", generation, (int)( fontHeight * 10.0f ) ),
		(const byte *)pixels, width, height );
	if ( !uiFontTexture ) {
		nk_font_atlas_clear( &uiAtlas );
		return qfalse;
	}

	nk_font_atlas_end( &uiAtlas, nk_handle_id( uiFontTexture ), &uiNull );
	uiAtlasActive = qtrue;
	uiFontGeneration = generation;
	uiFontHeight = fontHeight;

	CL_Nuklear_LoadCursors();
	if ( uiInitialized ) {
		// Re-bake after a renderer reload: refresh the cursor image handles.
		nk_style_load_all_cursors( &uiCtx, uiCursors );
	}

	/*
	 * Use a dedicated 1x1 white texture for solid shapes instead of relying on
	 * the font atlas' custom white pixel.  This keeps window/button/tab
	 * backgrounds opaque even if the baked atlas' null texel is not.
	 */
	if ( CL_Nuklear_EnsureWhiteTexture( generation ) ) {
		uiNull.texture = nk_handle_id( uiWhiteTexture );
		uiNull.uv = nk_vec2( 0.5f, 0.5f );
	}

	uiConvert.tex_null = uiNull;

	if ( uiInitialized ) {
		nk_style_set_font( &uiCtx, &uiFont->handle );
	}

	return qtrue;
}

static void CL_Nuklear_LoadCursors( void ) {
	float scale = CL_Nuklear_Scale();
	int i;

	/*
	 * Nuklear bakes its own cursor artwork into the font atlas.  The built-in
	 * cursor sizes are 12x19-ish pixels, which is far too small on a 4K/HiDPI
	 * display, so scale the draw size and hotspot while keeping the baked image
	 * regions from the atlas.
	 */
	for ( i = 0; i < NK_CURSOR_COUNT; i++ ) {
		uiCursors[i] = uiAtlas.cursors[i];
		uiCursors[i].size = nk_vec2( uiCursors[i].size.x * scale,
			uiCursors[i].size.y * scale );
		uiCursors[i].offset = nk_vec2( uiCursors[i].offset.x * scale,
			uiCursors[i].offset.y * scale );
	}
}

static const cmdListItem_t uiCommands[] = {
	{ "ui_nuklear_toggle", CL_Nuklear_Toggle_f, NULL },
	{ "ui_nuklear_settings_toggle", CL_Nuklear_SettingsToggle_f, NULL },
	{ "ui_nuklear_stats_toggle", CL_Nuklear_StatsToggle_f, NULL }
};

void CL_Nuklear_Register( void ) {
	if ( uiRegistered ) {
		return;
	}

	ui_nuklear = Cvar_Get( "ui_nuklear", "0", CVAR_TEMP );
	Cvar_SetDescription( ui_nuklear,
		"Enable the client-side Nuklear settings and stats UI.\n"
		"Download prompts and progress use Nuklear independently while available.\n"
		"Use ui_nuklear_toggle to bind a key, for example: bind F1 ui_nuklear_toggle" );

	ui_nuklear_scale = Cvar_Get( "ui_nuklear_scale", "0", CVAR_TEMP );
	Cvar_SetDescription( ui_nuklear_scale,
		"Nuklear UI scale. 0 = automatic based on screen height." );

	ui_nuklear_settings = Cvar_Get( "ui_nuklear_settings", "1", CVAR_TEMP );
	Cvar_SetDescription( ui_nuklear_settings,
		"Show the ETe Settings window. Closing the window sets this to 0.\n"
		"Use ui_nuklear_settings_toggle to bind a key." );

	ui_nuklear_stats = Cvar_Get( "ui_nuklear_stats", "0", CVAR_TEMP );
	Cvar_SetDescription( ui_nuklear_stats,
		"Show the render statistics window in the Nuklear UI.\n"
		"Use ui_nuklear_stats_toggle to bind a key." );

	Cmd_RegisterArray( uiCommands, MODULE_CLIENT );

	uiRegistered = qtrue;
}

void CL_Nuklear_Init( void ) {
	CL_Nuklear_Register();

	if ( uiInitialized ) {
		return;
	}

	uiDrawable = qfalse;

	// A renderer that does not implement the UI exports (currently Vulkan)
	// simply leaves the UI unavailable.
	if ( !re.CreateUITexture || !re.DestroyUITexture ||
		!re.GetUIGeneration || !re.DrawUI || !re.GetRenderStats ) {
		Com_DPrintf( "Nuklear UI disabled: renderer does not implement UI exports\n" );
		return;
	}

	uiAllocator.userdata.ptr = NULL;
	uiAllocator.alloc = CL_Nuklear_Alloc;
	uiAllocator.free = CL_Nuklear_Free;

	uiFontTexture = 0;
	uiFontGeneration = 0;
	uiFontHeight = 0.0f;
	uiAtlasActive = qfalse;
	uiWhiteTexture = 0;
	uiWhiteGeneration = 0;
	uiBindPopupHideAction = -1;
	uiBindPopupAction = -1;
	uiBindPopupShownAction = -1;
	uiBindSelectedAction = -1;
	uiBindCaptureAction = -1;
	uiBindCaptureKey = -1;
	uiBindPopupBounds = nk_rect( 0.0f, 0.0f, 0.0f, 0.0f );
	uiSettingsBounds = nk_rect( 0.0f, 0.0f, 0.0f, 0.0f );

	if ( !CL_Nuklear_BakeFont() ) {
		Com_Printf( "Nuklear UI: failed to bake the default font\n" );
		return;
	}

	if ( !nk_init( &uiCtx, &uiAllocator, &uiFont->handle ) ) {
		Com_Printf( "Nuklear UI: nk_init failed\n" );
		if ( re.DestroyUITexture ) {
			if ( uiFontTexture ) {
				re.DestroyUITexture( uiFontTexture );
			}
			if ( uiWhiteTexture ) {
				re.DestroyUITexture( uiWhiteTexture );
			}
		}
		uiFontTexture = 0;
		uiWhiteTexture = 0;
		uiWhiteGeneration = 0;
		uiFont = NULL;
		if ( uiAtlasActive ) {
			nk_font_atlas_clear( &uiAtlas );
			uiAtlasActive = qfalse;
		}
		return;
	}

	nk_buffer_init( &uiCmds, &uiAllocator, 4096 );
	nk_buffer_init( &uiVerts, &uiAllocator, 4096 );
	nk_buffer_init( &uiIndices, &uiAllocator, 4096 );

	CL_Nuklear_SetupConvert();
	nk_style_set_font( &uiCtx, &uiFont->handle );
	nk_style_load_all_cursors( &uiCtx, uiCursors );
	nk_style_show_cursor( &uiCtx );
	nk_set_display_size( &uiCtx, (float)cls.glconfig.vidWidth,
		(float)cls.glconfig.vidHeight );

	// A dark, compact debug palette roughly matching the engine menus.
	uiCtx.style.window.background = nk_rgba( 24, 24, 24, 255 );
	uiCtx.style.window.fixed_background = nk_style_item_color( nk_rgba( 24, 24, 24, 255 ) );
	uiCtx.style.window.header.label_normal = nk_rgb( 235, 235, 235 );
	uiCtx.style.window.header.label_hover = nk_rgb( 255, 255, 255 );
	uiCtx.style.window.header.label_active = nk_rgb( 255, 255, 255 );

	{
		float uiScale = CL_Nuklear_Scale();

		// Scale the generic Nuklear spacing for HiDPI instead of leaving it at
		// the tiny defaults designed for 1x pixel densities.
		uiCtx.style.window.padding = nk_vec2( 10.0f * uiScale, 8.0f * uiScale );
		uiCtx.style.window.group_padding = nk_vec2( 10.0f * uiScale, 7.0f * uiScale );
		uiCtx.style.window.header.padding = nk_vec2( 6.0f * uiScale, 4.0f * uiScale );
		uiCtx.style.window.scaler = nk_style_item_color( nk_rgb( 170, 200, 235 ) );

		uiCtx.style.window.header.close_button.normal = nk_style_item_color( nk_rgba( 0, 0, 0, 0 ) );
		uiCtx.style.window.header.close_button.hover = nk_style_item_color( nk_rgba( 70, 80, 94, 255 ) );
		uiCtx.style.window.header.close_button.active = nk_style_item_color( nk_rgba( 160, 50, 50, 255 ) );
		uiCtx.style.window.header.close_button.text_normal = nk_rgb( 180, 190, 205 );
		uiCtx.style.window.header.close_button.text_hover = nk_rgb( 255, 255, 255 );
		uiCtx.style.window.header.close_button.text_active = nk_rgb( 255, 255, 255 );
		uiCtx.style.window.header.close_button.border = 0.0f;
		uiCtx.style.window.header.close_button.rounding = 3.0f * uiScale;
		uiCtx.style.window.header.close_button.padding = nk_vec2( 0.0f, 0.0f );

		// Match the generic button style to the dark blue UI palette.
		uiCtx.style.button.normal = nk_style_item_color( nk_rgba( 40, 48, 60, 255 ) );
		uiCtx.style.button.hover = nk_style_item_color( nk_rgba( 55, 68, 86, 255 ) );
		uiCtx.style.button.active = nk_style_item_color( nk_rgba( 32, 40, 52, 255 ) );
		uiCtx.style.button.border_color = nk_rgba( 70, 82, 98, 255 );
		uiCtx.style.button.text_normal = nk_rgb( 228, 232, 238 );
		uiCtx.style.button.text_hover = nk_rgb( 255, 255, 255 );
		uiCtx.style.button.text_active = nk_rgb( 255, 255, 255 );
		uiCtx.style.button.border = 1.0f * uiScale;
		uiCtx.style.button.rounding = 3.0f * uiScale;
		uiCtx.style.button.padding = nk_vec2( 6.0f * uiScale, 3.0f * uiScale );
	}

	// Clearly distinguish the selected settings tab.
	uiCtx.style.selectable.normal = nk_style_item_color( nk_rgba( 0, 0, 0, 0 ) );
	uiCtx.style.selectable.hover = nk_style_item_color( nk_rgba( 60, 60, 60, 255 ) );
	uiCtx.style.selectable.pressed = nk_style_item_color( nk_rgba( 40, 40, 40, 255 ) );
	uiCtx.style.selectable.normal_active = nk_style_item_color( nk_rgba( 52, 92, 150, 255 ) );
	uiCtx.style.selectable.hover_active = nk_style_item_color( nk_rgba( 68, 112, 178, 255 ) );
	uiCtx.style.selectable.pressed_active = nk_style_item_color( nk_rgba( 40, 72, 120, 255 ) );
	uiCtx.style.selectable.text_normal = nk_rgb( 190, 190, 190 );
	uiCtx.style.selectable.text_hover = nk_rgb( 235, 235, 235 );
	uiCtx.style.selectable.text_normal_active = nk_rgb( 255, 255, 255 );
	uiCtx.style.selectable.text_hover_active = nk_rgb( 255, 255, 255 );

	// Checkbox containers are drawn by CL_Nuklear_ToggleCheckbox, which adds a
	// real check mark; keep Nuklear's own filled cursor invisible.
	{
		float uiScale = CL_Nuklear_Scale();

		uiCtx.style.checkbox.normal = nk_style_item_color( nk_rgba( 38, 44, 54, 255 ) );
		uiCtx.style.checkbox.hover = nk_style_item_color( nk_rgba( 52, 60, 72, 255 ) );
		uiCtx.style.checkbox.active = nk_style_item_color( nk_rgba( 30, 36, 44, 255 ) );
		uiCtx.style.checkbox.cursor_normal = nk_style_item_color( nk_rgba( 0, 0, 0, 0 ) );
		uiCtx.style.checkbox.cursor_hover = nk_style_item_color( nk_rgba( 0, 0, 0, 0 ) );
		uiCtx.style.checkbox.text_normal = nk_rgb( 228, 232, 238 );
		uiCtx.style.checkbox.text_hover = nk_rgb( 255, 255, 255 );
		uiCtx.style.checkbox.text_active = nk_rgb( 255, 255, 255 );
		uiCtx.style.checkbox.text_background = nk_rgba( 0, 0, 0, 0 );
		uiCtx.style.checkbox.border = 1.0f * uiScale;
		uiCtx.style.checkbox.border_color = nk_rgba( 90, 105, 125, 255 );
		uiCtx.style.checkbox.padding = nk_vec2( 2.0f * uiScale, 2.0f * uiScale );
		uiCtx.style.checkbox.spacing = 6.0f * uiScale;

		// Sliders: dark track with a blue filled portion and a bright thumb.
		uiCtx.style.slider.normal = nk_style_item_color( nk_rgba( 0, 0, 0, 0 ) );
		uiCtx.style.slider.hover = nk_style_item_color( nk_rgba( 0, 0, 0, 0 ) );
		uiCtx.style.slider.active = nk_style_item_color( nk_rgba( 0, 0, 0, 0 ) );
		uiCtx.style.slider.border_color = nk_rgba( 0, 0, 0, 0 );
		uiCtx.style.slider.bar_normal = nk_rgb( 46, 54, 66 );
		uiCtx.style.slider.bar_hover = nk_rgb( 56, 66, 80 );
		uiCtx.style.slider.bar_active = nk_rgb( 52, 62, 76 );
		uiCtx.style.slider.bar_filled = nk_rgb( 64, 125, 200 );
		uiCtx.style.slider.cursor_normal = nk_style_item_color( nk_rgb( 150, 205, 255 ) );
		uiCtx.style.slider.cursor_hover = nk_style_item_color( nk_rgb( 190, 225, 255 ) );
		uiCtx.style.slider.cursor_active = nk_style_item_color( nk_rgb( 110, 180, 245 ) );
		uiCtx.style.slider.border = 0.0f;
		uiCtx.style.slider.rounding = 3.0f * uiScale;
		uiCtx.style.slider.bar_height = 6.0f * uiScale;
		uiCtx.style.slider.padding = nk_vec2( 0.0f, 0.0f );
		uiCtx.style.slider.cursor_size = nk_vec2( 14.0f * uiScale, 14.0f * uiScale );

		// Progress bar: dark track with a blue filled portion.
		uiCtx.style.progress.normal = nk_style_item_color( nk_rgba( 30, 36, 44, 255 ) );
		uiCtx.style.progress.hover = nk_style_item_color( nk_rgba( 34, 41, 51, 255 ) );
		uiCtx.style.progress.active = nk_style_item_color( nk_rgba( 26, 32, 40, 255 ) );
		uiCtx.style.progress.border_color = nk_rgb( 70, 82, 98 );
		uiCtx.style.progress.cursor_normal = nk_style_item_color( nk_rgb( 64, 125, 200 ) );
		uiCtx.style.progress.cursor_hover = nk_style_item_color( nk_rgb( 78, 145, 225 ) );
		uiCtx.style.progress.cursor_active = nk_style_item_color( nk_rgb( 56, 110, 180 ) );
		uiCtx.style.progress.cursor_border_color = nk_rgb( 64, 125, 200 );
		uiCtx.style.progress.border = 1.0f * uiScale;
		uiCtx.style.progress.rounding = 3.0f * uiScale;
		uiCtx.style.progress.cursor_border = 0.0f;
		uiCtx.style.progress.cursor_rounding = 2.0f * uiScale;
		uiCtx.style.progress.padding = nk_vec2( 2.0f * uiScale, 2.0f * uiScale );

		// Property fields should look like the combo boxes, not stock Nuklear.
		uiCtx.style.property.normal = nk_style_item_color( nk_rgba( 30, 36, 44, 255 ) );
		uiCtx.style.property.hover = nk_style_item_color( nk_rgba( 38, 46, 56, 255 ) );
		uiCtx.style.property.active = nk_style_item_color( nk_rgba( 26, 32, 40, 255 ) );
		uiCtx.style.property.border_color = nk_rgba( 70, 82, 98, 255 );
		uiCtx.style.property.label_normal = nk_rgb( 228, 232, 238 );
		uiCtx.style.property.label_hover = nk_rgb( 255, 255, 255 );
		uiCtx.style.property.label_active = nk_rgb( 255, 255, 255 );
		uiCtx.style.property.border = 1.0f * uiScale;
		uiCtx.style.property.rounding = 3.0f * uiScale;
		uiCtx.style.property.padding = nk_vec2( 3.0f * uiScale, 2.0f * uiScale );
		uiCtx.style.property.inc_button = uiCtx.style.button;
		uiCtx.style.property.dec_button = uiCtx.style.button;
		uiCtx.style.property.edit.normal = nk_style_item_color( nk_rgba( 24, 30, 38, 255 ) );
		uiCtx.style.property.edit.hover = nk_style_item_color( nk_rgba( 30, 36, 44, 255 ) );
		uiCtx.style.property.edit.text_normal = nk_rgb( 228, 232, 238 );
		uiCtx.style.property.edit.text_hover = nk_rgb( 255, 255, 255 );
		uiCtx.style.property.edit.cursor_normal = nk_rgb( 120, 190, 255 );
		uiCtx.style.property.edit.cursor_hover = nk_rgb( 160, 215, 255 );
		uiCtx.style.property.edit.border = 0.0f;
		uiCtx.style.property.edit.padding = nk_vec2( 2.0f * uiScale, 1.0f * uiScale );
	}

	uiMouseX = cls.glconfig.vidWidth / 2;
	uiMouseY = cls.glconfig.vidHeight / 2;
	uiMouseMoved = qtrue;

	uiKeyEventCount = 0;
	uiCharEventCount = 0;
	uiButtonEventCount = 0;
	uiWheel = 0.0f;
	uiCtrlDown = qfalse;
	uiWasActive = qfalse;

	uiInitialized = qtrue;
	uiDrawable = ( uiFontTexture && uiWhiteTexture ) ? qtrue : qfalse;

	Com_DPrintf( "Nuklear UI initialized (%.0fpx font)\n", uiFontHeight );
}

void CL_Nuklear_Shutdown( void ) {
	if ( uiRegistered ) {
		Cmd_UnregisterArray( uiCommands );
		uiRegistered = qfalse;
	}

	if ( !uiInitialized ) {
		return;
	}

	nk_buffer_free( &uiCmds );
	nk_buffer_free( &uiVerts );
	nk_buffer_free( &uiIndices );

	if ( uiFontTexture && re.DestroyUITexture ) {
		re.DestroyUITexture( uiFontTexture );
	}
	if ( uiWhiteTexture && re.DestroyUITexture ) {
		re.DestroyUITexture( uiWhiteTexture );
	}

	uiFontTexture = 0;
	uiWhiteTexture = 0;
	uiWhiteGeneration = 0;
	CL_Nuklear_CloseBindPopup();
	uiBindPopupHideAction = -1;
	uiBindSelectedAction = -1;
	uiBindPopupBounds = nk_rect( 0.0f, 0.0f, 0.0f, 0.0f );
	uiSettingsBounds = nk_rect( 0.0f, 0.0f, 0.0f, 0.0f );

	if ( uiAtlasActive ) {
		nk_font_atlas_clear( &uiAtlas );
		uiAtlasActive = qfalse;
	}

	nk_free( &uiCtx );

	uiFont = NULL;
	uiInitialized = qfalse;
	uiDrawable = qfalse;
	uiWasActive = qfalse;
	uiKeyEventCount = 0;
	uiCharEventCount = 0;
	uiButtonEventCount = 0;
	uiWheel = 0.0f;
	uiRebuildRequested = qfalse;
	CL_Nuklear_ResetDownloadUI();
}

/*
==============================================================================
Download UI state
==============================================================================
*/

static const char *CL_Nuklear_DownloadDisplayName( void ) {
	const char *name = NULL;

	if ( ( clc.bWWWDl || cls.bWWWDlDisconnected ) && cls.originalDownloadName[0] ) {
		name = cls.originalDownloadName;
	} else if ( cl_downloadName && cl_downloadName->string[0] ) {
		name = cl_downloadName->string;
	} else if ( cls.downloadName[0] ) {
		name = cls.downloadName;
	} else if ( cls.originalDownloadName[0] ) {
		name = cls.originalDownloadName;
	}

	return ( name && name[0] ) ? name : "(unknown file)";
}

qboolean CL_Nuklear_DownloadUIAvailable( void ) {
	if ( !uiInitialized || !uiDrawable || !uivm || !re.DrawUI ) {
		return qfalse;
	}
	if ( !com_cl_running || !com_cl_running->integer ) {
		return qfalse;
	}
	return qtrue;
}

static qboolean CL_Nuklear_DownloadProgressActive( void ) {
	if ( !cl_downloadOverlay || !cl_downloadOverlay->integer ) {
		return qfalse;
	}
	return ( clc.downloadMenuActive || cls.bWWWDlDisconnected ) ? qtrue : qfalse;
}

static qboolean CL_Nuklear_DownloadUIActive( void ) {
	if ( !CL_Nuklear_DownloadUIAvailable() ) {
		return qfalse;
	}
	if ( clc.downloadWaitingOnUser ) {
		return qtrue;
	}
	return CL_Nuklear_DownloadProgressActive();
}

static void CL_Nuklear_QueueDownloadAction( uiDownloadAction_t action ) {
	if ( uiDownloadPendingAction == UI_DL_ACTION_NONE ) {
		uiDownloadPendingAction = action;
	}
}

void CL_Nuklear_ResetDownloadUI( void ) {
	uiDownloadPendingAction = UI_DL_ACTION_NONE;
	uiDlSampleStart = 0;
	uiDlSampleTime = 0;
	uiDlSampleCount = 0;
	uiDlRate = 0.0f;
	uiDlHaveRate = qfalse;
}

static void CL_Nuklear_AbortDownload( void ) {
#ifdef USE_CURL
	if ( cls.bWWWDlDisconnected ) {
		DL_Cleanup();
		if ( cls.downloadTempName[0] ) {
			CL_RemoveDownloadedFile( cls.downloadTempName );
		}

		cls.bWWWDlDisconnected = qfalse;
		clc.bWWWDl = qfalse;
		clc.bWWWDlAborting = qfalse;
		clc.downloadMenuActive = qfalse;
		clc.downloadWaitingOnUser = qfalse;
		clc.downloadRestart = qfalse;
		clc.downloadFinished = qfalse;
		clc.downloadList[0] = '\0';
		clc.downloadTime = 0;
		clc.downloadSize = 0;
		clc.downloadCount = 0;
		CL_ClearStaticDownload();
		Cvar_Set( "cl_downloadName", "" );
		Cvar_Set( "ui_dl_running", "0" );
		Cvar_Set( "ui_connecting", "0" );
		CL_Nuklear_ResetDownloadUI();
		return;
	}
#endif

	clc.downloadWaitingOnUser = qfalse;
	clc.downloadMenuActive = qfalse;
	CL_Nuklear_ResetDownloadUI();
	Cbuf_ExecuteText( EXEC_APPEND, "disconnect\n" );
}

void CL_Nuklear_UpdateDownloadUI( void ) {
	uiDownloadAction_t action = uiDownloadPendingAction;
	uiDownloadPendingAction = UI_DL_ACTION_NONE;

	switch ( action ) {
	case UI_DL_ACTION_CONFIRM:
		if ( clc.downloadWaitingOnUser ) {
			CL_BeginDownloadConfirm();
		}
		break;
	case UI_DL_ACTION_SKIP:
		if ( clc.downloadWaitingOnUser ) {
			CL_NextDownload();
		}
		break;
	case UI_DL_ACTION_ABORT:
		if ( clc.downloadWaitingOnUser || CL_Nuklear_DownloadProgressActive() ) {
			CL_Nuklear_AbortDownload();
		}
		break;
	default:
		break;
	}

	// Never leave a connection waiting on a prompt that cannot be drawn.
	if ( clc.downloadWaitingOnUser &&
		( !cl_downloadPrompt || !cl_downloadPrompt->integer || !CL_Nuklear_DownloadUIAvailable() ) ) {
		const char *name = CL_Nuklear_DownloadDisplayName();
		Com_DPrintf( "Download prompt unavailable or disabled, auto-confirming '%s'\n", name );
		CL_BeginDownloadConfirm();
	}
}

/*
==============================================================================
Input
==============================================================================
*/

static qboolean CL_Nuklear_SettingsEnabled( void ) {
	return ( ui_nuklear_settings && ui_nuklear_settings->integer ) ? qtrue : qfalse;
}

static qboolean CL_Nuklear_StatsEnabled( void ) {
	return ( ui_nuklear_stats && ui_nuklear_stats->integer ) ? qtrue : qfalse;
}

static qboolean CL_Nuklear_HasOpenWindows( void ) {
	if ( CL_Nuklear_DownloadUIActive() ) {
		return qtrue;
	}
	if ( !ui_nuklear || !ui_nuklear->integer ) {
		return qfalse;
	}
	return ( CL_Nuklear_SettingsEnabled() || CL_Nuklear_StatsEnabled() ) ? qtrue : qfalse;
}

static void CL_Nuklear_SetMaster( qboolean enabled ) {
	Cvar_SetValue( "ui_nuklear", enabled ? 1 : 0 );
}

static void CL_Nuklear_Toggle_f( void ) {
	if ( ui_nuklear && ui_nuklear->integer && CL_Nuklear_HasOpenWindows() ) {
		CL_Nuklear_CloseBindPopup();
		CL_Nuklear_SetMaster( qfalse );
	} else {
		CL_Nuklear_SetMaster( qtrue );
		Cvar_SetValue( "ui_nuklear_settings", 1 );
	}
	Key_ClearStates();
}

static void CL_Nuklear_SettingsToggle_f( void ) {
	if ( CL_Nuklear_SettingsEnabled() ) {
		Cvar_SetValue( "ui_nuklear_settings", 0 );
		CL_Nuklear_CloseBindPopup();
	} else {
		Cvar_SetValue( "ui_nuklear_settings", 1 );
		CL_Nuklear_SetMaster( qtrue );
	}
	Key_ClearStates();
}

static void CL_Nuklear_StatsToggle_f( void ) {
	if ( CL_Nuklear_StatsEnabled() ) {
		Cvar_SetValue( "ui_nuklear_stats", 0 );
	} else {
		Cvar_SetValue( "ui_nuklear_stats", 1 );
		CL_Nuklear_SetMaster( qtrue );
	}
	Key_ClearStates();
}

static qboolean CL_Nuklear_InputAllowed( void ) {
	if ( !uiInitialized ) {
		return qfalse;
	}

	// No window open means the overlay must not steal game input.
	if ( !CL_Nuklear_HasOpenWindows() ) {
		return qfalse;
	}

	// Console and chat always win. The download UI is modal while shown, but
	// the console key remains an escape hatch; the debug overlay also takes
	// precedence over regular menus/cgame screens; F1/Esc closes it if needed.
	if ( Key_GetCatcher() & ( KEYCATCH_CONSOLE | KEYCATCH_MESSAGE ) ) {
		return qfalse;
	}

	return qtrue;
}

static enum nk_keys CL_Nuklear_MapKey( int key ) {
	if ( uiCtrlDown ) {
		switch ( key ) {
		case K_A:
			return NK_KEY_TEXT_SELECT_ALL;
		case K_C:
			return NK_KEY_COPY;
		case K_V:
			return NK_KEY_PASTE;
		case K_X:
			return NK_KEY_CUT;
		case K_Z:
			return NK_KEY_TEXT_UNDO;
		case K_Y:
			return NK_KEY_TEXT_REDO;
		default:
			break;
		}
	}

	switch ( key ) {
	case K_SHIFT:
		return NK_KEY_SHIFT;
	case K_CTRL:
		return NK_KEY_CTRL;
	case K_ALT:
		return NK_KEY_ALT;
	case K_TAB:
		return NK_KEY_TAB;
	case K_ENTER:
	case K_KP_ENTER:
		return NK_KEY_ENTER;
	case K_BACKSPACE:
		return NK_KEY_BACKSPACE;
	case K_DEL:
	case K_KP_DEL:
		return NK_KEY_DEL;
	case K_INS:
	case K_KP_INS:
		return NK_KEY_TEXT_INSERT_MODE;
	case K_LEFTARROW:
	case K_KP_LEFTARROW:
		return NK_KEY_LEFT;
	case K_RIGHTARROW:
	case K_KP_RIGHTARROW:
		return NK_KEY_RIGHT;
	case K_UPARROW:
	case K_KP_UPARROW:
		return NK_KEY_UP;
	case K_DOWNARROW:
	case K_KP_DOWNARROW:
		return NK_KEY_DOWN;
	case K_HOME:
	case K_KP_HOME:
		return NK_KEY_TEXT_START;
	case K_END:
	case K_KP_END:
		return NK_KEY_TEXT_END;
	case K_PGUP:
	case K_KP_PGUP:
		return NK_KEY_SCROLL_UP;
	case K_PGDN:
	case K_KP_PGDN:
		return NK_KEY_SCROLL_DOWN;
	default:
		break;
	}

	if ( key >= K_F1 && key <= K_F12 ) {
		return (enum nk_keys)( NK_KEY_F1 + ( key - K_F1 ) );
	}

	return NK_KEY_NONE;
}

static qboolean CL_Nuklear_QueueMouseButton( int key, qboolean down ) {
	enum nk_buttons button = NK_BUTTON_LEFT;

	if ( key < K_MOUSE1 || key > K_MOUSE5 ) {
		return qfalse;
	}

	switch ( key ) {
	case K_MOUSE1:
		button = NK_BUTTON_LEFT;
		break;
	case K_MOUSE2:
		button = NK_BUTTON_RIGHT;
		break;
	case K_MOUSE3:
		button = NK_BUTTON_MIDDLE;
		break;
	case K_MOUSE4:
		button = NK_BUTTON_X1;
		break;
	case K_MOUSE5:
		button = NK_BUTTON_X2;
		break;
	default:
		break;
	}

	if ( uiButtonEventCount < UI_MAX_BUTTON_EVENTS ) {
		uiButtonEvent_t *event = &uiButtonEvents[uiButtonEventCount++];
		event->button = button;
		event->x = uiMouseX;
		event->y = uiMouseY;
		event->down = down ? nk_true : nk_false;
	}

	return qtrue;
}

qboolean CL_Nuklear_HandleKey( int key, qboolean down ) {
	enum nk_keys nkKey;

	if ( !CL_Nuklear_InputAllowed() ) {
		return qfalse;
	}

	if ( CL_Nuklear_DownloadUIActive() ) {
		if ( key == K_CONSOLE ) {
			return qfalse;
		}
		if ( key == K_CTRL ) {
			uiCtrlDown = down;
		}
		if ( key == K_MWHEELUP || key == K_MWHEELDOWN ) {
			return qtrue;
		}
		if ( CL_Nuklear_QueueMouseButton( key, down ) ) {
			return qtrue;
		}

		if ( down ) {
			if ( key == K_ESCAPE ) {
				CL_Nuklear_QueueDownloadAction( UI_DL_ACTION_ABORT );
			} else if ( clc.downloadWaitingOnUser &&
				( key == K_ENTER || key == K_KP_ENTER ) ) {
				CL_Nuklear_QueueDownloadAction( UI_DL_ACTION_CONFIRM );
			}
		}

		// The download prompt/progress owns all non-console input while shown.
		return qtrue;
	}

	// A pending key capture owns the next key press, including mouse buttons.
	if ( uiBindCaptureAction >= 0 ) {
		if ( key == K_CONSOLE ) {
			CL_Nuklear_CloseBindPopup();
			return qfalse;
		}

		if ( key == K_ESCAPE ) {
			if ( down ) {
				CL_Nuklear_CloseBindPopup();
			}
			return qtrue;
		}

		if ( down ) {
			if ( uiBindCaptureAction < UI_BIND_DEF_COUNT ) {
				const uiBindDef_t *def = &uiBindDefs[uiBindCaptureAction];

				if ( uiBindCaptureKey >= 0 && uiBindCaptureKey != key ) {
					Key_SetBinding( uiBindCaptureKey, "" );
				}
				Key_SetBinding( key, def->action );
			}

			uiBindCaptureAction = -1;
			uiBindCaptureKey = -1;
		}

		return qtrue;
	}

	// The console key must always reach the engine's hardcoded console path.
	if ( key == K_CONSOLE ) {
		return qfalse;
	}

	// While the overlay is open, F1 is a hardcoded close key so that the same
	// bind that opened it can close it again.
	if ( key == K_F1 && down ) {
		CL_Nuklear_CloseBindPopup();
		Cvar_SetValue( "ui_nuklear", 0 );
		Key_ClearStates();
		return qtrue;
	}

	if ( key == K_ESCAPE ) {
		if ( down ) {
			if ( uiBindPopupAction >= 0 ) {
				CL_Nuklear_CloseBindPopup();
			} else if ( CL_Nuklear_SettingsEnabled() ) {
				Cvar_SetValue( "ui_nuklear_settings", 0 );
				CL_Nuklear_CloseBindPopup();
			} else if ( CL_Nuklear_StatsEnabled() ) {
				Cvar_SetValue( "ui_nuklear_stats", 0 );
			} else {
				CL_Nuklear_SetMaster( qfalse );
				Key_ClearStates();
			}
		}
		return qtrue;
	}

	if ( key == K_CTRL ) {
		uiCtrlDown = down;
	}

	if ( key == K_MWHEELUP || key == K_MWHEELDOWN ) {
		if ( down ) {
			uiWheel += ( key == K_MWHEELUP ) ? 1.0f : -1.0f;
		}
		return qtrue;
	}

	if ( CL_Nuklear_QueueMouseButton( key, down ) ) {
		return qtrue;
	}

	nkKey = CL_Nuklear_MapKey( key );
	if ( nkKey != NK_KEY_NONE && uiKeyEventCount < UI_MAX_KEY_EVENTS ) {
		uiKeyEvent_t *event = &uiKeyEvents[uiKeyEventCount++];
		event->key = nkKey;
		event->down = down ? nk_true : nk_false;
	}

	// Consume every other key while the overlay has input focus so game binds
	// and cgame input do not fire underneath it.
	return qtrue;
}

qboolean CL_Nuklear_HandleChar( int ch ) {
	if ( !CL_Nuklear_InputAllowed() ) {
		return qfalse;
	}

	if ( uiCharEventCount < UI_MAX_CHAR_EVENTS ) {
		uiCharEvents[uiCharEventCount++] = ch;
	}

	return qtrue;
}

qboolean CL_Nuklear_HandleMouse( int dx, int dy ) {
	if ( !CL_Nuklear_InputAllowed() ) {
		return qfalse;
	}

	uiMouseX += dx;
	uiMouseY += dy;

	if ( uiMouseX < 0 ) {
		uiMouseX = 0;
	} else if ( uiMouseX >= cls.glconfig.vidWidth ) {
		uiMouseX = cls.glconfig.vidWidth - 1;
	}

	if ( uiMouseY < 0 ) {
		uiMouseY = 0;
	} else if ( uiMouseY >= cls.glconfig.vidHeight ) {
		uiMouseY = cls.glconfig.vidHeight - 1;
	}

	uiMouseMoved = qtrue;

	return qtrue;
}

/*
==============================================================================
Frame / drawing
==============================================================================
*/

static void CL_Nuklear_FeedInput( void ) {
	int i;

	nk_input_begin( &uiCtx );

	if ( uiMouseMoved ) {
		nk_input_motion( &uiCtx, uiMouseX, uiMouseY );
		uiMouseMoved = qfalse;
	}

	for ( i = 0; i < uiKeyEventCount; i++ ) {
		nk_input_key( &uiCtx, uiKeyEvents[i].key, uiKeyEvents[i].down );
	}

	for ( i = 0; i < uiCharEventCount; i++ ) {
		nk_input_char( &uiCtx, (char)uiCharEvents[i] );
	}

	for ( i = 0; i < uiButtonEventCount; i++ ) {
		nk_input_button( &uiCtx, uiButtonEvents[i].button,
			uiButtonEvents[i].x, uiButtonEvents[i].y, uiButtonEvents[i].down );
	}

	if ( uiWheel != 0.0f ) {
		nk_input_scroll( &uiCtx, nk_vec2( 0.0f, uiWheel ) );
		uiWheel = 0.0f;
	}

	nk_input_end( &uiCtx );

	uiKeyEventCount = 0;
	uiCharEventCount = 0;
	uiButtonEventCount = 0;
}

static Q_PRINTF_FUNC(2, 3) void CL_Nuklear_StatsRow( const char *label, const char *fmt, ... ) {
	char value[128];
	va_list argptr;
	float rowHeight = uiFontHeight + 6.0f;

	va_start( argptr, fmt );
	Q_vsnprintf( value, sizeof( value ), fmt, argptr );
	va_end( argptr );

	nk_layout_row_dynamic( &uiCtx, rowHeight, 2 );
	nk_label( &uiCtx, label, NK_TEXT_LEFT );
	nk_label( &uiCtx, value, NK_TEXT_RIGHT );
}

static float CL_Nuklear_RowHeight( void ) {
	return uiFontHeight + 6.0f;
}

static const char *CL_Nuklear_CvarString( const char *name, const char *fallback ) {
	const char *value = Cvar_VariableString( name );

	return ( value && *value ) ? value : fallback;
}

static void CL_Nuklear_SettingsHeader( const char *title, const char *note ) {
	float scale = CL_Nuklear_Scale();
	float rowHeight = CL_Nuklear_RowHeight();
	struct nk_rect bounds;
	struct nk_rect textRect;
	struct nk_color textColor = nk_rgb( 240, 245, 250 );
	int titleLength = (int)strlen( title );

	nk_layout_row_dynamic( &uiCtx, rowHeight * 1.4f, 1 );
	bounds = CL_Nuklear_ScrolledWidgetBounds();

	textRect.x = bounds.x;
	textRect.y = bounds.y + ( bounds.h - uiCtx.style.font->height ) * 0.5f;
	textRect.w = bounds.w;
	textRect.h = uiCtx.style.font->height;

	nk_draw_text( nk_window_get_canvas( &uiCtx ), textRect, title, titleLength,
		uiCtx.style.font, uiCtx.style.window.background, textColor );
	textRect.x += 1.0f * scale;
	nk_draw_text( nk_window_get_canvas( &uiCtx ), textRect, title, titleLength,
		uiCtx.style.font, uiCtx.style.window.background, textColor );

	if ( note && *note ) {
		nk_layout_row_dynamic( &uiCtx, rowHeight * 1.2f, 1 );
		nk_label_colored_wrap( &uiCtx, note, nk_rgb( 175, 175, 175 ) );
	}
}

static void CL_Nuklear_StatsWindow( const refRenderStats_t *stats, float fps ) {
	refRenderStats_t empty;
	float scale = CL_Nuklear_Scale();
	float rowHeight = CL_Nuklear_RowHeight();
	float windowWidth = 380.0f * scale;
	float windowHeight = 320.0f * scale;
	struct nk_rect bounds = nk_rect( 20.0f * scale, 20.0f * scale, windowWidth, windowHeight );
	nk_flags flags = NK_WINDOW_BORDER | NK_WINDOW_MOVABLE | NK_WINDOW_SCALABLE |
		NK_WINDOW_TITLE | NK_WINDOW_CLOSABLE | NK_WINDOW_MINIMIZABLE | NK_WINDOW_NO_SCROLLBAR;

	if ( !stats ) {
		Com_Memset( &empty, 0, sizeof( empty ) );
		stats = &empty;
	}

	if ( nk_begin( &uiCtx, "Render Stats", bounds, flags ) ) {
		nk_layout_row_dynamic( &uiCtx, rowHeight * 1.3f, 1 );
		nk_label( &uiCtx, "Client-side Nuklear UI / OpenGL renderer", NK_TEXT_LEFT );

		CL_Nuklear_StatsRow( "Resolution", "%d x %d",
			cls.glconfig.vidWidth, cls.glconfig.vidHeight );
		CL_Nuklear_StatsRow( "Frame", "%d", stats->frameCount );
		CL_Nuklear_StatsRow( "FPS", "%.1f", fps );
		CL_Nuklear_StatsRow( "Backend", "%d ms", stats->backendMsec );
		CL_Nuklear_StatsRow( "Shaders", "%d", stats->numShaders );
		CL_Nuklear_StatsRow( "Images", "%d", stats->numImages );
		CL_Nuklear_StatsRow( "Draw batches", "%d", stats->shaderBatches );
		CL_Nuklear_StatsRow( "Surfaces", "%d", stats->surfaces );
		CL_Nuklear_StatsRow( "Vertices", "%d", stats->vertices );
		CL_Nuklear_StatsRow( "Triangles", "%d", stats->indexes / 3 );
		CL_Nuklear_StatsRow( "Overdraw", "%.2fx", stats->overdraw );
	}

	nk_end( &uiCtx );

	if ( nk_window_is_hidden( &uiCtx, "Render Stats" ) ) {
		Cvar_SetValue( "ui_nuklear_stats", 0 );
	}
}

/*
==============================================================================
Settings pages

The pages are deliberately stubs for now.  The layout and tab structure are
real so the next phase can replace the placeholder rows with cvar-backed
widgets without moving anything around.
==============================================================================
*/

static float CL_Nuklear_BindWindowHeight( int count, qboolean capturing ) {
	float rowHeight = CL_Nuklear_RowHeight();
	float headerHeight = uiFontHeight + 2.0f * uiCtx.style.window.header.padding.y;
	float padding = uiCtx.style.window.padding.y;
	float spacing = uiCtx.style.window.spacing.y;
	float height = headerHeight + padding * 2.0f + spacing;

	if ( capturing ) {
		height += rowHeight * 1.2f + spacing;
	}

	if ( count > 0 ) {
		height += rowHeight * 1.1f + spacing;	// Unbind all
	} else {
		height += rowHeight + spacing;			// No keys bound
	}

	height += (float)count * ( rowHeight + spacing );
	height += rowHeight * 1.1f + spacing;		// Bind another key
	height += 8.0f;								// border/rounding slack

	return height;
}

static void CL_Nuklear_OpenBindPopup( int actionIndex, int count, float anchorY ) {
	float scale = CL_Nuklear_Scale();
	float width = 340.0f * scale;
	float height = CL_Nuklear_BindWindowHeight( count, qfalse );
	float gap = 10.0f * scale;
	float x;
	float y = anchorY;

	// Prefer the right edge of the settings window, then fall back to its left.
	if ( uiSettingsBounds.w > 0.0f ) {
		x = uiSettingsBounds.x + uiSettingsBounds.w + gap;
		if ( x + width > cls.glconfig.vidWidth - gap ) {
			x = uiSettingsBounds.x - width - gap;
		}
	} else {
		x = ( cls.glconfig.vidWidth - width ) * 0.5f;
	}

	if ( x < gap ) {
		x = gap;
	}
	if ( x + width > cls.glconfig.vidWidth - gap ) {
		x = cls.glconfig.vidWidth - gap - width;
	}

	if ( y + height > cls.glconfig.vidHeight - gap ) {
		y = cls.glconfig.vidHeight - gap - height;
	}
	if ( y < gap ) {
		y = gap;
	}

	uiBindPopupBounds = nk_rect( x, y, width, height );
	uiBindPopupAction = actionIndex;
	uiBindPopupShownAction = -1;
}

static void CL_Nuklear_BindWindow( int actionIndex ) {
	char title[160];
	char keyName[64];
	int boundKeys[UI_BIND_MAX_KEYS];
	int count;
	int i;
	float scale = CL_Nuklear_Scale();
	float rowHeight = CL_Nuklear_RowHeight();
	qboolean capturing;
	struct nk_rect bounds;
	const uiBindDef_t *def;
	nk_flags flags = NK_WINDOW_BORDER | NK_WINDOW_MOVABLE | NK_WINDOW_TITLE |
		NK_WINDOW_CLOSABLE;

	if ( actionIndex < 0 || actionIndex >= UI_BIND_DEF_COUNT ) {
		CL_Nuklear_CloseBindPopup();
		return;
	}

	def = &uiBindDefs[actionIndex];
	Com_sprintf( title, sizeof( title ), "All keys bound to %s", def->label );

	count = CL_Nuklear_CollectBindings( def->action, boundKeys, UI_BIND_MAX_KEYS );
	capturing = ( uiBindCaptureAction == actionIndex ) ? qtrue : qfalse;

	// Keep the window compact: its height follows the number of rows.
	bounds = uiBindPopupBounds;
	if ( bounds.w <= 0.0f ) {
		bounds = nk_rect( 0.0f, 0.0f, 340.0f * scale, 200.0f * scale );
	}
	bounds.h = CL_Nuklear_BindWindowHeight( count, capturing );
	uiBindPopupBounds = bounds;
	nk_window_set_bounds( &uiCtx, title, bounds );

	if ( uiBindPopupShownAction != actionIndex ) {
		// Re-show a window that was hidden by its title-bar close button.
		nk_window_show( &uiCtx, title, NK_SHOWN );
		uiBindPopupShownAction = actionIndex;
	}

	if ( nk_begin( &uiCtx, title, bounds, flags ) ) {
		uiBindPopupBounds = nk_window_get_bounds( &uiCtx );

		if ( capturing ) {
			nk_layout_row_dynamic( &uiCtx, rowHeight * 1.2f, 1 );
			nk_label_colored( &uiCtx, "Press a key to bind (Esc cancels)",
				NK_TEXT_LEFT, nk_rgb( 255, 210, 90 ) );
		}

		if ( count > 0 ) {
			nk_layout_row_dynamic( &uiCtx, rowHeight * 1.1f, 1 );
			if ( nk_button_label( &uiCtx, "Unbind all" ) ) {
				CL_Nuklear_UnbindAction( def->action );
				count = 0;
			}
		} else {
			nk_layout_row_dynamic( &uiCtx, rowHeight, 1 );
			nk_label_colored( &uiCtx, "No keys bound", NK_TEXT_LEFT, nk_rgb( 175, 175, 175 ) );
		}

		for ( i = 0; i < count && i < UI_BIND_MAX_KEYS; i++ ) {
			Key_KeynumToStringBuf( boundKeys[i], keyName, sizeof( keyName ) );
			Q_strupr( keyName );

			nk_layout_row_begin( &uiCtx, NK_DYNAMIC, rowHeight, 3 );

			nk_layout_row_push( &uiCtx, 0.50f );
			nk_label( &uiCtx, keyName, NK_TEXT_LEFT );

			nk_layout_row_push( &uiCtx, 0.25f );
			if ( nk_button_label( &uiCtx, "Rebind" ) ) {
				uiBindCaptureAction = actionIndex;
				uiBindCaptureKey = boundKeys[i];
			}

			nk_layout_row_push( &uiCtx, 0.25f );
			if ( nk_button_label( &uiCtx, "Unbind" ) ) {
				Key_SetBinding( boundKeys[i], "" );
			}

			nk_layout_row_end( &uiCtx );
		}

		nk_layout_row_dynamic( &uiCtx, rowHeight * 1.1f, 1 );
		if ( nk_button_label( &uiCtx, "Bind another key" ) ) {
			uiBindCaptureAction = actionIndex;
			uiBindCaptureKey = -1;
		}
	}
	nk_end( &uiCtx );

	if ( nk_window_is_closed( &uiCtx, title ) || nk_window_is_hidden( &uiCtx, title ) ) {
		CL_Nuklear_CloseBindPopup();
	}
}

static struct nk_rect CL_Nuklear_ScrolledWidgetBounds( void ) {
	struct nk_rect bounds = nk_layout_widget_bounds( &uiCtx );
	struct nk_panel *panel = nk_window_get_panel( &uiCtx );

	/*
	 * nk_layout_widget_bounds returns the unscrolled layout position.  Widgets
	 * themselves are placed at at_y - offset_y, so custom row backgrounds need
	 * the same scroll offset or they drift while the list scrolls.
	 */
	if ( panel ) {
		if ( panel->offset_x ) {
			bounds.x -= (float)*panel->offset_x;
		}
		if ( panel->offset_y ) {
			bounds.y -= (float)*panel->offset_y;
		}
	}

	// Layout rows reserve style.window.spacing.y between widgets; match the
	// actual widget height so the background does not bleed into the next row.
	bounds.h -= uiCtx.style.window.spacing.y;
	if ( bounds.h < 1.0f ) {
		bounds.h = 1.0f;
	}

	return bounds;
}

static void CL_Nuklear_BindColumnWidths( float *actionWidth, float *bindWidth, float *plusWidth ) {
	const char *plusText = "++";
	float scale = CL_Nuklear_Scale();
	float spacing = uiCtx.style.window.spacing.x;
	float rowWidth = nk_layout_widget_bounds( &uiCtx ).w;
	float available = rowWidth - 3.0f * spacing;
	float textWidth = uiCtx.style.font->width( uiCtx.style.font->userdata,
		uiCtx.style.font->height, plusText, 2 );
	float padding = 3.0f * scale;

	*plusWidth = textWidth + 2.0f * ( padding + uiCtx.style.button.border +
		uiCtx.style.button.rounding );
	if ( available < 1.0f ) {
		available = 1.0f;
	}
	if ( *plusWidth > available * 0.20f ) {
		*plusWidth = available * 0.20f;
	}

	*bindWidth = ( available - *plusWidth ) * ( 0.255f / 0.95f );
	*actionWidth = available - *plusWidth - 2.0f * ( *bindWidth );
}

static void CL_Nuklear_BindRow( int actionIndex, qboolean stripe ) {
	char firstKey[64] = "-";
	char secondKey[64] = "-";
	char tooltip[256];
	int boundKeys[UI_BIND_MAX_KEYS];
	int count;
	float scale = CL_Nuklear_Scale();
	float actionWidth, bindWidth, plusWidth;
	struct nk_rect rowBounds;
	struct nk_rect plusRect;
	struct nk_rect rowRect;
	struct nk_color buttonColor;
	struct nk_color buttonHover;
	struct nk_color buttonActive;
	struct nk_color actionColor;
	struct nk_color keyColor;
	struct nk_color rowColor;
	const uiBindDef_t *def = &uiBindDefs[actionIndex];
	qboolean selected;
	qboolean hovered;
	int clicked;

	count = CL_Nuklear_CollectBindings( def->action, boundKeys, UI_BIND_MAX_KEYS );

	if ( count > 0 ) {
		Key_KeynumToStringBuf( boundKeys[0], firstKey, sizeof( firstKey ) );
		Q_strupr( firstKey );
	}
	if ( count > 1 ) {
		Key_KeynumToStringBuf( boundKeys[1], secondKey, sizeof( secondKey ) );
		Q_strupr( secondKey );
	}

	if ( count > 2 ) {
		buttonColor = nk_rgba( 150, 45, 45, 255 );
		buttonHover = nk_rgba( 185, 60, 60, 255 );
		buttonActive = nk_rgba( 110, 30, 30, 255 );
	} else {
		buttonColor = nk_rgba( 45, 90, 160, 255 );
		buttonHover = nk_rgba( 70, 120, 200, 255 );
		buttonActive = nk_rgba( 35, 70, 130, 255 );
	}

	nk_layout_row_begin( &uiCtx, NK_STATIC, CL_Nuklear_RowHeight(), 4 );
	CL_Nuklear_BindColumnWidths( &actionWidth, &bindWidth, &plusWidth );

	rowBounds = CL_Nuklear_ScrolledWidgetBounds();
	selected = ( uiBindSelectedAction == actionIndex ||
		uiBindPopupAction == actionIndex ) ? qtrue : qfalse;
	hovered = nk_input_is_mouse_hovering_rect( &uiCtx.input, rowBounds );

	if ( selected ) {
		rowColor = nk_rgba( 54, 78, 110, 255 );
	} else if ( hovered ) {
		rowColor = nk_rgba( 64, 84, 110, 220 );
	} else if ( stripe ) {
		rowColor = nk_rgba( 255, 255, 255, 18 );
	} else {
		rowColor = nk_rgba( 0, 0, 0, 0 );
	}

	if ( rowColor.a ) {
		nk_fill_rect( nk_window_get_canvas( &uiCtx ), rowBounds, 0, rowColor );
	}
	if ( selected ) {
		struct nk_rect accent = rowBounds;

		accent.w = 3.0f * scale;
		nk_fill_rect( nk_window_get_canvas( &uiCtx ), accent, 0,
			nk_rgba( 90, 150, 230, 255 ) );
	}

	actionColor = ( selected || hovered ) ? nk_rgb( 255, 255, 255 ) : nk_rgb( 226, 228, 234 );
	keyColor = ( selected || hovered ) ? nk_rgb( 210, 228, 250 ) : nk_rgb( 168, 195, 225 );

	nk_layout_row_push( &uiCtx, actionWidth );
	nk_label_colored( &uiCtx, def->label, NK_TEXT_LEFT, actionColor );

	nk_layout_row_push( &uiCtx, bindWidth );
	nk_label_colored( &uiCtx, firstKey, NK_TEXT_LEFT, keyColor );

	nk_layout_row_push( &uiCtx, bindWidth );
	nk_label_colored( &uiCtx, secondKey, NK_TEXT_LEFT, keyColor );

	nk_layout_row_push( &uiCtx, plusWidth );
	plusRect = nk_widget_bounds( &uiCtx );

	nk_style_push_style_item( &uiCtx, &uiCtx.style.button.normal, nk_style_item_color( buttonColor ) );
	nk_style_push_style_item( &uiCtx, &uiCtx.style.button.hover, nk_style_item_color( buttonHover ) );
	nk_style_push_style_item( &uiCtx, &uiCtx.style.button.active, nk_style_item_color( buttonActive ) );
	nk_style_push_color( &uiCtx, &uiCtx.style.button.text_normal, nk_rgb( 255, 255, 255 ) );
	nk_style_push_color( &uiCtx, &uiCtx.style.button.text_hover, nk_rgb( 255, 255, 255 ) );
	nk_style_push_color( &uiCtx, &uiCtx.style.button.text_active, nk_rgb( 255, 255, 255 ) );
	nk_style_push_vec2( &uiCtx, &uiCtx.style.button.padding,
		nk_vec2( 3.0f * scale, uiCtx.style.button.padding.y ) );

	clicked = nk_button_label( &uiCtx, "++" );

	nk_style_pop_vec2( &uiCtx );
	nk_style_pop_color( &uiCtx );
	nk_style_pop_color( &uiCtx );
	nk_style_pop_color( &uiCtx );
	nk_style_pop_style_item( &uiCtx );
	nk_style_pop_style_item( &uiCtx );
	nk_style_pop_style_item( &uiCtx );

	nk_layout_row_end( &uiCtx );

	rowRect = rowBounds;
	rowRect.w = plusRect.x - rowBounds.x;
	if ( rowRect.w < 1.0f ) {
		rowRect.w = 1.0f;
	}

	if ( nk_input_is_mouse_click_in_rect( &uiCtx.input, NK_BUTTON_LEFT, rowRect ) ) {
		uiBindSelectedAction = actionIndex;
	}

	if ( clicked ) {
		uiBindSelectedAction = actionIndex;
		if ( uiBindPopupAction == actionIndex ) {
			CL_Nuklear_CloseBindPopup();
		} else {
			if ( uiBindPopupAction >= 0 ) {
				CL_Nuklear_CloseBindPopup();
			}
			CL_Nuklear_OpenBindPopup( actionIndex, count, plusRect.y );
		}
	}

	if ( uiBindPopupAction < 0 && uiBindCaptureAction < 0 ) {
		if ( nk_input_is_mouse_hovering_rect( &uiCtx.input, plusRect ) ) {
			nk_tooltipf( &uiCtx, "Show all bindings for %s", def->label );
			uiTooltipShown = qtrue;
		} else if ( nk_input_is_mouse_hovering_rect( &uiCtx.input, rowRect ) ) {
			if ( def->description && *def->description ) {
				Com_sprintf( tooltip, sizeof( tooltip ), "%s (%s)",
					def->description, def->action );
			} else {
				Com_sprintf( tooltip, sizeof( tooltip ), "Action: %s", def->action );
			}
			nk_tooltip( &uiCtx, tooltip );
			uiTooltipShown = qtrue;
		}
	}
}

static void CL_Nuklear_SettingsControls( void ) {
	const char *lastGroup = NULL;
	float scale = CL_Nuklear_Scale();
	float rowHeight = CL_Nuklear_RowHeight();
	struct nk_vec2 contentSize = nk_window_get_content_region_size( &uiCtx );
	float listHeight = contentSize.y -
		( rowHeight * 3.95f + uiCtx.style.window.spacing.y * 4.0f );
	float actionWidth, bindWidth, plusWidth;
	qboolean stripe = qfalse;
	int cat, i;

	CL_Nuklear_SettingsHeader( "Key Binds",
		"Click ++ for every key bound to an action. Rebind/Unbind in that window; Esc closes it." );

	if ( listHeight < 160.0f * scale ) {
		listHeight = 160.0f * scale;
	}

	nk_layout_row_dynamic( &uiCtx, listHeight, 1 );
	if ( nk_group_begin( &uiCtx, "Bind list", NK_WINDOW_BORDER ) ) {
		nk_layout_row_begin( &uiCtx, NK_STATIC, rowHeight * 1.1f, 4 );
		CL_Nuklear_BindColumnWidths( &actionWidth, &bindWidth, &plusWidth );
		nk_layout_row_push( &uiCtx, actionWidth );
		nk_label( &uiCtx, "Action", NK_TEXT_LEFT );
		nk_layout_row_push( &uiCtx, bindWidth );
		nk_label( &uiCtx, "Binding", NK_TEXT_LEFT );
		nk_layout_row_push( &uiCtx, bindWidth );
		nk_label( &uiCtx, "Binding", NK_TEXT_LEFT );
		nk_layout_row_push( &uiCtx, plusWidth );
		nk_label( &uiCtx, "", NK_TEXT_LEFT );
		nk_layout_row_end( &uiCtx );

		for ( cat = 0; cat < UI_BIND_CAT_COUNT; cat++ ) {
			if ( !CL_Nuklear_CollapsibleHeader( uiBindCategoryNames[cat],
				&uiBindCategoryOpen[cat] ) ) {
				continue;
			}

			lastGroup = NULL;
			stripe = qfalse;

			for ( i = 0; i < UI_BIND_DEF_COUNT; i++ ) {
				const uiBindDef_t *def = &uiBindDefs[i];

				if ( def->category != (uiBindCategory_t)cat ) {
					continue;
				}

				if ( def->group && ( !lastGroup || Q_stricmp( lastGroup, def->group ) ) ) {
					nk_layout_row_dynamic( &uiCtx, rowHeight * 1.15f, 1 );
					nk_label_colored( &uiCtx, def->group, NK_TEXT_LEFT,
						nk_rgb( 150, 180, 220 ) );
					lastGroup = def->group;
					stripe = qfalse;
				}

				CL_Nuklear_BindRow( i, stripe );
				stripe = stripe ? qfalse : qtrue;
			}
		}

		if ( uiBindCaptureAction >= 0 ) {
			nk_layout_row_dynamic( &uiCtx, rowHeight * 1.2f, 1 );
			nk_label_colored( &uiCtx, "Press a key to bind it, or Esc to cancel.",
				NK_TEXT_LEFT, nk_rgb( 255, 210, 90 ) );
		}

		nk_group_end( &uiCtx );
	}
}

static uiRendererMask_t CL_Nuklear_ActiveRendererMask( void ) {
	const char *renderer = Cvar_VariableString( "cl_renderer" );

	if ( renderer && !Q_stricmp( renderer, "vulkan" ) ) {
		return UI_RENDERER_VULKAN;
	}

	return UI_RENDERER_OPENGL;
}

static qboolean CL_Nuklear_RendererAllowed( uiRendererMask_t renderers ) {
	return ( renderers & CL_Nuklear_ActiveRendererMask() ) ? qtrue : qfalse;
}

static qboolean CL_Nuklear_CvarPresent( const char *name ) {
	const char *value = Cvar_VariableString( name );

	return ( value && *value ) ? qtrue : qfalse;
}

static int CL_Nuklear_LatchedInt( const char *name ) {
	return atoi( Cvar_LatchedVariableString( name ) );
}

static float CL_Nuklear_LatchedFloat( const char *name ) {
	return (float)atof( Cvar_LatchedVariableString( name ) );
}

static qboolean CL_Nuklear_CollapsibleHeader( const char *title, nk_bool *open ) {
	float scale = CL_Nuklear_Scale();
	float rowHeight = CL_Nuklear_RowHeight() * 1.55f;
	struct nk_rect bounds;
	struct nk_color background;
	struct nk_color textColor = nk_rgb( 240, 245, 250 );
	struct nk_command_buffer *canvas;
	qboolean hovered;

	nk_layout_row_dynamic( &uiCtx, rowHeight, 1 );
	bounds = CL_Nuklear_ScrolledWidgetBounds();
	hovered = nk_input_is_mouse_hovering_rect( &uiCtx.input, bounds );

	if ( nk_input_is_mouse_click_in_rect( &uiCtx.input, NK_BUTTON_LEFT, bounds ) ) {
		*open = *open ? nk_false : nk_true;
	}

	if ( hovered ) {
		background = nk_rgba( 64, 100, 148, 255 );
	} else if ( *open ) {
		background = nk_rgba( 52, 84, 124, 255 );
	} else {
		background = nk_rgba( 38, 48, 62, 255 );
	}

	canvas = nk_window_get_canvas( &uiCtx );
	nk_fill_rect( canvas, bounds, 0, background );

	{
		float triSize = 7.0f * scale;
		float triX = bounds.x + 10.0f * scale;
		float triY = bounds.y + bounds.h * 0.5f;

		if ( *open ) {
			nk_fill_triangle( canvas,
				triX, triY - triSize * 0.5f,
				triX + triSize, triY - triSize * 0.5f,
				triX + triSize * 0.5f, triY + triSize * 0.5f,
				textColor );
		} else {
			nk_fill_triangle( canvas,
				triX, triY - triSize * 0.5f,
				triX, triY + triSize * 0.5f,
				triX + triSize * 0.85f, triY,
				textColor );
		}

		{
			struct nk_rect textRect;
			int titleLength = (int)strlen( title );

			textRect.x = triX + triSize + 10.0f * scale;
			textRect.y = bounds.y + ( bounds.h - uiCtx.style.font->height ) * 0.5f;
			textRect.w = bounds.x + bounds.w - textRect.x - 8.0f * scale;
			textRect.h = uiCtx.style.font->height;

			nk_draw_text( canvas, textRect, title, titleLength,
				uiCtx.style.font, background, textColor );

			// A second pass at +1px gives the headers a stronger, bolder look
			// without needing a second baked font.
			textRect.x += 1.0f * scale;
			nk_draw_text( canvas, textRect, title, titleLength,
				uiCtx.style.font, background, textColor );
		}
	}

	return *open ? qtrue : qfalse;
}

static void CL_Nuklear_SettingsNote( const char *note ) {
	if ( !note || !*note ) {
		return;
	}

	nk_layout_row_dynamic( &uiCtx, CL_Nuklear_RowHeight() * 1.2f, 1 );
	nk_label_colored_wrap( &uiCtx, note, nk_rgb( 165, 172, 182 ) );
}

static qboolean CL_Nuklear_SettingsSection( const char *title, nk_bool *open,
	const char *note ) {
	qboolean opened = CL_Nuklear_CollapsibleHeader( title, open );

	if ( opened ) {
		CL_Nuklear_SettingsNote( note );
	}

	return opened;
}

static qboolean CL_Nuklear_ToggleCheckbox( const char *label, nk_bool *active ) {
	struct nk_rect row = nk_widget_bounds( &uiCtx );
	float scale = CL_Nuklear_Scale();
	float selectorSize = uiCtx.style.font->height;
	float border = uiCtx.style.checkbox.border;
	float padding = uiCtx.style.checkbox.padding.x;
	struct nk_rect select;
	struct nk_rect cursor;
	qboolean changed;

	changed = nk_checkbox_label( &uiCtx, label, active );

	if ( !*active ) {
		return changed;
	}

	select.x = row.x;
	select.y = row.y + row.h * 0.5f - selectorSize * 0.5f;
	select.w = selectorSize;
	select.h = selectorSize;

	cursor.x = select.x + padding + border;
	cursor.y = select.y + padding + border;
	cursor.w = select.w - 2.0f * ( padding + border );
	cursor.h = select.h - 2.0f * ( padding + border );

	if ( cursor.w > 1.0f && cursor.h > 1.0f ) {
		float thickness = 2.5f * scale;
		struct nk_command_buffer *canvas = nk_window_get_canvas( &uiCtx );
		struct nk_color checkColor = nk_rgb( 230, 242, 255 );

		nk_stroke_line( canvas,
			cursor.x + cursor.w * 0.12f, cursor.y + cursor.h * 0.52f,
			cursor.x + cursor.w * 0.42f, cursor.y + cursor.h * 0.82f,
			thickness, checkColor );
		nk_stroke_line( canvas,
			cursor.x + cursor.w * 0.42f, cursor.y + cursor.h * 0.82f,
			cursor.x + cursor.w * 0.90f, cursor.y + cursor.h * 0.18f,
			thickness, checkColor );
	}

	return changed;
}

static void CL_Nuklear_VideoCheckbox( const char *cvar, const char *label,
	uiRendererMask_t renderers ) {
	nk_bool checked;

	if ( !CL_Nuklear_RendererAllowed( renderers ) || !CL_Nuklear_CvarPresent( cvar ) ) {
		return;
	}

	checked = CL_Nuklear_LatchedInt( cvar ) ? nk_true : nk_false;

	nk_layout_row_dynamic( &uiCtx, CL_Nuklear_RowHeight(), 1 );
	if ( CL_Nuklear_ToggleCheckbox( label, &checked ) ) {
		Cvar_SetValue( cvar, checked ? 1 : 0 );
	}
}

static int CL_Nuklear_ComboIndexInt( const int *values, int count, int current ) {
	int i;

	for ( i = 0; i < count; i++ ) {
		if ( values[i] == current ) {
			return i;
		}
	}

	return 0;
}

static int CL_Nuklear_ComboIndexString( const char *const *values, int count,
	const char *current ) {
	int i;

	for ( i = 0; i < count; i++ ) {
		if ( !Q_stricmp( values[i], current ) ) {
			return i;
		}
	}

	return 0;
}

static void CL_Nuklear_VideoComboInt( const char *cvar, const char *label,
	const char *const *items, const int *values, int count, uiRendererMask_t renderers ) {
	float scale = CL_Nuklear_Scale();
	int selected, newSelected;

	if ( !CL_Nuklear_RendererAllowed( renderers ) || !CL_Nuklear_CvarPresent( cvar ) ) {
		return;
	}

	selected = CL_Nuklear_ComboIndexInt( values, count, CL_Nuklear_LatchedInt( cvar ) );

	nk_layout_row_begin( &uiCtx, NK_DYNAMIC, CL_Nuklear_RowHeight(), 2 );
	nk_layout_row_push( &uiCtx, 0.45f );
	nk_label( &uiCtx, label, NK_TEXT_LEFT );
	nk_layout_row_push( &uiCtx, 0.55f );
	newSelected = nk_combo( &uiCtx, items, count, selected,
		(int)CL_Nuklear_RowHeight(), nk_vec2( 320.0f * scale, 420.0f * scale ) );
	nk_layout_row_end( &uiCtx );

	if ( newSelected != selected ) {
		Cvar_SetValue( cvar, (float)values[newSelected] );
	}
}

static void CL_Nuklear_VideoComboString( const char *cvar, const char *label,
	const char *const *items, const char *const *values, int count,
	uiRendererMask_t renderers ) {
	float scale = CL_Nuklear_Scale();
	int selected, newSelected;

	if ( !CL_Nuklear_RendererAllowed( renderers ) ) {
		return;
	}

	selected = CL_Nuklear_ComboIndexString( values, count, Cvar_LatchedVariableString( cvar ) );

	nk_layout_row_begin( &uiCtx, NK_DYNAMIC, CL_Nuklear_RowHeight(), 2 );
	nk_layout_row_push( &uiCtx, 0.45f );
	nk_label( &uiCtx, label, NK_TEXT_LEFT );
	nk_layout_row_push( &uiCtx, 0.55f );
	newSelected = nk_combo( &uiCtx, items, count, selected,
		(int)CL_Nuklear_RowHeight(), nk_vec2( 320.0f * scale, 420.0f * scale ) );
	nk_layout_row_end( &uiCtx );

	if ( newSelected != selected ) {
		Cvar_Set( cvar, values[newSelected] );
	}
}

static void CL_Nuklear_VideoPropertyInt( const char *cvar, const char *label,
	int minValue, int maxValue, uiRendererMask_t renderers, int id ) {
	char hiddenName[16];
	int value;
	int i;

	if ( !CL_Nuklear_RendererAllowed( renderers ) || !CL_Nuklear_CvarPresent( cvar ) ) {
		return;
	}

	/*
	 * Nuklear always draws a property's internal name. Use distinct
	 * whitespace-only names so the real label can live in the left column
	 * while each property keeps a stable, collision-free widget hash.
	 */
	if ( id < 1 ) {
		id = 1;
	}
	for ( i = 0; i < id && i < (int)sizeof( hiddenName ) - 1; i++ ) {
		hiddenName[i] = ' ';
	}
	hiddenName[i] = '\0';

	value = CL_Nuklear_LatchedInt( cvar );

	nk_layout_row_begin( &uiCtx, NK_DYNAMIC, CL_Nuklear_RowHeight(), 2 );
	nk_layout_row_push( &uiCtx, 0.45f );
	nk_label( &uiCtx, label, NK_TEXT_LEFT );
	nk_layout_row_push( &uiCtx, 0.55f );
	if ( nk_property_int( &uiCtx, hiddenName, minValue, &value, maxValue, 1, 1.0f ) ) {
		Cvar_SetValue( cvar, (float)value );
	}
	nk_layout_row_end( &uiCtx );
}

static void CL_Nuklear_VideoSlider( const char *cvar, const char *label,
	float minValue, float maxValue, float step, uiRendererMask_t renderers ) {
	char text[32];
	float value;
	int changed;

	if ( !CL_Nuklear_RendererAllowed( renderers ) || !CL_Nuklear_CvarPresent( cvar ) ) {
		return;
	}

	value = CL_Nuklear_LatchedFloat( cvar );

	nk_layout_row_begin( &uiCtx, NK_DYNAMIC, CL_Nuklear_RowHeight(), 3 );
	nk_layout_row_push( &uiCtx, 0.45f );
	nk_label( &uiCtx, label, NK_TEXT_LEFT );
	nk_layout_row_push( &uiCtx, 0.40f );
	changed = nk_slider_float( &uiCtx, minValue, &value, maxValue, step );
	nk_layout_row_push( &uiCtx, 0.15f );
	Com_sprintf( text, sizeof( text ), "%.2f", value );
	nk_label( &uiCtx, text, NK_TEXT_RIGHT );
	nk_layout_row_end( &uiCtx );

	if ( changed ) {
		Cvar_SetValue( cvar, value );
	}
}

static void CL_Nuklear_VideoIntSlider( const char *cvar, const char *label,
	int minValue, int maxValue, int step, uiRendererMask_t renderers ) {
	char text[32];
	int value;
	int changed;

	if ( !CL_Nuklear_RendererAllowed( renderers ) || !CL_Nuklear_CvarPresent( cvar ) ) {
		return;
	}

	value = CL_Nuklear_LatchedInt( cvar );

	nk_layout_row_begin( &uiCtx, NK_DYNAMIC, CL_Nuklear_RowHeight(), 3 );
	nk_layout_row_push( &uiCtx, 0.45f );
	nk_label( &uiCtx, label, NK_TEXT_LEFT );
	nk_layout_row_push( &uiCtx, 0.40f );
	changed = nk_slider_int( &uiCtx, minValue, &value, maxValue, step );
	nk_layout_row_push( &uiCtx, 0.15f );
	Com_sprintf( text, sizeof( text ), "%d", value );
	nk_label( &uiCtx, text, NK_TEXT_RIGHT );
	nk_layout_row_end( &uiCtx );

	if ( changed ) {
		Cvar_SetValue( cvar, (float)value );
	}
}

#define UI_VIDEO_MODE_MAX	64

static const char *uiWindowModeItems[UI_VIDEO_MODE_MAX];
static int uiWindowModeValues[UI_VIDEO_MODE_MAX];
static int uiWindowModeCount;
static const char *uiFullscreenModeItems[UI_VIDEO_MODE_MAX];
static const char *uiFullscreenModeValues[UI_VIDEO_MODE_MAX];
static char uiFullscreenModeValueText[UI_VIDEO_MODE_MAX][16];
static int uiFullscreenModeCount;
static qboolean uiVideoModesBuilt;

static void CL_Nuklear_EnsureVideoModes( void ) {
	int modeCount;
	int i;

	if ( uiVideoModesBuilt ) {
		return;
	}

	modeCount = CL_GetVideoModeCount();
	if ( modeCount > UI_VIDEO_MODE_MAX - 3 ) {
		modeCount = UI_VIDEO_MODE_MAX - 3;
	}

	uiWindowModeItems[0] = "Desktop resolution";
	uiWindowModeValues[0] = -2;
	uiWindowModeItems[1] = "Custom resolution";
	uiWindowModeValues[1] = -1;

	uiFullscreenModeItems[0] = "Use window resolution";
	uiFullscreenModeValues[0] = "";
	uiFullscreenModeItems[1] = "Desktop resolution";
	uiFullscreenModeValues[1] = "-2";
	uiFullscreenModeItems[2] = "Custom resolution";
	uiFullscreenModeValues[2] = "-1";

	for ( i = 0; i < modeCount; i++ ) {
		const char *description = CL_GetVideoModeDescription( i );

		if ( !description ) {
			break;
		}

		uiWindowModeItems[2 + i] = description;
		uiWindowModeValues[2 + i] = i;
		uiFullscreenModeItems[3 + i] = description;
		Com_sprintf( uiFullscreenModeValueText[3 + i],
			sizeof( uiFullscreenModeValueText[3 + i] ), "%d", i );
		uiFullscreenModeValues[3 + i] = uiFullscreenModeValueText[3 + i];
	}

	uiWindowModeCount = 2 + i;
	uiFullscreenModeCount = 3 + i;
	uiVideoModesBuilt = qtrue;
}

static qboolean CL_Nuklear_CustomResolutionSelected( void ) {
	const char *fullscreenMode = Cvar_LatchedVariableString( "r_modeFullscreen" );

	if ( CL_Nuklear_LatchedInt( "r_mode" ) == -1 ) {
		return qtrue;
	}

	return ( fullscreenMode && *fullscreenMode && atoi( fullscreenMode ) == -1 ) ? qtrue : qfalse;
}

static void CL_Nuklear_SettingsControlOptions( void ) {
	CL_Nuklear_SettingsHeader( "Control Options",
		"Stub values for now; these rows will be wired to client cvars next phase." );

	CL_Nuklear_StatsRow( "Mouse sensitivity", "5.00" );
	CL_Nuklear_StatsRow( "Smooth mouse", "Off" );
	CL_Nuklear_StatsRow( "Invert mouse", "Off" );
	CL_Nuklear_StatsRow( "Always run", "On" );
	CL_Nuklear_StatsRow( "Toggle crouch", "Off" );
	CL_Nuklear_StatsRow( "Mouse acceleration", "Off" );
}

static void CL_Nuklear_SettingsVideo( void ) {
	static const char *rendererItems[] = { "OpenGL", "Vulkan" };
	static const char *rendererValues[] = { "opengl", "vulkan" };
	static const char *textureDetailItems[] = {
		"High", "Medium", "Low", "Very low", "Minimal"
	};
	static const int textureDetailValues[] = { 0, 1, 2, 3, 4 };
	static const char *filterItems[] = {
		"Nearest", "Bilinear", "Nearest mipmap", "Bilinear mipmap",
		"Trilinear (nearest mip)", "Trilinear"
	};
	static const char *filterValues[] = {
		"GL_NEAREST", "GL_LINEAR", "GL_NEAREST_MIPMAP_NEAREST",
		"GL_LINEAR_MIPMAP_NEAREST", "GL_NEAREST_MIPMAP_LINEAR",
		"GL_LINEAR_MIPMAP_LINEAR"
	};
	static const char *aaItems[] = { "Off", "2x", "4x", "6x", "8x", "16x" };
	static const int aaValues[] = { 0, 2, 4, 6, 8, 16 };
	static const char *anisoItems[] = { "1x", "2x", "4x", "8x", "16x" };
	static const int anisoValues[] = { 1, 2, 4, 8, 16 };
	static const char *dynamicLightItems[] = {
		"Off", "Legacy (single pass)", "Legacy (multi pass)"
	};
	static const int dynamicLightValues[] = { 0, 1, 2 };
	static const char *dlightModeItems[] = {
		"VET fake (fastest)", "Per-pixel (world)", "Per-pixel (all models)"
	};
	static const int dlightModeValues[] = { 0, 1, 2 };
	static const char *shadowItems[] = {
		"Off", "Blob", "Stencil", "Projection", "Projection (all models)"
	};
	static const int shadowValues[] = { 0, 1, 2, 3, 4 };
	static const char *renderScaleItems[] = {
		"Off", "Nearest, stretch", "Nearest, keep aspect",
		"Linear, stretch", "Linear, keep aspect"
	};
	static const int renderScaleValues[] = { 0, 1, 2, 3, 4 };
	static const char *colorBitsItems[] = {
		"Auto (desktop)", "16-bit", "24-bit", "32-bit"
	};
	static const int colorBitsValues[] = { 0, 16, 24, 32 };
	static const char *depthBitsItems[] = {
		"Auto (best available)", "16-bit", "24-bit", "32-bit"
	};
	static const int depthBitsValues[] = { 0, 16, 24, 32 };
	static const char *stencilBitsItems[] = {
		"None", "4-bit", "8-bit (recommended)"
	};
	static const int stencilBitsValues[] = { 0, 4, 8 };
	static const char *presentBitsItems[] = { "16-bit", "24-bit", "30-bit" };
	static const int presentBitsValues[] = { 16, 24, 30 };

	CL_Nuklear_EnsureVideoModes();

	CL_Nuklear_SettingsHeader( "Video Options",
		"Display changes require a video restart. Color and effect options apply immediately unless noted." );

	CL_Nuklear_StatsRow( "Current resolution", "%d x %d",
		cls.glconfig.vidWidth, cls.glconfig.vidHeight );
	CL_Nuklear_StatsRow( "Current renderer", "%s",
		( CL_Nuklear_ActiveRendererMask() == UI_RENDERER_VULKAN ) ? "Vulkan" : "OpenGL" );

	nk_layout_row_dynamic( &uiCtx, CL_Nuklear_RowHeight() * 1.3f, 1 );
	if ( nk_button_label( &uiCtx, "Apply & restart video" ) ) {
		Cbuf_ExecuteText( EXEC_APPEND, "vid_restart\n" );
	}

	if ( CL_Nuklear_SettingsSection( "Display", &uiVideoSectionOpen[UI_VIDEO_SEC_DISPLAY],
		"Window, resolution, refresh rate, V-Sync and renderer changes require a video restart." ) ) {
		if ( CL_Nuklear_CvarPresent( "cl_renderer" ) ) {
			CL_Nuklear_VideoComboString( "cl_renderer", "Renderer",
				rendererItems, rendererValues, 2, UI_RENDERER_ALL );

			if ( !Q_stricmp( Cvar_LatchedVariableString( "cl_renderer" ), "vulkan" ) ) {
				nk_layout_row_dynamic( &uiCtx, CL_Nuklear_RowHeight() * 1.1f, 1 );
				nk_label_colored_wrap( &uiCtx,
					"Vulkan is work in progress; the Nuklear UI may be unavailable after restart.",
					nk_rgb( 255, 190, 90 ) );
			}
		}
		{
			static const char *windowModeItems[] = {
				"Windowed", "Fullscreen", "Fullscreen borderless"
			};
			int fullscreen = CL_Nuklear_LatchedInt( "r_fullscreen" );
			int noborder = CL_Nuklear_LatchedInt( "r_noborder" );
			int selected = fullscreen ? 1 : ( noborder ? 2 : 0 );
			int newSelected;

			nk_layout_row_begin( &uiCtx, NK_DYNAMIC, CL_Nuklear_RowHeight(), 2 );
			nk_layout_row_push( &uiCtx, 0.45f );
			nk_label( &uiCtx, "Window mode", NK_TEXT_LEFT );
			nk_layout_row_push( &uiCtx, 0.55f );
			newSelected = nk_combo( &uiCtx, windowModeItems, 3, selected,
				(int)CL_Nuklear_RowHeight(),
				nk_vec2( 320.0f * CL_Nuklear_Scale(), 160.0f * CL_Nuklear_Scale() ) );
			nk_layout_row_end( &uiCtx );

			if ( newSelected != selected ) {
				switch ( newSelected ) {
				case 0:
					Cvar_SetValue( "r_fullscreen", 0 );
					Cvar_SetValue( "r_noborder", 0 );
					break;
				case 1:
					Cvar_SetValue( "r_fullscreen", 1 );
					Cvar_SetValue( "r_noborder", 0 );
					break;
				case 2:
					Cvar_SetValue( "r_fullscreen", 0 );
					Cvar_SetValue( "r_noborder", 1 );
					break;
				default:
					break;
				}
			}
		}

		nk_layout_row_dynamic( &uiCtx, CL_Nuklear_RowHeight() * 1.1f, 1 );
		nk_label_colored_wrap( &uiCtx,
			"Borderless uses the Display resolution; pick Desktop to cover the screen.",
			nk_rgb( 155, 160, 170 ) );

		CL_Nuklear_VideoComboInt( "r_mode", "Display resolution",
			uiWindowModeItems, uiWindowModeValues, uiWindowModeCount, UI_RENDERER_ALL );
		CL_Nuklear_VideoComboString( "r_modeFullscreen", "Fullscreen resolution",
			uiFullscreenModeItems, uiFullscreenModeValues, uiFullscreenModeCount, UI_RENDERER_ALL );

		nk_layout_row_dynamic( &uiCtx, CL_Nuklear_RowHeight() * 1.1f, 1 );
		nk_label_colored_wrap( &uiCtx,
			"Fullscreen uses its own resolution unless it is set to Use window resolution.",
			nk_rgb( 155, 160, 170 ) );

		if ( CL_Nuklear_CustomResolutionSelected() ) {
			CL_Nuklear_VideoPropertyInt( "r_customWidth", "Custom width", 4, 8192, UI_RENDERER_ALL, 1 );
			CL_Nuklear_VideoPropertyInt( "r_customHeight", "Custom height", 4, 8192, UI_RENDERER_ALL, 2 );
			CL_Nuklear_VideoSlider( "r_customAspect", "Custom aspect", 0.5f, 2.0f, 0.01f, UI_RENDERER_ALL );
		}

		CL_Nuklear_VideoPropertyInt( "r_displayRefresh", "Refresh rate (fullscreen; 0 = auto)", 0, 1000, UI_RENDERER_ALL, 3 );
		CL_Nuklear_VideoCheckbox( "r_swapInterval", "V-Sync", UI_RENDERER_ALL );
	}

	if ( CL_Nuklear_SettingsSection( "Image Quality", &uiVideoSectionOpen[UI_VIDEO_SEC_QUALITY],
		"Most changes here require a restart. Texture filtering is immediate; MSAA restarts in Vulkan." ) ) {
		CL_Nuklear_VideoCheckbox( "r_fbo", "Framebuffer objects (recommended; restart)",
			UI_RENDERER_OPENGL );
		CL_Nuklear_VideoComboInt( "r_picmip", "Texture detail",
			textureDetailItems, textureDetailValues, 5, UI_RENDERER_ALL );
		CL_Nuklear_VideoCheckbox( "r_ext_compressed_textures",
			"Compressed textures (OpenGL; restart)", UI_RENDERER_OPENGL );
		CL_Nuklear_VideoCheckbox( "r_detailtextures", "Detail textures (restart)", UI_RENDERER_ALL );
		CL_Nuklear_VideoComboString( "r_textureMode", "Texture filtering",
			filterItems, filterValues, 6, UI_RENDERER_ALL );
		CL_Nuklear_VideoCheckbox( "r_ext_texture_filter_anisotropic",
			"Anisotropic filtering (restart)", UI_RENDERER_ALL );
		if ( CL_Nuklear_LatchedInt( "r_ext_texture_filter_anisotropic" ) ) {
			CL_Nuklear_VideoComboInt( "r_ext_max_anisotropy", "Anisotropy level",
				anisoItems, anisoValues, 5, UI_RENDERER_ALL );
		}
		CL_Nuklear_VideoComboInt( "r_ext_multisample", "Anti-aliasing (MSAA; restart in Vulkan)",
			aaItems, aaValues, 6, UI_RENDERER_ALL );
		CL_Nuklear_VideoCheckbox( "r_ext_supersample", "Supersampling (restart)", UI_RENDERER_ALL );
	}

	if ( CL_Nuklear_SettingsSection( "Performance", &uiVideoSectionOpen[UI_VIDEO_SEC_PERFORMANCE],
		"Geometry caching and internal render resolution. Render scaling requires FBO and a restart." ) ) {
		CL_Nuklear_VideoCheckbox( "r_vbo", "Vertex buffer objects (restart)",
			UI_RENDERER_ALL );
		CL_Nuklear_VideoComboInt( "r_renderScale", "Render scale",
			renderScaleItems, renderScaleValues, 5, UI_RENDERER_ALL );
		if ( CL_Nuklear_LatchedInt( "r_renderScale" ) > 0 ) {
			CL_Nuklear_VideoPropertyInt( "r_renderWidth", "Render width", 96, 8192, UI_RENDERER_ALL, 4 );
			CL_Nuklear_VideoPropertyInt( "r_renderHeight", "Render height", 72, 8192, UI_RENDERER_ALL, 5 );
		}
	}

	if ( CL_Nuklear_SettingsSection( "Color & Effects", &uiVideoSectionOpen[UI_VIDEO_SEC_EFFECTS],
		"Applied immediately unless noted. Bloom applies immediately in OpenGL but requires a restart in Vulkan." ) ) {
		CL_Nuklear_VideoSlider( "r_gamma", "Gamma", 0.5f, 3.0f, 0.05f, UI_RENDERER_ALL );
		CL_Nuklear_VideoCheckbox( "r_greyscale", "Greyscale (requires FBO)", UI_RENDERER_ALL );
		CL_Nuklear_VideoComboInt( "r_dynamiclight", "Dynamic lighting",
			dynamicLightItems, dynamicLightValues, 3, UI_RENDERER_ALL );
		CL_Nuklear_VideoComboInt( "r_dlightMode", "Dynamic light quality",
			dlightModeItems, dlightModeValues, 3, UI_RENDERER_ALL );
		CL_Nuklear_VideoComboInt( "cg_shadows", "Shadows",
			shadowItems, shadowValues, 5, UI_RENDERER_ALL );
		CL_Nuklear_VideoCheckbox( "r_fastsky", "Fast sky", UI_RENDERER_ALL );
		CL_Nuklear_VideoCheckbox( "r_flares", "Light flares (restart)", UI_RENDERER_ALL );
		CL_Nuklear_VideoCheckbox( "r_bloom", "Bloom (requires FBO; restart in Vulkan)", UI_RENDERER_ALL );
		CL_Nuklear_VideoCheckbox( "r_hdr", "HDR framebuffer (OpenGL)", UI_RENDERER_OPENGL );
	}

	if ( CL_Nuklear_SettingsSection( "Advanced", &uiVideoSectionOpen[UI_VIDEO_SEC_ADVANCED],
		"Buffer/presentation formats require a restart. Auto is recommended unless troubleshooting." ) ) {
		CL_Nuklear_VideoComboInt( "r_colorbits", "Color buffer",
			colorBitsItems, colorBitsValues, 4, UI_RENDERER_OPENGL );
		CL_Nuklear_VideoComboInt( "r_depthbits", "Depth buffer",
			depthBitsItems, depthBitsValues, 4, UI_RENDERER_OPENGL );
		CL_Nuklear_VideoComboInt( "r_stencilbits", "Stencil buffer",
			stencilBitsItems, stencilBitsValues, 3, UI_RENDERER_OPENGL );
		CL_Nuklear_VideoCheckbox( "r_ext_alpha_to_coverage",
			"Alpha-to-coverage (Vulkan; restart)", UI_RENDERER_VULKAN );
		CL_Nuklear_VideoCheckbox( "r_dither", "Dithering (Vulkan)", UI_RENDERER_VULKAN );
		CL_Nuklear_VideoComboInt( "r_presentBits", "Present color bits (Vulkan; restart)",
			presentBitsItems, presentBitsValues, 3, UI_RENDERER_VULKAN );
	}

	if ( CL_Nuklear_SettingsSection( "Capture", &uiVideoSectionOpen[UI_VIDEO_SEC_CAPTURE],
		"Quality used for AVI video capture and JPEG screenshots." ) ) {
		CL_Nuklear_VideoIntSlider( "r_aviMotionJpegQuality", "AVI JPEG quality", 0, 100, 1, UI_RENDERER_ALL );
		CL_Nuklear_VideoIntSlider( "r_screenshotJpegQuality", "Screenshot JPEG quality", 0, 100, 1, UI_RENDERER_ALL );
	}

	nk_layout_row_dynamic( &uiCtx, CL_Nuklear_RowHeight() * 1.3f, 1 );
	if ( nk_button_label( &uiCtx, "Apply & restart video" ) ) {
		Cbuf_ExecuteText( EXEC_APPEND, "vid_restart\n" );
	}
}

static void CL_Nuklear_SettingsAudio( void ) {
	CL_Nuklear_SettingsHeader( "Audio Options",
		"Read-only snapshot for now; volume sliders and restart controls come next phase." );

	CL_Nuklear_StatsRow( "Master volume", "%s",
		CL_Nuklear_CvarString( "s_volume", "n/a" ) );
	CL_Nuklear_StatsRow( "Music volume", "%s",
		CL_Nuklear_CvarString( "s_musicvolume", "n/a" ) );
	CL_Nuklear_StatsRow( "Announcer", "On (stub)" );
	CL_Nuklear_StatsRow( "Sound quality", "High (stub)" );
}

static void CL_Nuklear_SettingsGame( void ) {
	CL_Nuklear_SettingsHeader( "Game Options",
		"Game-specific options vary by mod. This page is a layout stub for now." );

	CL_Nuklear_StatsRow( "Crosshair", "%s",
		CL_Nuklear_CvarString( "cg_drawCrosshair", "n/a" ) );
	CL_Nuklear_StatsRow( "Field of view", "%s",
		CL_Nuklear_CvarString( "cg_fov", "n/a" ) );
	CL_Nuklear_StatsRow( "Show FPS", "%s",
		CL_Nuklear_CvarString( "cg_drawFPS", "n/a" ) );
	CL_Nuklear_StatsRow( "Auto reload", "On (stub)" );
}

static void CL_Nuklear_SettingsOther( void ) {
	static const char *const scaleItems[] = {
		"Auto", "75%", "100%", "125%", "150%", "200%"
	};
	static const float scaleValues[] = {
		0.0f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f
	};
	float scale = CL_Nuklear_Scale();
	float rowHeight = CL_Nuklear_RowHeight();
	int selected = 0;
	int newSelected;
	int i;
	float bestDiff = 999.0f;
	nk_bool showStats;

	CL_Nuklear_SettingsHeader( "Nuklear UI",
		"These settings rebuild the overlay immediately. Window positions reset when the scale changes." );

	for ( i = 0; i < 6; i++ ) {
		float diff = fabsf( ( ui_nuklear_scale ? ui_nuklear_scale->value : 0.0f ) - scaleValues[i] );
		if ( diff < bestDiff ) {
			bestDiff = diff;
			selected = i;
		}
	}

	nk_layout_row_dynamic( &uiCtx, rowHeight, 2 );
	nk_label( &uiCtx, "UI scale", NK_TEXT_LEFT );
	newSelected = nk_combo( &uiCtx, scaleItems, 6, selected,
		(int)rowHeight, nk_vec2( 220.0f * scale, 220.0f * scale ) );

	if ( newSelected != selected ) {
		Cvar_SetValue( "ui_nuklear_scale", scaleValues[newSelected] );
		uiRebuildRequested = qtrue;
	}

	showStats = ( ui_nuklear_stats && ui_nuklear_stats->integer ) ? nk_true : nk_false;
	nk_layout_row_dynamic( &uiCtx, rowHeight, 1 );
	if ( CL_Nuklear_ToggleCheckbox( "Show render stats window", &showStats ) ) {
		Cvar_SetValue( "ui_nuklear_stats", showStats ? 1 : 0 );
	}

	nk_layout_row_dynamic( &uiCtx, rowHeight * 1.3f, 2 );
	if ( nk_button_label( &uiCtx, "Reset window layout" ) ) {
		uiRebuildRequested = qtrue;
	}
	if ( nk_button_label( &uiCtx, "Close overlay" ) ) {
		Cvar_SetValue( "ui_nuklear", 0 );
	}

	nk_layout_row_dynamic( &uiCtx, rowHeight * 1.2f, 1 );
	nk_label_colored_wrap( &uiCtx, "Cursor: built-in Nuklear cursor set, scaled with the UI.",
		nk_rgb( 175, 175, 175 ) );
}

static void CL_Nuklear_SettingsPageContent( void ) {
	switch ( uiSettingsTab ) {
	case UI_SETTINGS_TAB_CONTROLS:
		CL_Nuklear_SettingsControls();
		break;
	case UI_SETTINGS_TAB_CONTROL_OPTIONS:
		CL_Nuklear_SettingsControlOptions();
		break;
	case UI_SETTINGS_TAB_VIDEO:
		CL_Nuklear_SettingsVideo();
		break;
	case UI_SETTINGS_TAB_AUDIO:
		CL_Nuklear_SettingsAudio();
		break;
	case UI_SETTINGS_TAB_GAME:
		CL_Nuklear_SettingsGame();
		break;
	case UI_SETTINGS_TAB_OTHER:
		CL_Nuklear_SettingsOther();
		break;
	default:
		break;
	}
}

static void CL_Nuklear_SettingsWindow( void ) {
	float scale = CL_Nuklear_Scale();
	float rowHeight = CL_Nuklear_RowHeight();
	float width = 900.0f * scale;
	float height = 600.0f * scale;
	float margin = 20.0f * scale;
	struct nk_rect bounds;
	nk_flags flags = NK_WINDOW_BORDER | NK_WINDOW_MOVABLE | NK_WINDOW_SCALABLE |
		NK_WINDOW_TITLE | NK_WINDOW_CLOSABLE | NK_WINDOW_MINIMIZABLE | NK_WINDOW_NO_SCROLLBAR;
	int i;

	if ( width > cls.glconfig.vidWidth - margin * 2.0f ) {
		width = cls.glconfig.vidWidth - margin * 2.0f;
	}
	if ( height > cls.glconfig.vidHeight - margin * 2.0f ) {
		height = cls.glconfig.vidHeight - margin * 2.0f;
	}

	if ( width < 320.0f * scale ) {
		width = 320.0f * scale;
	}
	if ( height < 240.0f * scale ) {
		height = 240.0f * scale;
	}

	bounds = nk_rect( ( cls.glconfig.vidWidth - width ) * 0.5f,
		( cls.glconfig.vidHeight - height ) * 0.5f, width, height );

	if ( nk_begin( &uiCtx, "ETe Settings", bounds, flags ) ) {
		uiSettingsBounds = nk_window_get_bounds( &uiCtx );

		nk_layout_row_dynamic( &uiCtx, rowHeight * 1.35f, UI_SETTINGS_TAB_COUNT );

		for ( i = 0; i < UI_SETTINGS_TAB_COUNT; i++ ) {
			nk_bool selected = ( uiSettingsTab == i ) ? nk_true : nk_false;
			if ( nk_selectable_label( &uiCtx, uiSettingsTabNames[i], NK_TEXT_CENTERED, &selected ) ) {
				if ( uiSettingsTab != i ) {
					uiSettingsTab = i;
					CL_Nuklear_CloseBindPopup();
				}
			}
		}

		{
			static int lastTab = -1;

			if ( uiSettingsTab != lastTab ) {
				nk_group_set_scroll( &uiCtx, "Settings page", 0, 0 );
				lastTab = uiSettingsTab;
			}
		}

		if ( uiSettingsTab == UI_SETTINGS_TAB_CONTROLS ) {
			CL_Nuklear_SettingsControls();
		} else {
			struct nk_vec2 contentSize = nk_window_get_content_region_size( &uiCtx );
			float pageHeight = contentSize.y -
				( rowHeight * 1.35f + uiCtx.style.window.spacing.y * 2.0f );

			if ( pageHeight < 120.0f * scale ) {
				pageHeight = 120.0f * scale;
			}

			nk_layout_row_dynamic( &uiCtx, pageHeight, 1 );
			if ( nk_group_begin( &uiCtx, "Settings page", 0 ) ) {
				CL_Nuklear_SettingsPageContent();
				nk_group_end( &uiCtx );
			}
		}
	}

	/*
	 * Nuklear marks all parent panels read-only while a tooltip popup is open,
	 * which also suppresses the window scaler. Tooltips are non-blocking, so
	 * restore the settings window's root panel for this frame.
	 */
	if ( uiTooltipShown ) {
		struct nk_panel *panel = nk_window_get_panel( &uiCtx );

		while ( panel ) {
			panel->flags &= ~(nk_flags)NK_WINDOW_ROM;
			panel = panel->parent;
		}
		if ( uiCtx.current ) {
			uiCtx.current->flags &= ~(nk_flags)NK_WINDOW_ROM;
		}

		/*
		 * The tooltip popup can leave the window buffer clipped to the
		 * control-list group. Redraw the resize corner unclipped so it does
		 * not vanish while a tooltip is visible.
		 */
		panel = nk_window_get_panel( &uiCtx );
		if ( panel && uiCtx.current ) {
			struct nk_rect scaler;
			struct nk_rect noClip = nk_rect( -8192.0f, -8192.0f, 16384.0f, 16384.0f );
			float scrollbarWidth = uiCtx.style.window.scrollbar_size.x;
			float scrollbarHeight = uiCtx.style.window.scrollbar_size.y;

			scaler.w = scrollbarWidth;
			scaler.h = scrollbarHeight;
			scaler.y = panel->bounds.y + panel->bounds.h;
			scaler.x = panel->bounds.x + panel->bounds.w +
				uiCtx.style.window.padding.x - scrollbarWidth;

			nk_push_scissor( &uiCtx.current->buffer, noClip );
			nk_fill_triangle( &uiCtx.current->buffer,
				scaler.x + scaler.w, scaler.y,
				scaler.x + scaler.w, scaler.y + scaler.h,
				scaler.x, scaler.y + scaler.h,
				nk_rgb( 170, 200, 235 ) );
			nk_push_scissor( &uiCtx.current->buffer, panel->clip );
		}

		uiTooltipShown = qfalse;
	}

	nk_end( &uiCtx );

	if ( nk_window_is_hidden( &uiCtx, "ETe Settings" ) ) {
		Cvar_SetValue( "ui_nuklear_settings", 0 );
		CL_Nuklear_CloseBindPopup();
	}
}

static void CL_Nuklear_FormatBytes( double bytes, char *buf, int bufSize ) {
	if ( bytes < 0.0 ) {
		bytes = 0.0;
	}

	if ( bytes >= 1024.0 * 1024.0 * 1024.0 ) {
		Com_sprintf( buf, bufSize, "%.2f GB", bytes / ( 1024.0 * 1024.0 * 1024.0 ) );
	} else if ( bytes >= 1024.0 * 1024.0 ) {
		Com_sprintf( buf, bufSize, "%.2f MB", bytes / ( 1024.0 * 1024.0 ) );
	} else if ( bytes >= 1024.0 ) {
		Com_sprintf( buf, bufSize, "%.1f KB", bytes / 1024.0 );
	} else {
		Com_sprintf( buf, bufSize, "%.0f B", bytes );
	}
}

static void CL_Nuklear_FormatETA( double seconds, char *buf, int bufSize ) {
	int total;

	if ( !( seconds >= 0.0 ) || seconds > 8640000.0 ) {
		Q_strncpyz( buf, "Unknown", bufSize );
		return;
	}

	total = (int)seconds;
	if ( (double)total < seconds ) {
		total++;
	}

	if ( total < 60 ) {
		Com_sprintf( buf, bufSize, "%ds", total );
	} else if ( total < 3600 ) {
		Com_sprintf( buf, bufSize, "%dm %02ds", total / 60, total % 60 );
	} else if ( total < 86400 ) {
		Com_sprintf( buf, bufSize, "%dh %02dm", total / 3600, ( total % 3600 ) / 60 );
	} else {
		Com_sprintf( buf, bufSize, "%dd %02dh", total / 86400, ( total % 86400 ) / 3600 );
	}
}

static void CL_Nuklear_DrawDownloadDim( void ) {
	float dim[4] = { 0.0f, 0.0f, 0.0f, clc.downloadWaitingOnUser ? 0.50f : 0.30f };

	if ( !cls.whiteShader ) {
		return;
	}

	re.SetColor( dim );
	re.DrawStretchPic( 0.0f, 0.0f, (float)cls.glconfig.vidWidth, (float)cls.glconfig.vidHeight,
		0.0f, 0.0f, 1.0f, 1.0f, cls.whiteShader );
	re.SetColor( NULL );
}

static void CL_Nuklear_DownloadWindow( void ) {
	const char *name = CL_Nuklear_DownloadDisplayName();
	qboolean waiting = clc.downloadWaitingOnUser ? qtrue : qfalse;
	float scale = CL_Nuklear_Scale();
	float rowHeight = CL_Nuklear_RowHeight();
	float margin = 20.0f * scale;
	float width = 480.0f * scale;
	float height = ( waiting ? 190.0f : 285.0f ) * scale;
	struct nk_rect bounds;
	nk_flags flags = NK_WINDOW_BORDER | NK_WINDOW_TITLE | NK_WINDOW_NO_SCROLLBAR;
	char nameText[MAX_OSPATH + 1];

	int rawCount;
	int displaySize;
	int displayCount;
	qboolean sizeKnown;
	float fraction;
	float percent;
	nk_size barCur;
	nk_size barMax;
	int sampleNow;
	char countText[64];
	char sizeText[64];
	char bytesText[192];
	char rateValue[64];
	char speedText[80];
	char etaText[64];
	char percentText[64];

	if ( width > cls.glconfig.vidWidth - margin * 2.0f ) {
		width = cls.glconfig.vidWidth - margin * 2.0f;
	}
	if ( height > cls.glconfig.vidHeight - margin * 2.0f ) {
		height = cls.glconfig.vidHeight - margin * 2.0f;
	}
	if ( width < 260.0f * scale ) {
		width = 260.0f * scale;
	}
	if ( height < 160.0f * scale ) {
		height = 160.0f * scale;
	}

	bounds = nk_rect( ( cls.glconfig.vidWidth - width ) * 0.5f,
		( cls.glconfig.vidHeight - height ) * 0.5f, width, height );

	Q_strncpyz( nameText, name, sizeof( nameText ) );

	if ( !nk_begin( &uiCtx, "File Download", bounds, flags ) ) {
		nk_end( &uiCtx );
		return;
	}

	if ( waiting ) {
		nk_layout_row_dynamic( &uiCtx, rowHeight * 1.2f, 1 );
		nk_label_colored_wrap( &uiCtx, "The server requests a file download:",
			nk_rgb( 175, 175, 175 ) );

		nk_layout_row_dynamic( &uiCtx, rowHeight * 1.7f, 1 );
		nk_label_colored_wrap( &uiCtx, nameText, nk_rgb( 240, 245, 250 ) );

		nk_layout_row_dynamic( &uiCtx, rowHeight * 1.5f, 3 );
		if ( nk_button_label( &uiCtx, "Download" ) ) {
			CL_Nuklear_QueueDownloadAction( UI_DL_ACTION_CONFIRM );
		}
		if ( nk_button_label( &uiCtx, "Skip" ) ) {
			CL_Nuklear_QueueDownloadAction( UI_DL_ACTION_SKIP );
		}
		if ( nk_button_label( &uiCtx, "Abort" ) ) {
			CL_Nuklear_QueueDownloadAction( UI_DL_ACTION_ABORT );
		}

		nk_layout_row_dynamic( &uiCtx, rowHeight, 1 );
		nk_label_colored( &uiCtx, "Enter: Download    Esc: Abort",
			NK_TEXT_CENTERED, nk_rgb( 150, 158, 170 ) );
	} else {
		rawCount = clc.downloadCount;
		if ( rawCount < 0 ) {
			rawCount = 0;
		}
		displaySize = clc.downloadSize;
		if ( displaySize < 0 ) {
			displaySize = 0;
		}
		sizeKnown = ( displaySize > 0 ) ? qtrue : qfalse;
		displayCount = rawCount;
		if ( sizeKnown && displayCount > displaySize ) {
			displayCount = displaySize;
		}
		fraction = sizeKnown ? ( (float)displayCount / (float)displaySize ) : 0.0f;
		if ( fraction < 0.0f ) {
			fraction = 0.0f;
		} else if ( fraction > 1.0f ) {
			fraction = 1.0f;
		}
		percent = fraction * 100.0f;

		sampleNow = cls.realtime;
		if ( clc.downloadTime <= 0 || clc.downloadTime != uiDlSampleStart ||
			rawCount < uiDlSampleCount || sampleNow < uiDlSampleTime ) {
			uiDlSampleStart = ( clc.downloadTime > 0 ) ? clc.downloadTime : sampleNow;
			uiDlSampleTime = uiDlSampleStart;
			uiDlSampleCount = rawCount;
			uiDlRate = 0.0f;
			uiDlHaveRate = qfalse;
		}

		if ( sampleNow - uiDlSampleTime >= 500 ) {
			int sampleDelta = sampleNow - uiDlSampleTime;
			int countDelta = rawCount - uiDlSampleCount;

			if ( sampleDelta > 0 ) {
				float currentRate = ( countDelta > 0 ) ?
					( (float)countDelta * 1000.0f / (float)sampleDelta ) : 0.0f;

				if ( uiDlHaveRate ) {
					uiDlRate = ( uiDlRate + currentRate ) * 0.5f;
				} else {
					uiDlRate = currentRate;
					uiDlHaveRate = qtrue;
				}
			}

			uiDlSampleTime = sampleNow;
			uiDlSampleCount = rawCount;
		}

		CL_Nuklear_FormatBytes( (double)rawCount, countText, sizeof( countText ) );
		if ( sizeKnown ) {
			CL_Nuklear_FormatBytes( (double)displaySize, sizeText, sizeof( sizeText ) );
			Com_sprintf( bytesText, sizeof( bytesText ), "%s / %s", countText, sizeText );
			Com_sprintf( percentText, sizeof( percentText ), "%.1f%%", percent );
		} else {
			Q_strncpyz( bytesText, countText, sizeof( bytesText ) );
			Q_strncpyz( percentText, "Size unknown", sizeof( percentText ) );
		}

		if ( uiDlHaveRate ) {
			CL_Nuklear_FormatBytes( (double)uiDlRate, rateValue, sizeof( rateValue ) );
			Com_sprintf( speedText, sizeof( speedText ), "%s/s", rateValue );

			if ( sizeKnown && rawCount >= displaySize ) {
				Q_strncpyz( etaText, "0s", sizeof( etaText ) );
			} else if ( sizeKnown && uiDlRate > 0.0f ) {
				CL_Nuklear_FormatETA( (double)( displaySize - rawCount ) / (double)uiDlRate,
					etaText, sizeof( etaText ) );
			} else {
				Q_strncpyz( etaText, "Unknown", sizeof( etaText ) );
			}
		} else {
			Q_strncpyz( speedText, "Estimating...", sizeof( speedText ) );
			Q_strncpyz( etaText, "Estimating...", sizeof( etaText ) );
		}

		nk_layout_row_dynamic( &uiCtx, rowHeight * 1.7f, 1 );
		nk_label_colored_wrap( &uiCtx, nameText, nk_rgb( 240, 245, 250 ) );

		nk_layout_row_dynamic( &uiCtx, rowHeight, 2 );
		nk_label( &uiCtx, "Progress", NK_TEXT_LEFT );
		nk_label_colored( &uiCtx, percentText, NK_TEXT_RIGHT, nk_rgb( 190, 215, 240 ) );

		barCur = 0;
		barMax = 1;
		if ( sizeKnown ) {
			barCur = (nk_size)displayCount;
			barMax = (nk_size)displaySize;
		}
		nk_layout_row_dynamic( &uiCtx, rowHeight * 1.15f, 1 );
		nk_progress( &uiCtx, &barCur, barMax, nk_false );

		nk_layout_row_dynamic( &uiCtx, rowHeight, 2 );
		nk_label( &uiCtx, "Downloaded", NK_TEXT_LEFT );
		nk_label( &uiCtx, bytesText, NK_TEXT_RIGHT );

		nk_layout_row_dynamic( &uiCtx, rowHeight, 2 );
		nk_label( &uiCtx, "Speed", NK_TEXT_LEFT );
		nk_label( &uiCtx, speedText, NK_TEXT_RIGHT );

		nk_layout_row_dynamic( &uiCtx, rowHeight, 2 );
		nk_label( &uiCtx, "Time left", NK_TEXT_LEFT );
		nk_label( &uiCtx, etaText, NK_TEXT_RIGHT );

		nk_layout_row_dynamic( &uiCtx, rowHeight * 1.4f, 1 );
		if ( nk_button_label( &uiCtx, "Abort" ) ) {
			CL_Nuklear_QueueDownloadAction( UI_DL_ACTION_ABORT );
		}

		nk_layout_row_dynamic( &uiCtx, rowHeight, 1 );
		nk_label_colored( &uiCtx, "Esc: Abort", NK_TEXT_CENTERED, nk_rgb( 150, 158, 170 ) );
	}

	nk_end( &uiCtx );
}

void CL_Nuklear_Draw( void ) {
	static int lastStatsTime;
	static int lastStatsFrame;
	static float statsFps;
	refRenderStats_t stats;
	nk_flags result;
	qboolean master;
	qboolean downloadActive;
	int now;

	if ( uiRebuildRequested ) {
		uiRebuildRequested = qfalse;
		CL_Nuklear_Shutdown();
		CL_Nuklear_Init();
	}

	CL_Nuklear_ApplyPendingBindHide();

	master = ( ui_nuklear && ui_nuklear->integer ) ? qtrue : qfalse;
	downloadActive = CL_Nuklear_DownloadUIActive();

	if ( !uiInitialized || ( !master && !downloadActive ) ) {
		uiWasActive = qfalse;
		uiKeyEventCount = 0;
		uiCharEventCount = 0;
		uiButtonEventCount = 0;
		uiWheel = 0.0f;
		CL_Nuklear_CloseBindPopup();
		return;
	}

	// With every window closed there is nothing to process; release input and
	// skip the whole Nuklear frame.
	if ( !CL_Nuklear_HasOpenWindows() ) {
		uiWasActive = qfalse;
		uiKeyEventCount = 0;
		uiCharEventCount = 0;
		uiButtonEventCount = 0;
		uiWheel = 0.0f;
		CL_Nuklear_CloseBindPopup();
		return;
	}

	if ( downloadActive ) {
		CL_Nuklear_CloseBindPopup();
	} else if ( !CL_Nuklear_SettingsEnabled() ) {
		CL_Nuklear_CloseBindPopup();
	}

	if ( !uiFontTexture || !uiWhiteTexture || !re.GetUIGeneration ||
		re.GetUIGeneration() != uiFontGeneration ) {
		if ( !CL_Nuklear_BakeFont() ) {
			uiDrawable = qfalse;
			return;
		}

		if ( !uiWhiteTexture && CL_Nuklear_EnsureWhiteTexture( uiFontGeneration ) ) {
			uiNull.texture = nk_handle_id( uiWhiteTexture );
			uiNull.uv = nk_vec2( 0.5f, 0.5f );
			uiConvert.tex_null = uiNull;
		}
	}

	uiDrawable = ( uiFontTexture && uiWhiteTexture ) ? qtrue : qfalse;
	if ( downloadActive && !uiDrawable ) {
		return;
	}

	if ( !uiWasActive ) {
		uiMouseX = cls.glconfig.vidWidth / 2;
		uiMouseY = cls.glconfig.vidHeight / 2;
		uiMouseMoved = qtrue;
		uiCtrlDown = qfalse;
		uiWasActive = qtrue;
	}

	CL_Nuklear_FeedInput();

	Com_Memset( &stats, 0, sizeof( stats ) );
	if ( re.GetRenderStats ) {
		re.GetRenderStats( &stats );
	}

	now = Sys_Milliseconds();
	if ( lastStatsTime == 0 ) {
		lastStatsTime = now;
		lastStatsFrame = stats.frameCount;
	} else if ( now - lastStatsTime >= 500 ) {
		statsFps = ( stats.frameCount - lastStatsFrame ) * 1000.0f /
			(float)( now - lastStatsTime );
		lastStatsTime = now;
		lastStatsFrame = stats.frameCount;
	}

	nk_set_display_size( &uiCtx, (float)cls.glconfig.vidWidth,
		(float)cls.glconfig.vidHeight );

	uiTooltipShown = qfalse;

	if ( downloadActive ) {
		nk_window_show( &uiCtx, "File Download", NK_SHOWN );
		CL_Nuklear_DownloadWindow();
	} else {
		if ( CL_Nuklear_StatsEnabled() ) {
			nk_window_show( &uiCtx, "Render Stats", NK_SHOWN );
			CL_Nuklear_StatsWindow( &stats, statsFps );
		}

		if ( CL_Nuklear_SettingsEnabled() ) {
			nk_window_show( &uiCtx, "ETe Settings", NK_SHOWN );
			CL_Nuklear_SettingsWindow();
		}

		if ( uiBindPopupAction >= 0 ) {
			CL_Nuklear_BindWindow( uiBindPopupAction );
		}
	}

	nk_buffer_clear( &uiCmds );
	nk_buffer_clear( &uiVerts );
	nk_buffer_clear( &uiIndices );

	result = nk_convert( &uiCtx, &uiCmds, &uiVerts, &uiIndices, &uiConvert );
	if ( result != NK_CONVERT_SUCCESS ) {
		nk_clear( &uiCtx );
		return;
	}

	uiDrawCommandCount = 0;

	{
		const struct nk_draw_command *drawCommand;
		int firstIndex = 0;

		nk_draw_foreach( drawCommand, &uiCtx, &uiCmds ) {
			refUiDrawCommand_t *out;

			if ( !drawCommand->elem_count ) {
				continue;
			}

			if ( uiDrawCommandCount >= UI_MAX_DRAW_COMMANDS ) {
				break;
			}

			out = &uiDrawCommands[uiDrawCommandCount++];
			out->firstIndex = firstIndex;
			out->numIndices = (int)drawCommand->elem_count;
			out->texture = (qhandle_t)drawCommand->texture.id;
			out->scissorX = (int)drawCommand->clip_rect.x;
			out->scissorY = (int)drawCommand->clip_rect.y;
			out->scissorWidth = (int)drawCommand->clip_rect.w;
			out->scissorHeight = (int)drawCommand->clip_rect.h;

			firstIndex += (int)drawCommand->elem_count;
		}
	}

	if ( uiDrawCommandCount > 0 && re.DrawUI ) {
		refUiDrawData_t data;

		if ( downloadActive ) {
			CL_Nuklear_DrawDownloadDim();
		}

		data.numVertices = (int)uiCtx.draw_list.vertex_count;
		data.numIndices = (int)uiCtx.draw_list.element_count;
		data.numCommands = uiDrawCommandCount;
		data.vertices = (const refUiVertex_t *)uiVerts.memory.ptr;
		data.indices = (const unsigned short *)uiIndices.memory.ptr;
		data.commands = uiDrawCommands;

		re.DrawUI( &data );
	}

	CL_Nuklear_ApplyPendingBindHide();
	nk_clear( &uiCtx );
}
