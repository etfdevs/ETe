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

UI textures are plain RGBA OpenGL textures owned by this file. They are not
registered in the world image hash, so replacing the font atlas/cursor (for
example after changing the UI scale) can delete the old textures immediately.

==============================================================================
*/

#define MAX_UI_TEXTURES 8

static GLuint s_uiTextures[MAX_UI_TEXTURES];
static int s_uiGeneration;

/*
==============
R_UI_Shutdown

Deletes all UI-owned textures. Called from RE_Shutdown() before the GL context
is destroyed, and from R_UI_Init() to discard any texture handles left over
from a previous renderer initialization.
==============
*/
void R_UI_Shutdown( void ) {
	int i;

	for ( i = 0; i < MAX_UI_TEXTURES; i++ ) {
		if ( s_uiTextures[i] ) {
			RE_DestroyUITexture( (qhandle_t)( i + 1 ) );
		}
	}
}

/*
==============
R_UI_Init

Called for every R_Init(). Deletes any textures that survived a map load and
bumps the generation so the client re-uploads the font atlas and cursor.
==============
*/
void R_UI_Init( void ) {
	R_UI_Shutdown();

	s_uiGeneration++;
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
	GLuint texnum;
	GLuint oldTexture;
	int oldTmu;
	int i;

	(void)name;

	if ( !tr.registered || !rgba || width <= 0 || height <= 0 ) {
		return 0;
	}

	for ( i = 0; i < MAX_UI_TEXTURES; i++ ) {
		if ( !s_uiTextures[i] ) {
			break;
		}
	}

	if ( i == MAX_UI_TEXTURES ) {
		ri.Printf( PRINT_WARNING, "RE_CreateUITexture: too many UI textures\n" );
		return 0;
	}

	oldTmu = glState.currenttmu;
	GL_SelectTexture( 0 );
	oldTexture = glState.currenttextures[0];

	qglGenTextures( 1, &texnum );
	qglBindTexture( GL_TEXTURE_2D, texnum );

	qglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	qglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	qglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, gl_clamp_mode );
	qglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, gl_clamp_mode );

	qglTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0,
		GL_RGBA, GL_UNSIGNED_BYTE, rgba );

	// Restore the binding without changing the cached texture.
	qglBindTexture( GL_TEXTURE_2D, oldTexture );
	if ( oldTmu != 0 ) {
		GL_SelectTexture( oldTmu );
	}

	s_uiTextures[i] = texnum;

	return (qhandle_t)( i + 1 );
}

/*
==============
RE_DestroyUITexture
==============
*/
void RE_DestroyUITexture( qhandle_t handle ) {
	GLuint texnum;

	if ( handle <= 0 || handle > MAX_UI_TEXTURES ) {
		return;
	}

	texnum = s_uiTextures[handle - 1];
	if ( !texnum ) {
		return;
	}

	if ( glState.currenttextures[0] == texnum ) {
		glState.currenttextures[0] = 0;
		GL_SelectTexture( 0 );
		qglBindTexture( GL_TEXTURE_2D, 0 );
	}

	qglDeleteTextures( 1, &texnum );
	s_uiTextures[handle - 1] = 0;
}

/*
==============
R_GetUITextureNum
==============
*/
GLuint R_GetUITextureNum( qhandle_t handle ) {
	if ( handle <= 0 || handle > MAX_UI_TEXTURES ) {
		return 0;
	}

	return s_uiTextures[handle - 1];
}

/*
==============
RE_GetUIGeneration
==============
*/
int RE_GetUIGeneration( void ) {
	return s_uiGeneration;
}
