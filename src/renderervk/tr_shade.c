/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/
// tr_shade.c

#include "tr_local.h"

/*

  THIS ENTIRE FILE IS BACK END

  This file deals with applying shaders to surface data in the tess struct.
*/


/*
==================
R_DrawElements
==================
*/
#ifndef USE_VULKAN
void R_DrawElements( int numIndexes, const glIndex_t *indexes ) {
	qglDrawElements( GL_TRIANGLES, numIndexes, GL_INDEX_TYPE, indexes );
}
#endif


/*
=============================================================

SURFACE SHADERS

=============================================================
*/

shaderCommands_t	tess;
#ifndef USE_VULKAN
static qboolean	setArraysOnce;
#endif

/*
=================
R_BindAnimatedImage
=================
*/
static void R_BindAnimatedImage( const textureBundle_t *bundle ) {
	int64_t index;
	double	v;

	if ( bundle->isVideoMap ) {
		ri.CIN_RunCinematic(bundle->videoMapHandle);
		ri.CIN_UploadCinematic(bundle->videoMapHandle);
		return;
	}

	if ( bundle->isScreenMap /*&& backEnd.viewParms.frameSceneNum == 1*/ ) {
		if ( !backEnd.screenMapDone )
			GL_Bind( tr.blackImage );
		else
			vk_update_descriptor( glState.currenttmu + VK_DESC_TEXTURE_BASE, vk.screenMap.color_descriptor );
		return;
	}

	if ( bundle->numImageAnimations <= 1 ) {
		GL_Bind( bundle->image[0] );
		return;
	}

	// it is necessary to do this messy calc to make sure animations line up
	// exactly with waveforms of the same frequency
	//v = tess.shaderTime * bundle->imageAnimationSpeed * FUNCTABLE_SIZE;
	//index = v;
	//index >>= FUNCTABLE_SIZE2;

	v = tess.shaderTime * bundle->imageAnimationSpeed; // fix for frameloss bug -EC-
	index = v;

	if ( index < 0 ) {
		index = 0;	// may happen with shader time offsets
	}
	index %= bundle->numImageAnimations;

	GL_Bind( bundle->image[ index ] );
}


/*
===============
R_ParseColorFloats

Parses up to maxComponents floating point color values.
Returns the number of components parsed, or -1 if the string is invalid.
===============
*/
static int R_ParseColorFloats( const char *s, vec4_t color, int maxComponents ) {
	int i;
	const char *token;

	for ( i = 0; i < maxComponents; i++ ) {
		token = COM_ParseExt( &s, qfalse );
		if ( !token[0] ) {
			break;
		}

		if ( !Q_isanumber( token ) ) {
			return -1;
		}

		color[i] = Q_atof( token );
	}

	// reject trailing junk
	token = COM_ParseExt( &s, qfalse );
	if ( token[0] ) {
		return -1;
	}

	return i;
}


/*
===============
R_ClampColor

Clamps color components to the valid 0..1 range.
===============
*/
static qboolean R_ClampColor( vec4_t color, int components ) {
	qboolean clamped = qfalse;
	int i;

	for ( i = 0; i < components; i++ ) {
		if ( color[i] < 0.0f ) {
			color[i] = 0.0f;
			clamped = qtrue;
		} else if ( color[i] > 1.0f ) {
			color[i] = 1.0f;
			clamped = qtrue;
		}
	}

	return clamped;
}


/*
===============
R_SetTrisColor

Caches the wireframe color used by r_showtris.
Accepts 0xRRGGBB[AA] or "r g b [a]" values in the 0..1 range.
===============
*/
void R_SetTrisColor( void ) {
	const char *s = r_trisColor->string;
	vec4_t color;
	int components;

	Vector4Set( color, 1.0f, 1.0f, 1.0f, 1.0f );

	if ( s[0] == '0' && ( s[1] == 'x' || s[1] == 'X' ) ) {
		const char *hex = s + 2;
		const size_t length = strlen( hex );

		if ( ( length == 6 || length == 8 ) && Q_IsHexColorString( hex ) &&
			( length == 6 || Q_HexColorStringHasAlpha( hex ) ) ) {
			color[0] = ( (float)( gethex( hex[0] ) * 16 + gethex( hex[1] ) ) ) / 255.0f;
			color[1] = ( (float)( gethex( hex[2] ) * 16 + gethex( hex[3] ) ) ) / 255.0f;
			color[2] = ( (float)( gethex( hex[4] ) * 16 + gethex( hex[5] ) ) ) / 255.0f;

			if ( length == 8 ) {
				color[3] = ( (float)( gethex( hex[6] ) * 16 + gethex( hex[7] ) ) ) / 255.0f;
			}
		} else {
			ri.Printf( PRINT_WARNING, "R_SetTrisColor: invalid value '%s' for r_trisColor, using white\n", s );
		}
	} else {
		components = R_ParseColorFloats( s, color, 4 );

		if ( components < 3 ) {
			ri.Printf( PRINT_WARNING, "R_SetTrisColor: invalid value '%s' for r_trisColor, using white\n", s );
			Vector4Set( color, 1.0f, 1.0f, 1.0f, 1.0f );
		} else {
			if ( components == 3 ) {
				color[3] = 1.0f;
			}

			if ( R_ClampColor( color, 4 ) ) {
				ri.Printf( PRINT_WARNING, "R_SetTrisColor: components for r_trisColor must be in the 0..1 range\n" );
			}

			if ( color[3] <= 0.0f ) {
				color[3] = 1.0f;
			}
		}
	}

	Vector4Copy( color, tr.trisColor );
}


/*
===============
R_SetClearColor

Caches the debug clear color used by r_clear.
Accepts 0 (disabled), 1 (magenta), 2 (black) or "r g b" values in the 0..1 range.
===============
*/
void R_SetClearColor( void ) {
	vec4_t color;
	int components;

	Vector4Set( color, 0.0f, 0.0f, 0.0f, 1.0f );
	components = R_ParseColorFloats( r_clear->string, color, 4 );

	if ( components == 1 ) {
		if ( color[0] == 0.0f ) {
			tr.clearDebugEnabled = qfalse;
			return;
		}
		if ( color[0] == 1.0f ) {
			Vector4Set( tr.clearColorDebug, 1.0f, 0.0f, 0.5f, 1.0f );
			tr.clearDebugEnabled = qtrue;
			return;
		}
		if ( color[0] == 2.0f ) {
			Vector4Set( tr.clearColorDebug, 0.0f, 0.0f, 0.0f, 1.0f );
			tr.clearDebugEnabled = qtrue;
			return;
		}
	} else if ( components == 3 ) {
		if ( R_ClampColor( color, 3 ) ) {
			ri.Printf( PRINT_WARNING, "R_SetClearColor: components for r_clear must be in the 0..1 range\n" );
		}

		color[3] = 1.0f;
		Vector4Copy( color, tr.clearColorDebug );
		tr.clearDebugEnabled = qtrue;
		return;
	}

	ri.Printf( PRINT_WARNING, "R_SetClearColor: invalid value '%s' for r_clear, screen clear disabled\n",
		r_clear->string );
	tr.clearDebugEnabled = qfalse;
}


/*
================
DrawTris

Draws triangle outlines for debugging
================
*/
static void DrawTris( const shaderCommands_t *input ) {
#ifdef USE_VULKAN
	uint32_t pipeline;
	cullType_t cull;
	qboolean mirror;
	qboolean alpha;
	int mode;
	Vk_Depth_Range depth_range;
	vec4_t color;

	if ( r_showtris->integer == 1 && ( backEnd.drawConsole || backEnd.projection2D ) )
		return;

	if ( tess.numIndexes == 0 )
		return;

	if ( r_fastsky->integer && input->shader->isSky )
		return;

#ifdef USE_PMLIGHT
	tess.dlightUpdateParams = qtrue;
#endif

	alpha = ( tr.trisColor[3] < 1.0f ) ? qtrue : qfalse;
	mode = r_trisMode->integer ? 1 : 0;
	cull = input->shader->cullType;
	mirror = ( backEnd.viewParms.portalView == PV_MIRROR ) ? qtrue : qfalse;
	depth_range = mode ? DEPTH_RANGE_ZERO : DEPTH_RANGE_NORMAL;

	pipeline = vk.tris_debug_pipelines[cull][mirror][mode][alpha];

#ifdef USE_VBO
	if ( tess.vboIndex ) {
		vec4_t iboColor, softColor;
		qboolean instanced = VBO_IsInstancedItem( tess.vboIndex );

		// green for IBO items
		Vector4Set( iboColor, 0.25f, 1.0f, 0.25f, alpha ? tr.trisColor[3] : 1.0f );
		// cyan for soft-index items
		Vector4Set( softColor, 0.25f, 1.0f, 0.55f, alpha ? tr.trisColor[3] : 1.0f );

		if ( instanced ) {
			pipeline = vk.tris_foliage_debug_pipelines[cull][mirror][mode][alpha];
		}
		vk_bind_pipeline( pipeline );
		vk_bind_geometry( TESS_XYZ );
		if ( !vk_prepare_geometry_draw( depth_range ) )
			return;

		if ( instanced ) {
			// instanced foliage uses the device-local static VBO indexes
			vk_update_debug_color( iboColor );
			VBO_RenderFoliageItems();
			return;
		}

		vk_update_debug_color( iboColor );
		VBO_RenderIBOItems();

		vk_update_debug_color( softColor );
		VBO_RenderSoftItems();
		return;
	}
#endif

#ifdef USE_PMLIGHT
	if ( tess.dlightPass ) {
		Vector4Set( color, 1.0f, 0.33f, 0.2f, tr.trisColor[3] );
	} else
#endif
	{
		Vector4Copy( tr.trisColor, color );
	}

	vk_bind_pipeline( pipeline );
	vk_bind_index();
	vk_bind_geometry( TESS_XYZ );
	vk_update_debug_color( color );
	vk_draw_geometry( depth_range, qtrue );

#else
	if ( r_showtris->integer == 1 && ( backEnd.drawConsole || backEnd.projection2D ) )
		return;

	GL_ClientState( 0, CLS_NONE );
	qglDisable( GL_TEXTURE_2D );

	qglColor4f( 1, 1, 1, 1 );

	GL_State( GLS_POLYMODE_LINE | GLS_DEPTHMASK_TRUE );
	qglDepthRange( 0, 0 );

	qglVertexPointer( 3, GL_FLOAT, sizeof( input->xyz[0] ), input->xyz );

	if ( qglLockArraysEXT ) {
		qglLockArraysEXT( 0, input->numVertexes );
	}

	R_DrawElements( input->numIndexes, input->indexes );

	if ( qglUnlockArraysEXT ) {
		qglUnlockArraysEXT();
	}

	qglEnable( GL_TEXTURE_2D );

	qglDepthRange( 0, 1 );
#endif
}


/*
================
DrawNormals

Draws vertex normals for debugging
================
*/
static void DrawNormals( const shaderCommands_t *input ) {
	int		i;
#ifdef USE_VULKAN
#ifdef USE_VBO
	if ( tess.vboIndex )
		return; // must be handled specially
#endif

	GL_Bind( tr.whiteImage );

	tess.numIndexes = 0;
	for ( i = 0; i < tess.numVertexes; i++ ) {
		VectorMA( tess.xyz[i], 2.0, tess.normal[i], tess.xyz[i + tess.numVertexes] );
		tess.indexes[  tess.numIndexes + 0 ] = i;
		tess.indexes[  tess.numIndexes + 1 ] = i + tess.numVertexes;
		tess.numIndexes += 2;
	}
	tess.numVertexes *= 2;
	Com_Memset( tess.svars.colors[0][0].rgba, tr.identityLightByte, tess.numVertexes * sizeof( color4ub_t ) );

	vk_bind_pipeline( vk.normals_debug_pipeline );
	vk_bind_index();
	vk_bind_geometry( TESS_XYZ | TESS_ST0 | TESS_RGBA0 );
	vk_draw_geometry( DEPTH_RANGE_ZERO, qtrue );
#else
	GL_ClientState( 0, CLS_NONE );

	qglDisable( GL_TEXTURE_2D );
	qglColor4f( 1, 1, 1, 1 );

	qglDepthRange( 0, 0 );	// never occluded

	GL_State( GLS_DEPTHMASK_TRUE );

	for ( i = tess.numVertexes-1; i >= 0; i-- ) {
		VectorMA( tess.xyz[i], 2.0, tess.normal[i], tess.xyz[i*2 + 1] );
		VectorCopy( tess.xyz[i], tess.xyz[i*2] );
	}

	qglVertexPointer( 3, GL_FLOAT, sizeof( tess.xyz[0] ), tess.xyz );

	if ( qglLockArraysEXT ) {
		qglLockArraysEXT( 0, tess.numVertexes * 2 );
	}

	qglDrawArrays( GL_LINES, 0, tess.numVertexes * 2 );

	if ( qglUnlockArraysEXT ) {
		qglUnlockArraysEXT();
	}

	qglEnable( GL_TEXTURE_2D );

	qglDepthRange( 0, 1 );
#endif
}


/*
==============
RB_BeginSurface

We must set some things up before beginning any tesselation,
because a surface may be forced to perform a RB_End due
to overflow.
==============
*/
void RB_BeginSurface( shader_t *shader, int fogNum ) {

	shader_t *state;

#ifdef USE_VBO
	if ( shader->isStaticShader && !shader->remappedShader ) {
		tess.allowVBO = qtrue;
	} else {
		tess.allowVBO = qfalse;
	}
#endif

	if ( shader->remappedShader ) {
		state = shader->remappedShader;
	} else {
		state = shader;
	}

#ifdef USE_PMLIGHT
	if ( tess.fogNum != fogNum || tess.shader != state ) {
		tess.dlightUpdateParams = qtrue;
	}
#endif

#ifdef USE_TESS_NEEDS_NORMAL
#ifdef USE_PMLIGHT
	tess.needsNormal = state->needsNormal || tess.dlightPass || r_shownormals->integer;
#else
	tess.needsNormal = state->needsNormal || r_shownormals->integer;
#endif
#endif

#ifdef USE_TESS_NEEDS_ST2
	tess.needsST2 = state->needsST2;
#endif

	tess.numIndexes = 0;
	tess.numVertexes = 0;
#ifdef USE_VULKAN
	tess.numSkinDraws = 0;
	tess.numMd3Draws = 0;
	tess.numMd3GpuDraws = 0;
	tess.md3GpuLightOffset = 0;
	tess.md3GpuLightValid = qfalse;
#endif
	tess.shader = state;
	tess.fogNum = fogNum;

#ifdef USE_LEGACY_DLIGHTS
	tess.dlightBits = 0;		// will be OR'd in by surface functions
#endif
	tess.xstages = state->stages;
	tess.numPasses = state->numUnfoggedPasses;

	tess.shaderTime = backEnd.refdef.floatTime - tess.shader->timeOffset;
	if ( tess.shader->clampTime && tess.shaderTime >= tess.shader->clampTime ) {
		tess.shaderTime = tess.shader->clampTime;
	}
}


/*
===================
DrawMultitextured

output = t0 * t1 or t0 + t1

t0 = most upstream according to spec
t1 = most downstream according to spec
===================
*/
#ifndef USE_VULKAN
static void DrawMultitextured( const shaderCommands_t *input, int stage ) {
	const shaderStage_t *pStage;

	pStage = tess.xstages[ stage ];

	GL_State( pStage->stateBits );

	if ( !setArraysOnce ) {
		R_ComputeColors( 0, tess.svars.colors[0], pStage );
		R_ComputeTexCoords( 0, &pStage->bundle[0] );
		R_ComputeTexCoords( 1, &pStage->bundle[1] );
		GL_ClientState( 0, CLS_TEXCOORD_ARRAY | CLS_COLOR_ARRAY );

		qglTexCoordPointer( 2, GL_FLOAT, 0, input->svars.texcoordPtr[0] );
		qglColorPointer( 4, GL_UNSIGNED_BYTE, 0, input->svars.colors[0].rgba );

		GL_ClientState( 1, CLS_TEXCOORD_ARRAY );
		qglTexCoordPointer( 2, GL_FLOAT, 0, input->svars.texcoordPtr[1] );
	}

	//
	// base
	//
	GL_SelectTexture( 0 );
	R_BindAnimatedImage( &pStage->bundle[0] );

	//
	// lightmap/secondary pass
	//
	GL_SelectTexture( 1 );
	qglEnable( GL_TEXTURE_2D );
	R_BindAnimatedImage( &pStage->bundle[1] );

	if ( r_lightmap->integer ) {
		GL_TexEnv( GL_REPLACE );
	} else {
		GL_TexEnv( pStage->mtEnv );
	}

	R_DrawElements( input->numIndexes, input->indexes );

	//
	// disable texturing on TEXTURE1, then select TEXTURE0
	//
	//GL_ClientState( 1, CLS_NONE );

	qglDisable( GL_TEXTURE_2D );
	GL_SelectTexture( 0 );
}
#endif


#ifdef USE_LEGACY_DLIGHTS
/*
===================
ProjectDlightTexture

Perform dynamic lighting with another rendering pass
===================
*/
#ifdef USE_VULKAN
static qboolean ProjectDlightTexture( void ) {
#else
static void ProjectDlightTexture( void ) {
#endif
	int i, l, a, b, c, color, *intColors;
	vec3_t	origin;
	byte	*colors;
#ifdef USE_VULKAN
	uint32_t pipeline;
	qboolean rebindIndex = qfalse;
#endif
	float radius, radiusInverseCubed;
	float intensity, remainder, modulate = 0.0f;
	vec3_t floatColor, dir;
	const dlight_t    *dl;

	if ( !backEnd.refdef.num_dlights ) {
#ifdef USE_VULKAN
		return rebindIndex;
#else
		return;
#endif
	}

	for ( l = 0 ; l < backEnd.refdef.num_dlights ; l++ ) {

		if ( !( tess.dlightBits & ( 1 << l ) ) ) {
			continue;	// this surface definitely doesn't have any of this light
		}

		// clear colors
		Com_Memset( tess.svars.colors, 0, sizeof( tess.svars.colors ) );

		// setup
		dl = &backEnd.refdef.dlights[l];
		VectorCopy( dl->transformed, origin );
		radius = dl->radius;
		radiusInverseCubed = dl->radiusInverseCubed;
		intensity = dl->intensity;
		floatColor[ 0 ] = dl->color[ 0 ] * 255.0f;
		floatColor[ 1 ] = dl->color[ 1 ] * 255.0f;
		floatColor[ 2 ] = dl->color[ 2 ] * 255.0f;

		// directional lights have max intensity and washout remainder intensity
		if ( dl->flags & REF_DIRECTED_DLIGHT ) {
			remainder = intensity * 0.125;
		} else {
			remainder = 0.0f;
		}

		colors = tess.svars.colors[0][0].rgba;
		for ( i = 0 ; i < tess.numVertexes ; i++, colors += 4 )
		{
			backEnd.pc.c_dlightVertexes++;

			// directional dlight, origin is a directional normal
			if ( dl->flags & REF_DIRECTED_DLIGHT ) {
				// twosided surfaces use absolute value of the calculated lighting
				modulate = intensity * DotProduct( dl->origin, tess.normal[ i ] );
				if ( tess.shader->cullType == CT_TWO_SIDED ) {
					modulate = fabs( modulate );
				}
				modulate += remainder;
			}
			// ball dlight
			else
			{
				dir[ 0 ] = radius - fabs( origin[ 0 ] - tess.xyz[ i ][ 0 ] );
				if ( dir[ 0 ] <= 0.0f ) {
					continue;
				}
				dir[ 1 ] = radius - fabs( origin[ 1 ] - tess.xyz[ i ][ 1 ] );
				if ( dir[ 1 ] <= 0.0f ) {
					continue;
				}
				dir[ 2 ] = radius - fabs( origin[ 2 ] - tess.xyz[ i ][ 2 ] );
				if ( dir[ 2 ] <= 0.0f ) {
					continue;
				}

				modulate = intensity * dir[ 0 ] * dir[ 1 ] * dir[ 2 ] * radiusInverseCubed;
			}

			// optimizations
			if ( modulate < ( 1.0f / 128.0f ) ) {
				continue;
			} else if ( modulate > 1.0f ) {
				modulate = 1.0f;
			}

			// set color
			color = Q_ftol( floatColor[ 0 ] * modulate );
			colors[ 0 ] = color > 255 ? 255 : color;
			color = Q_ftol( floatColor[ 1 ] * modulate );
			colors[ 1 ] = color > 255 ? 255 : color;
			color = Q_ftol( floatColor[ 2 ] * modulate );
			colors[ 2 ] = color > 255 ? 255 : color;
		}

		// build a list of triangles that need light
		numIndexes = 0;
		for ( i = 0 ; i < tess.numIndexes ; i += 3 ) {
			glIndex_t a, b, c;

			a = tess.indexes[i];
			b = tess.indexes[i+1];
			c = tess.indexes[i+2];
			if ( clipBits[a] & clipBits[b] & clipBits[c] ) {
				continue;	// not lighted
			}
			hitIndexes[numIndexes] = a;
			hitIndexes[numIndexes+1] = b;
			hitIndexes[numIndexes+2] = c;
			numIndexes += 3;
		}

		if ( numIndexes == 0 ) {
			continue;
		}

#ifndef USE_VULKAN
		GL_ClientState( 1, CLS_NONE );
		GL_ClientState( 0, CLS_TEXCOORD_ARRAY | CLS_COLOR_ARRAY );

		qglTexCoordPointer( 2, GL_FLOAT, 0, texCoordsArray[0] );
		qglColorPointer( 4, GL_UNSIGNED_BYTE, 0, colorArray );
#endif

		GL_Bind( tr.dlightImage );

#ifdef USE_VULKAN
		if ( numIndexes != tess.numIndexes ) {
			// re-bind index buffer for later fog pass
			rebindIndex = qtrue;
		}
		pipeline = vk.dlight_pipelines[/*dl->additive > 0 ? 1 :*/ 0][tess.shader->cullType][tess.shader->polygonOffset];
		vk_bind_pipeline( pipeline );
		vk_bind_index_ext( numIndexes, hitIndexes );
		vk_bind_geometry( TESS_RGBA0 | TESS_ST0 );
		vk_draw_geometry( DEPTH_RANGE_NORMAL, qtrue );
#else
		// include GLS_DEPTHFUNC_EQUAL so alpha tested surfaces don't add light
		// where they aren't rendered

		//if ( dl->additive ) {
		//	GL_State( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL );
		//} else {
			GL_State( GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL );
		//}

		R_DrawElements( numIndexes, hitIndexes );
#endif
		backEnd.pc.c_totalIndexes += numIndexes;
		backEnd.pc.c_dlightIndexes += numIndexes;
	}

#ifdef USE_VULKAN
	return rebindIndex;
#endif
}

#endif // USE_LEGACY_DLIGHTS

uint32_t VK_PushUniform( const vkUniform_t *uniform );
void VK_SetFogParams( vkUniform_t *uniform, int *fogStage );
static vkUniform_t uniform;
static qboolean s_glFogWasActive;
static qboolean s_glFogStateValid;

/*
===================
RB_FogPass

Blends a fog texture on top of everything else
===================
*/
#ifdef USE_VULKAN
static void RB_FogPass( qboolean rebindIndex ) {
#ifdef USE_FOG_ONLY
	uint32_t pipeline;
	uint32_t fogPass;
	int cull;
	int poly;
	int fog_stage;
	int i;

	// no fog pass in snooper
	if ( (tr.refdef.rdflags & RDF_SNOOPERVIEW) || tess.shader->noFog || !r_wolffog->integer ) {
		return;
	}

	// ydnar: no world, no fogging
	if ( backEnd.refdef.rdflags & RDF_NOWORLDMODEL ) {
		return;
	}

	fogPass = (uint32_t)( tess.shader->fogPass - 1 );
	cull = (int)tess.shader->cullType;
	poly = tess.shader->polygonOffset ? 1 : 0;

	// GPU-skinned model batch
	if ( tess.numSkinDraws > 0 ) {
		pipeline = vk.fog_skin_pipelines[fogPass][cull][poly];
		vk_bind_pipeline( pipeline );
		VK_SetFogParams( &uniform, &fog_stage );
		VK_PushUniform( &uniform );
		vk_update_descriptor( VK_DESC_FOG_ONLY, tr.fogImage->descriptor );
		if ( rebindIndex ) {
			vk_bind_index();
		}
		for ( i = 0; i < tess.numSkinDraws; i++ ) {
			const vkSkinDraw_t *draw = &tess.skinDraws[i];

			vk_bind_skin_uniform( draw->bone_offset );
			vk_draw_skin_geometry( draw->num_indexes, draw->first_index, draw->first_vertex, DEPTH_RANGE_NORMAL );
		}
		return;
	}

	// GPU-interpolated MD3/MDC model batch
	if ( tess.numMd3GpuDraws > 0 ) {
		vec4_t color;

		color[0] = color[1] = color[2] = color[3] = 1.0f;
		pipeline = vk.fog_md3_pipelines[fogPass][cull][poly];
		vk_bind_pipeline( pipeline );
		VK_SetFogParams( &uniform, &fog_stage );
		VK_PushUniform( &uniform );
		vk_update_descriptor( VK_DESC_FOG_ONLY, tr.fogImage->descriptor );
		vk_bind_skin_uniform( tess.md3GpuLightOffset );
		for ( i = 0; i < tess.numMd3GpuDraws; i++ ) {
			const vkMd3GpuDraw_t *draw = &tess.md3GpuDraws[i];

			vk_md3_set_stage_params( color, 0, draw->flags, draw->backlerp, 0 );
			if ( !vk_bind_md3_gpu_geometry( draw->new_offset, draw->old_offset, draw->st0_offset,
				draw->new_comp_offset, draw->old_comp_offset ) ) {
				continue;
			}
			vk_draw_md3_gpu_geometry( draw->num_indexes, draw->index_offset, DEPTH_RANGE_NORMAL );
		}
		return;
	}

	// static cached MD3/MDC model batch: the fog-only vertex shader reads the
	// cached vec4 xyz stream directly
	if ( tess.numMd3Draws > 0 ) {
		pipeline = vk.fog_pipelines[fogPass][cull][poly];
		vk_bind_pipeline( pipeline );
		VK_SetFogParams( &uniform, &fog_stage );
		VK_PushUniform( &uniform );
		vk_update_descriptor( VK_DESC_FOG_ONLY, tr.fogImage->descriptor );
		for ( i = 0; i < tess.numMd3Draws; i++ ) {
			const vkMd3Draw_t *draw = &tess.md3Draws[i];

			if ( !vk_bind_md3_geometry( TESS_XYZ, draw->vertex_offset, 0, 0, NULL, draw->num_vertices ) ) {
				continue;
			}
			vk_draw_md3_geometry( draw->num_indexes, draw->index_offset, DEPTH_RANGE_NORMAL );
		}
		if ( tess.numVertexes > 0 && tess.numIndexes > 0 ) {
			vk_bind_index();
			vk_bind_geometry( TESS_XYZ );
			vk_draw_geometry( DEPTH_RANGE_NORMAL, qtrue );
		}
		return;
	}

	pipeline = vk.fog_pipelines[fogPass][cull][poly];
#ifdef USE_VBO
	if ( tess.vboIndex && VBO_IsInstancedItem( tess.vboIndex ) ) {
		pipeline = vk.fog_foliage_pipelines[fogPass][cull][poly];
	}
#endif

	// fog parameters
	vk_bind_pipeline( pipeline );
	if ( rebindIndex ) {
		vk_bind_index();
	}
	VK_SetFogParams( &uniform, &fog_stage );
	VK_PushUniform( &uniform );
	vk_update_descriptor( VK_DESC_FOG_ONLY, tr.fogImage->descriptor );
	vk_draw_geometry( DEPTH_RANGE_NORMAL, qtrue );
#else
	uint32_t pipeline = vk.fog_pipelines[tess.shader->fogPass - 1][tess.shader->cullType][tess.shader->polygonOffset];
	const fog_t	*fog = tr.world->fogs + tess.fogNum;
	int	i;

	for ( i = 0; i < tess.numVertexes; i++ ) {
		tess.svars.colors[0][i] = fog->colorInt;
	}

	RB_CalcFogTexCoords( ( float * ) tess.svars.texcoords[0] );
	tess.svars.texcoordPtr[ 0 ] = tess.svars.texcoords[ 0 ];
	GL_Bind( tr.fogImage );

	vk_bind_pipeline( pipeline );
	if ( rebindIndex ) {
		vk_bind_index();
	}
	vk_bind_geometry( TESS_ST0 | TESS_RGBA0 );
	vk_draw_geometry( DEPTH_RANGE_NORMAL, qtrue );
#endif
#else
static void RB_FogPass( void ) {
	const fog_t	*fog;
	int			i;

	RB_CalcFogTexCoords( ( float * ) tess.svars.texcoords[0] );

	GL_ClientState( 1, CLS_NONE );
	GL_ClientState( 0, CLS_TEXCOORD_ARRAY | CLS_COLOR_ARRAY );

	qglColorPointer( 4, GL_UNSIGNED_BYTE, 0, tess.svars.colors[0].rgba );
	qglTexCoordPointer( 2, GL_FLOAT, 0, tess.svars.texcoords[0] );

	GL_SelectTexture( 0 );
	GL_Bind( tr.fogImage );

	if ( tess.shader->fogPass == FP_EQUAL ) {
		GL_State( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA | GLS_DEPTHFUNC_EQUAL );
	} else {
		GL_State( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA );
	}

	R_DrawElements( tess.numIndexes, tess.indexes );
#endif
}


/*
===============
R_ComputeColors
===============
*/
void R_ComputeColors( const int b, color4ub_t *dest, const shaderStage_t *pStage )
{
	int		i;

	if ( tess.numVertexes == 0 )
		return;

	//
	// rgbGen
	//
	switch ( pStage->bundle[b].rgbGen )
	{
		case CGEN_IDENTITY:
			Com_Memset( dest, 0xff, tess.numVertexes * 4 );
			break;
		default:
		case CGEN_IDENTITY_LIGHTING:
			Com_Memset( dest, tr.identityLightByte, tess.numVertexes * 4 );
			break;
		case CGEN_LIGHTING_DIFFUSE:
			RB_CalcDiffuseColor( ( unsigned char * ) dest );
			break;
		case CGEN_EXACT_VERTEX:
			Com_Memcpy( dest, tess.vertexColors, tess.numVertexes * sizeof( tess.vertexColors[0] ) );
			break;
		case CGEN_CONST:
			for ( i = 0; i < tess.numVertexes; i++ ) {
				dest[i] = pStage->bundle[b].constantColor;
			}
			break;
		case CGEN_VERTEX:
			if ( tr.identityLight == 1 )
			{
				Com_Memcpy( dest, tess.vertexColors, tess.numVertexes * sizeof( tess.vertexColors[0] ) );
			}
			else
			{
				for ( i = 0; i < tess.numVertexes; i++ )
				{
					dest[i].rgba[0] = tess.vertexColors[i].rgba[0] * tr.identityLight;
					dest[i].rgba[1] = tess.vertexColors[i].rgba[1] * tr.identityLight;
					dest[i].rgba[2] = tess.vertexColors[i].rgba[2] * tr.identityLight;
					dest[i].rgba[3] = tess.vertexColors[i].rgba[3];
				}
			}
			break;
		case CGEN_ONE_MINUS_VERTEX:
			if ( tr.identityLight == 1 )
			{
				for ( i = 0; i < tess.numVertexes; i++ )
				{
					dest[i].rgba[0] = 255 - tess.vertexColors[i].rgba[0];
					dest[i].rgba[1] = 255 - tess.vertexColors[i].rgba[1];
					dest[i].rgba[2] = 255 - tess.vertexColors[i].rgba[2];
				}
			}
			else
			{
				for ( i = 0; i < tess.numVertexes; i++ )
				{
					dest[i].rgba[0] = ( 255 - tess.vertexColors[i].rgba[0] ) * tr.identityLight;
					dest[i].rgba[1] = ( 255 - tess.vertexColors[i].rgba[1] ) * tr.identityLight;
					dest[i].rgba[2] = ( 255 - tess.vertexColors[i].rgba[2] ) * tr.identityLight;
				}
			}
			break;
		case CGEN_FOG:
			{
				const fog_t *fog = tr.world->fogs + tess.fogNum;

				for ( i = 0; i < tess.numVertexes; i++ ) {
					dest[i].u32 = fog->parms.colorInt;
				}
			}
			break;
		case CGEN_WAVEFORM:
			RB_CalcWaveColor( &pStage->bundle[b].rgbWave, dest->rgba );
			break;
		case CGEN_ENTITY:
			RB_CalcColorFromEntity( dest->rgba );
			break;
		case CGEN_ONE_MINUS_ENTITY:
			RB_CalcColorFromOneMinusEntity( dest->rgba );
			break;
	}

	//
	// alphaGen
	//
	switch ( pStage->bundle[b].alphaGen )
	{
	case AGEN_SKIP:
		break;
	case AGEN_IDENTITY:
		if ( ( pStage->bundle[b].rgbGen == CGEN_VERTEX && tr.identityLight != 1 ) ||
			 pStage->bundle[b].rgbGen != CGEN_VERTEX ) {
			for ( i = 0; i < tess.numVertexes; i++ ) {
				dest[i].rgba[3] = 255;
			}
		}
		break;
	case AGEN_CONST:
		for ( i = 0; i < tess.numVertexes; i++ ) {
			dest[i].rgba[3] = pStage->bundle[b].constantColor.rgba[3];
		}
		break;
	case AGEN_WAVEFORM:
		RB_CalcWaveAlpha( &pStage->bundle[b].alphaWave, dest->rgba );
		break;
	case AGEN_LIGHTING_SPECULAR:
		RB_CalcSpecularAlpha( dest->rgba );
		break;
	case AGEN_ENTITY:
		RB_CalcAlphaFromEntity( dest->rgba );
		break;
	case AGEN_ONE_MINUS_ENTITY:
		RB_CalcAlphaFromOneMinusEntity( dest->rgba );
		break;
		// Ridah
	case AGEN_NORMALZFADE:
		RB_CalcNormalZFade( pStage->bundle[b].constantColor.rgba[3], pStage->bundle[b].zFadeBounds, dest->rgba );
		break;
		// done.
	case AGEN_VERTEX:
		for ( i = 0; i < tess.numVertexes; i++ ) {
			dest[i].rgba[3] = tess.vertexColors[i].rgba[3];
		}
		break;
	case AGEN_ONE_MINUS_VERTEX:
		for ( i = 0; i < tess.numVertexes; i++ )
		{
			dest[i].rgba[3] = 255 - tess.vertexColors[i].rgba[3];
		}
		break;
	case AGEN_PORTAL:
		{
			for ( i = 0; i < tess.numVertexes; i++ )
			{
				unsigned char alpha;
				float len;
				vec3_t v;

				VectorSubtract( tess.xyz[i], backEnd.viewParms.orientation.origin, v );
				len = VectorLength( v ) * tess.shader->portalRangeR;

				if ( len > 1 )
				{
					alpha = 0xff;
				}
				else
				{
					alpha = len * 0xff;
				}

				dest[i].rgba[3] = alpha;
			}
		}
		break;
	}

	//
	// fog adjustment for colors to fade out as fog increases
	//
	if ( tess.fogNum && !tess.shader->noFog )
	{
		switch ( pStage->bundle[b].adjustColorsForFog )
		{
		case ACFF_MODULATE_RGB:
			RB_CalcModulateColorsByFog( dest->rgba );
			break;
		case ACFF_MODULATE_ALPHA:
			RB_CalcModulateAlphasByFog( dest->rgba );
			break;
		case ACFF_MODULATE_RGBA:
			RB_CalcModulateRGBAsByFog( dest->rgba );
			break;
		case ACFF_NONE:
			break;
		}
	}
}


/*
===============
R_ComputeTexCoords
===============
*/
void R_ComputeTexCoords( const int b, const textureBundle_t *bundle ) {
	int	i;
	int tm;
	vec2_t *src, *dst;

	if ( !tess.numVertexes )
		return;

	src = dst = tess.svars.texcoords[b];

	//
	// generate the texture coordinates
	//
	switch ( bundle->tcGen )
	{
	case TCGEN_IDENTITY:
		src = tess.texCoords00;
		break;
	case TCGEN_TEXTURE:
		src = tess.texCoords[0];
		break;
	case TCGEN_LIGHTMAP:
		src = tess.texCoords[1];
		break;
	case TCGEN_VECTOR:
		for ( i = 0 ; i < tess.numVertexes ; i++ ) {
			dst[i][0] = DotProduct( tess.xyz[i], bundle->tcGenVectors[0] );
			dst[i][1] = DotProduct( tess.xyz[i], bundle->tcGenVectors[1] );
		}
		break;
	case TCGEN_FOG:
		RB_CalcFogTexCoords( ( float * ) dst );
		break;
	case TCGEN_ENVIRONMENT_MAPPED:
		RB_CalcEnvironmentTexCoords( ( float * ) dst );
		break;
	case TCGEN_ENVIRONMENT_MAPPED_FP:
		RB_CalcEnvironmentTexCoordsFP( ( float * ) dst, bundle->isScreenMap );
		break;
	case TCGEN_FIRERISEENV_MAPPED:
		RB_CalcFireRiseEnvTexCoords( ( float * ) dst );
		break;
	case TCGEN_BAD:
		return;
	}

	//
	// alter texture coordinates
	//
	for ( tm = 0; tm < bundle->numTexMods ; tm++ ) {
		switch ( bundle->texMods[tm].type )
		{
		case TMOD_NONE:
			tm = TR_MAX_TEXMODS; // break out of for loop
			break;

		case TMOD_SWAP:
			RB_CalcSwapTexCoords( (float *)src, (float *) dst );
			src = dst;
			break;

		case TMOD_TURBULENT:
			RB_CalcTurbulentTexCoords( &bundle->texMods[tm].wave, (float *)src, (float *) dst );
			src = dst;
			break;

		case TMOD_ENTITY_TRANSLATE:
			RB_CalcScrollTexCoords( backEnd.currentEntity->e.shaderTexCoord, (float *)src, (float *) dst );
			src = dst;
			break;

		case TMOD_SCROLL:
			RB_CalcScrollTexCoords( bundle->texMods[tm].scroll, (float *)src, (float *) dst );
			src = dst;
			break;

		case TMOD_SCALE:
			RB_CalcScaleTexCoords( bundle->texMods[tm].scale, (float *) src, (float *) dst );
			src = dst;
			break;

		case TMOD_STRETCH:
			RB_CalcStretchTexCoords( &bundle->texMods[tm].wave, (float *)src, (float *) dst );
			src = dst;
			break;

		case TMOD_TRANSFORM:
			RB_CalcTransformTexCoords( &bundle->texMods[tm], (float *)src, (float *) dst );
			src = dst;
			break;

		case TMOD_ROTATE:
			RB_CalcRotateTexCoords( bundle->texMods[tm].rotateSpeed, (float *) src, (float *) dst );
			src = dst;
			break;

		default:
			ri.Error( ERR_DROP, "ERROR: unknown texmod '%d' in shader '%s'", bundle->texMods[tm].type, tess.shader->name );
			break;
		}
	}

	/*if ( r_mergeLightmaps->integer && bundle->isLightmap && bundle->tcGen != TCGEN_LIGHTMAP ) {
		// adjust texture coordinates to map on proper lightmap
		for ( i = 0 ; i < tess.numVertexes ; i++ ) {
			dst[i][0] = (src[i][0] * tr.lightmapScale[0] ) + tess.shader->lightmapOffset[0];
			dst[i][1] = (src[i][1] * tr.lightmapScale[1] ) + tess.shader->lightmapOffset[1];
		}
		src = dst;
	}*/

	tess.svars.texcoordPtr[ b ] = src;
}


extern void R_Fog( glfog_t *curfog );

/*
==============
SetIteratorFog
	set the fog parameters for this pass
==============
*/
void SetIteratorFog( void ) {
	// changed for problem when you start the game with r_fastsky set to '1'
//	if(r_fastsky->integer || backEnd.refdef.rdflags & RDF_NOWORLDMODEL ) {
	if ( backEnd.refdef.rdflags & RDF_NOWORLDMODEL ) {
		R_FogOff();
		return;
	}

	if ( backEnd.refdef.rdflags & RDF_DRAWINGSKY ) {
		if ( glfogsettings[FOG_SKY].registered ) {
			R_Fog( &glfogsettings[FOG_SKY] );
		} else {
			R_FogOff();
		}

		return;
	}

	if ( skyboxportal && backEnd.refdef.rdflags & RDF_SKYBOXPORTAL ) {
		if ( glfogsettings[FOG_PORTALVIEW].registered ) {
			R_Fog( &glfogsettings[FOG_PORTALVIEW] );
		} else {
			R_FogOff();
		}
	} else {
		if ( glfogNum > FOG_NONE ) {
			R_Fog( &glfogsettings[FOG_CURRENT] );
		} else {
			R_FogOff();
		}
	}
}


#ifdef USE_VULKAN
/*
** VK_SetGLFogParams
**
** Fills the runtime glFog parameters from the active glfogsettings entry.
** This is the Vulkan equivalent of fixed-function GL linear/exponential fog;
** the volume/world fog texture path is handled separately by RB_FogPass().
*/
static qboolean VK_SetGLFogParams( vkUniform_t *u ) {
	const glfog_t *fog;

	if ( backEnd.projection2D ) {
		u->glFogParams[3] = -1.0f;
		return qfalse;
	}

	fog = R_GetActiveGLFog();
	if ( !fog ) {
		u->glFogParams[3] = -1.0f;
		return qfalse;
	}

	Vector4Copy( fog->color, u->glFogColor );
	u->glFogParams[0] = fog->start;
	u->glFogParams[1] = r_zfar->value ? r_zfar->value : fog->end;
	u->glFogParams[2] = fog->density;
	u->glFogParams[3] = ( fog->mode == GL_EXP ) ? 1.0f : 0.0f;

	// view forward expressed in the same space as the geometry being drawn;
	// the world entity already uses world coordinates, other entities use
	// model space (matching backEnd.orientation.viewOrigin)
	if ( !backEnd.currentEntity || backEnd.currentEntity == &tr.worldEntity ) {
		VectorCopy( backEnd.viewParms.orientation.axis[0], u->glFogView );
	} else {
		u->glFogView[0] = DotProduct( backEnd.viewParms.orientation.axis[0], backEnd.orientation.axis[0] );
		u->glFogView[1] = DotProduct( backEnd.viewParms.orientation.axis[0], backEnd.orientation.axis[1] );
		u->glFogView[2] = DotProduct( backEnd.viewParms.orientation.axis[0], backEnd.orientation.axis[2] );
		VectorNormalize( u->glFogView ); // compensate for scaled entity axes
	}
	u->glFogView[3] = 0.0f;

	return qtrue;
}


/*
** RB_VkGetEnvParams
**
** The RB_CalcEnvironmentTexCoords() parameters of the current entity (view
** origin in model space, s/t adjust from its origin, the two axis rows the
** reflection is projected on), shared by the generic vertex shader and the
** GPU model shaders.
*/
void RB_VkGetEnvParams( vec4_t env[3] ) {
	float sAdjust, tAdjust;
	int i;

	sAdjust = VectorLength( backEnd.orientation.origin ) * 0.00390625f;
	sAdjust = 0.5f - ( sAdjust - floor( sAdjust ) );

	tAdjust = backEnd.orientation.origin[2] * 0.00390625f;
	tAdjust = 0.5f - ( tAdjust - floor( tAdjust ) );

	env[0][0] = backEnd.orientation.viewOrigin[0];
	env[0][1] = backEnd.orientation.viewOrigin[1];
	env[0][2] = backEnd.orientation.viewOrigin[2];
	env[0][3] = sAdjust;

	for ( i = 0; i < 3; i++ ) {
		env[1][i] = backEnd.orientation.axis[i][1] * 0.5f;
		env[2][i] = backEnd.orientation.axis[i][2] * 0.5f;
	}
	env[1][3] = tAdjust;
	env[2][3] = 0.0f;
}


/*
** RB_VkModelFogOk
**
** True if a GPU model surface can take this batch's fog volume: its fog pass
** is drawn by the model shaders, but stages that modulate their colors by the
** fog (adjustColorsForFog) need the CPU vertices.
*/
qboolean RB_VkModelFogOk( void ) {
	int i;

	if ( !tess.fogNum || tess.shader->noFog ) {
		return qtrue;
	}

	for ( i = 0; i < MAX_SHADER_STAGES && tess.xstages[i]; i++ ) {
		int b;

		for ( b = 0; b < tess.xstages[i]->numTexBundles; b++ ) {
			if ( tess.xstages[i]->bundle[b].adjustColorsForFog != ACFF_NONE ) {
				return qfalse;
			}
		}
	}

	return qtrue;
}
#endif


/*
** RB_IterateStagesGeneric
*/
#ifdef USE_VULKAN
/*
** VK_SkinStageColor
**
** Mirrors R_ComputeColors() for the shader color/alpha modes supported by
** the GPU skinning path. The result is uploaded into each skin draw's
** uniform block and evaluated per vertex in skin_vert.tmpl.
*/
static void VK_SkinStageColor( const shaderStage_t *pStage, vec4_t color, int *mode ) {
	const textureBundle_t *bundle = &pStage->bundle[0];
	const trRefEntity_t *ent = backEnd.currentEntity;
	float r, g, b, a;

	switch ( bundle->rgbGen ) {
		case CGEN_LIGHTING_DIFFUSE:
			*mode = 1;
			r = g = b = 1.0f;
			a = 1.0f;
			break;
		case CGEN_IDENTITY:
			*mode = 0;
			r = g = b = 1.0f;
			a = 1.0f;
			break;
		case CGEN_BAD:
		case CGEN_IDENTITY_LIGHTING:
			*mode = 0;
			r = g = b = (float)tr.identityLightByte / 255.0f;
			a = r;
			break;
		case CGEN_CONST:
			*mode = 0;
			r = bundle->constantColor.rgba[0] / 255.0f;
			g = bundle->constantColor.rgba[1] / 255.0f;
			b = bundle->constantColor.rgba[2] / 255.0f;
			a = bundle->constantColor.rgba[3] / 255.0f;
			break;
		case CGEN_ENTITY:
			*mode = 0;
			if ( ent ) {
				r = ent->e.shader.rgba[0] / 255.0f;
				g = ent->e.shader.rgba[1] / 255.0f;
				b = ent->e.shader.rgba[2] / 255.0f;
				a = ent->e.shader.rgba[3] / 255.0f;
			} else {
				r = g = b = a = 1.0f;
			}
			break;
		case CGEN_ONE_MINUS_ENTITY:
			*mode = 0;
			if ( ent ) {
				r = 1.0f - ent->e.shader.rgba[0] / 255.0f;
				g = 1.0f - ent->e.shader.rgba[1] / 255.0f;
				b = 1.0f - ent->e.shader.rgba[2] / 255.0f;
				a = 1.0f - ent->e.shader.rgba[3] / 255.0f;
			} else {
				r = g = b = a = 1.0f;
			}
			break;
		default:
			*mode = 0;
			r = g = b = a = 1.0f;
			break;
	}

	switch ( bundle->alphaGen ) {
		case AGEN_IDENTITY:
			a = 1.0f;
			break;
		case AGEN_CONST:
			a = bundle->constantColor.rgba[3] / 255.0f;
			break;
		case AGEN_ENTITY:
			if ( ent ) {
				a = ent->e.shader.rgba[3] / 255.0f;
			}
			break;
		case AGEN_ONE_MINUS_ENTITY:
			if ( ent ) {
				a = 1.0f - ent->e.shader.rgba[3] / 255.0f;
			}
			break;
		case AGEN_SKIP:
		default:
			break;
	}

	color[0] = r;
	color[1] = g;
	color[2] = b;
	color[3] = a;
}

static color4ub_t s_md3Colors[NUM_TEXTURE_BUNDLES][SHADER_MAX_VERTEXES];

/*
** VK_Md3StageColors
**
** Mirrors R_ComputeColors() for the static single-frame MD3 path, using the
** cached frame-0 normals for diffuse lighting and the current entity color.
*/
static qboolean VK_Md3StageColors( const shaderStage_t *pStage, int bundleIndex,
	const vec3_t *normals, int numVertexes, color4ub_t *dest ) {
	const textureBundle_t *bundle = &pStage->bundle[bundleIndex];
	const trRefEntity_t *ent = backEnd.currentEntity;
	color4ub_t base;
	int i;

	if ( dest == NULL || numVertexes <= 0 ) {
		return qfalse;
	}

	base.u32 = 0xffffffffu;
	switch ( bundle->rgbGen ) {
		case CGEN_IDENTITY:
			base.u32 = 0xffffffffu;
			break;
		case CGEN_BAD:
		case CGEN_IDENTITY_LIGHTING:
			base.rgba[0] = base.rgba[1] = base.rgba[2] = base.rgba[3] = (byte)tr.identityLightByte;
			break;
		case CGEN_CONST:
			base = bundle->constantColor;
			break;
		case CGEN_ENTITY:
			if ( ent ) {
				base = ent->e.shader;
			}
			break;
		case CGEN_ONE_MINUS_ENTITY:
			if ( ent ) {
				for ( i = 0; i < 4; i++ ) {
					base.rgba[i] = (byte)( 255 - ent->e.shader.rgba[i] );
				}
			}
			break;
		case CGEN_LIGHTING_DIFFUSE:
			base.u32 = 0xffffffffu;
			break;
		default:
			return qfalse;
	}

	switch ( bundle->alphaGen ) {
		case AGEN_SKIP:
			break;
		case AGEN_IDENTITY:
			base.rgba[3] = 255;
			break;
		case AGEN_CONST:
			base.rgba[3] = bundle->constantColor.rgba[3];
			break;
		case AGEN_ENTITY:
			if ( ent ) {
				base.rgba[3] = ent->e.shader.rgba[3];
			}
			break;
		case AGEN_ONE_MINUS_ENTITY:
			if ( ent ) {
				base.rgba[3] = (byte)( 255 - ent->e.shader.rgba[3] );
			}
			break;
		default:
			return qfalse;
	}

	if ( bundle->rgbGen == CGEN_LIGHTING_DIFFUSE ) {
		if ( normals == NULL || ent == NULL ) {
			return qfalse;
		}
		for ( i = 0; i < numVertexes; i++ ) {
			int dp = Q_ftol( ENTITY_LIGHT_STEPS * DotProduct( normals[i], ent->lightDir ) );

			if ( dp <= 0 ) {
				dest[i].u32 = (uint32_t)ent->entityLightInt[0];
			} else if ( dp >= ENTITY_LIGHT_STEPS ) {
				dest[i].u32 = (uint32_t)ent->entityLightInt[ENTITY_LIGHT_STEPS - 1];
			} else {
				dest[i].u32 = (uint32_t)ent->entityLightInt[dp];
			}
			dest[i].rgba[3] = base.rgba[3];
		}
	} else {
		uint32_t *out = (uint32_t *)dest;
		for ( i = 0; i < numVertexes; i++ ) {
			out[i] = base.u32;
		}
	}

	return qtrue;
}

static void RB_IterateStagesGeneric( const shaderCommands_t *input, qboolean fogCollapse )
#else
static void RB_IterateStagesGeneric( const shaderCommands_t *input )
#endif
{
	const shaderStage_t *pStage;
	int tess_flags;
	int stage, i;

#ifdef USE_VULKAN
	uint32_t pipeline;
	int fog_stage;
	qboolean pushUniform;
	qboolean glFogActive;
	qboolean foliage;
	qboolean skin;
	qboolean md3;
	qboolean md3Gpu;
	float glFogMode;
	vec4_t skinColor;
	int skinMode;
	int stageEnv;
	VkBuffer saved_index_buffer = VK_NULL_HANDLE;
	uint32_t saved_index_offset = 0;

	skin = ( tess.numSkinDraws > 0 ) ? qtrue : qfalse;
	md3 = ( tess.numMd3Draws > 0 ) ? qtrue : qfalse;
	md3Gpu = ( tess.numMd3GpuDraws > 0 ) ? qtrue : qfalse;

	if ( ( !md3 && !md3Gpu ) || tess.numIndexes > 0 ) {
		vk_bind_index();
		saved_index_buffer = vk.cmd->curr_index_buffer;
		saved_index_offset = vk.cmd->curr_index_offset;
	}

#ifdef USE_VBO
	foliage = ( tess.vboIndex && VBO_IsInstancedItem( tess.vboIndex ) ) ? qtrue : qfalse;
#else
	foliage = qfalse;
#endif

	tess_flags = input->shader->tessFlags;

	pushUniform = qfalse;

#ifdef USE_VULKAN
	{
		glFogActive = VK_SetGLFogParams( &uniform );
		glFogMode = glFogActive ? uniform.glFogParams[3] : -1.0f;

		if ( glFogActive ) {
			// eye-plane fog depth is computed in gen_vert from this eye position
			VectorCopy( backEnd.orientation.viewOrigin, uniform.eyePos );
			uniform.eyePos[3] = 0.0f;
			pushUniform = qtrue;
		} else if ( s_glFogWasActive || !s_glFogStateValid ) {
			// push once to turn the shader path off, including after a restart
			pushUniform = qtrue;
		}
	}
#endif

#ifdef USE_FOG_COLLAPSE
	if ( fogCollapse ) {
		VK_SetFogParams( &uniform, &fog_stage );
		VectorCopy( backEnd.orientation.viewOrigin, uniform.eyePos );
		if ( tess_flags & TESS_VPOS ) {
			RB_VkGetEnvParams( uniform.env );
			tess_flags &= ~TESS_VPOS;
		}
		vk_update_descriptor( VK_DESC_FOG_COLLAPSE, tr.fogImage->descriptor );
		pushUniform = qtrue;
	} else
#endif
	{
		fog_stage = 0;
		if ( tess_flags & TESS_VPOS ) {
			VectorCopy( backEnd.orientation.viewOrigin, uniform.eyePos );
			RB_VkGetEnvParams( uniform.env );
			tess_flags &= ~TESS_VPOS;
			pushUniform = qtrue;
		}
	}
#endif // USE_VULKAN

	for ( stage = 0; stage < MAX_SHADER_STAGES; stage++ )
	{
		pStage = tess.xstages[ stage ];
		if ( !pStage )
			break;

#ifdef USE_VBO
		tess.vboStage = stage;
#endif

#ifdef USE_VULKAN
		tess_flags |= pStage->tessFlags;

		for ( i = 0;  i < pStage->numTexBundles; i++ ) {
			if ( pStage->bundle[i].image[0] != NULL ) {
				GL_SelectTexture( i );
				R_BindAnimatedImage( &pStage->bundle[i] );
				if ( tess_flags & ( TESS_ST0 << i ) ) {
					R_ComputeTexCoords( i, &pStage->bundle[i] );
				}
				if ( tess_flags & ( TESS_RGBA0 << i ) ) {
					R_ComputeColors( i, tess.svars.colors[i], pStage );
				}
				if ( tess_flags & (TESS_ENT0 << i) && backEnd.currentEntity ) {
					uniform.ent.color[i][0] = backEnd.currentEntity->e.shader.rgba[0] / 255.0;
					uniform.ent.color[i][1] = backEnd.currentEntity->e.shader.rgba[1] / 255.0;
					uniform.ent.color[i][2] = backEnd.currentEntity->e.shader.rgba[2] / 255.0;
					uniform.ent.color[i][3] = pStage->bundle[i].alphaGen == AGEN_IDENTITY ? 1.0 : (backEnd.currentEntity->e.shader.rgba[3] / 255.0);
					pushUniform = qtrue;
				}
			}
		}

		{
			qboolean wantFog = glFogActive && pStage->fogEnabled;

			if ( wantFog != s_glFogWasActive ) {
				pushUniform = qtrue;
			}
			uniform.glFogParams[3] = wantFog ? glFogMode : -1.0f;

			if ( pushUniform ) {
				pushUniform = qfalse;
				if ( VK_PushUniform( &uniform ) != ~0U ) {
					s_glFogWasActive = wantFog;
					s_glFogStateValid = qtrue;
				}
			}
		}

		GL_SelectTexture( 0 );

		if ( r_lightmap->integer && pStage->bundle[1].isLightmap ) {
			//GL_SelectTexture( 0 );
			GL_Bind( tr.whiteImage ); // replace diffuse texture with a white one thus effectively render only lightmap
		}

		stageEnv = ( pStage->tessFlags & TESS_ENV ) ? 1 : 0;

		if ( skin ) {
			if ( backEnd.viewParms.portalView == PV_MIRROR ) {
				pipeline = pStage->vk_skin_mirror_pipeline[fog_stage];
			} else {
				pipeline = pStage->vk_skin_pipeline[fog_stage];
			}

			VK_SkinStageColor( pStage, skinColor, &skinMode );
			vk_bind_pipeline( pipeline );
			vk_skin_set_stage_params( skinColor, skinMode, stageEnv );
			for ( i = 0; i < tess.numSkinDraws; i++ ) {
				const vkSkinDraw_t *draw = &tess.skinDraws[i];

				vk_bind_skin_uniform( draw->bone_offset );
				vk_draw_skin_geometry( draw->num_indexes, draw->first_index, draw->first_vertex, tess.depthRange );
			}
		} else if ( md3 ) {
			if ( backEnd.viewParms.portalView == PV_MIRROR ) {
				pipeline = pStage->vk_mirror_pipeline[fog_stage];
			} else {
				pipeline = pStage->vk_pipeline[fog_stage];
			}

			vk_bind_pipeline( pipeline );
			for ( i = 0; i < tess.numMd3Draws; i++ ) {
				const vkMd3Draw_t *draw = &tess.md3Draws[i];
				const color4ub_t *colors[3] = { NULL, NULL, NULL };
				uint32_t md3_flags = pStage->vkMd3TessFlags;
				int b;

				for ( b = 0; b < NUM_TEXTURE_BUNDLES; b++ ) {
					if ( md3_flags & ( TESS_RGBA0 << b ) ) {
						if ( !VK_Md3StageColors( pStage, b, draw->normals, draw->num_vertices, s_md3Colors[b] ) ) {
							md3_flags = 0;
							break;
						}
						colors[b] = s_md3Colors[b];
					}
				}

				if ( !md3_flags || !vk_bind_md3_geometry( md3_flags, draw->vertex_offset, draw->st0_offset, draw->normal_offset, colors, draw->num_vertices ) ) {
					continue;
				}
				vk_draw_md3_geometry( draw->num_indexes, draw->index_offset, tess.depthRange );
			}

			if ( tess.numIndexes > 0 && tess.numVertexes > 0 ) {
				if ( saved_index_buffer != VK_NULL_HANDLE ) {
					vk_bind_index_buffer( saved_index_buffer, saved_index_offset );
				}
				vk_bind_geometry( pStage->vkMd3TessFlags );
				vk_draw_geometry( tess.depthRange, qtrue );
			}
		} else if ( md3Gpu ) {
			if ( backEnd.viewParms.portalView == PV_MIRROR ) {
				pipeline = pStage->vk_md3_mirror_pipeline[fog_stage];
			} else {
				pipeline = pStage->vk_md3_pipeline[fog_stage];
			}

			VK_SkinStageColor( pStage, skinColor, &skinMode );
			vk_bind_pipeline( pipeline );
			vk_bind_skin_uniform( tess.md3GpuLightOffset );
			for ( i = 0; i < tess.numMd3GpuDraws; i++ ) {
				const vkMd3GpuDraw_t *draw = &tess.md3GpuDraws[i];

				vk_md3_set_stage_params( skinColor, skinMode, draw->flags, draw->backlerp, stageEnv );
				if ( !vk_bind_md3_gpu_geometry( draw->new_offset, draw->old_offset, draw->st0_offset,
					draw->new_comp_offset, draw->old_comp_offset ) ) {
					continue;
				}
				vk_draw_md3_gpu_geometry( draw->num_indexes, draw->index_offset, tess.depthRange );
			}
		} else {
			if ( foliage ) {
				if ( backEnd.viewParms.portalView == PV_MIRROR ) {
					pipeline = pStage->vk_foliage_mirror_pipeline[fog_stage];
				} else {
					pipeline = pStage->vk_foliage_pipeline[fog_stage];
				}
			} else if ( backEnd.viewParms.portalView == PV_MIRROR ) {
				pipeline = pStage->vk_mirror_pipeline[fog_stage];
			} else {
				pipeline = pStage->vk_pipeline[fog_stage];
			}

			vk_bind_pipeline( pipeline );
			vk_bind_geometry( tess_flags );
			vk_draw_geometry( tess.depthRange, qtrue );

			if ( pStage->depthFragment ) {
				if ( backEnd.viewParms.portalView == PV_MIRROR )
					pipeline = pStage->vk_mirror_pipeline_df;
				else
					pipeline = pStage->vk_pipeline_df;
				vk_bind_pipeline( pipeline );
				vk_draw_geometry( tess.depthRange, qtrue );
			}
		}
#else
		R_ComputeColors( 0, tess.svars.colors[0].rgba, pStage );

		R_ComputeTexCoords( 0, &pStage->bundle[0] );

		//
		// do multitexture
		//
		if ( pStage->bundle[1].image[0] != NULL )
		{
			DrawMultitextured( input, stage );
		}
		else
		{
			if ( !setArraysOnce )
			{
				R_ComputeTexCoords( 0, &pStage->bundle[0] );
				R_ComputeColors( 0, tess.svars.colors[0], pStage );

				GL_ClientState( 1, CLS_NONE );
				GL_ClientState( 0, CLS_TEXCOORD_ARRAY | CLS_COLOR_ARRAY );

				qglTexCoordPointer( 2, GL_FLOAT, 0, input->svars.texcoordPtr[0] );
				qglColorPointer( 4, GL_UNSIGNED_BYTE, 0, input->svars.colors[0].rgba );
			}

			//
			// set state
			//
			R_BindAnimatedImage( &pStage->bundle[0] );

			GL_State( pStage->stateBits );

			//
			// draw
			//
			R_DrawElements( input->numIndexes, input->indexes );
		}
#endif

		// allow skipping out to show just lightmaps during development
		if ( r_lightmap->integer && ( pStage->bundle[0].isLightmap || pStage->bundle[1].isLightmap ) )
			break;

		tess_flags = 0;
	}

#ifdef USE_VULKAN
	if ( pushUniform ) {
		VK_PushUniform( &uniform );
	}
	if ( tess_flags && !skin && !md3 && !md3Gpu ) // fog-only shaders?
		vk_bind_geometry( tess_flags );
#endif
}


#ifdef USE_VULKAN

void VK_SetFogParams( vkUniform_t *uniform, int *fogStage )
{
	// same gates as RB_FogPass / GL ARB_SetupLightParams
	if ( tess.fogNum && tess.shader->fogPass &&
		!( ( tr.refdef.rdflags & RDF_SNOOPERVIEW ) || tess.shader->noFog || !r_wolffog->integer ) &&
		!( backEnd.refdef.rdflags & RDF_NOWORLDMODEL ) ) {
		const fogProgramParms_t *fp = RB_CalcFogProgramParms();
		// vertex data
		Vector4Copy( fp->fogDistanceVector, uniform->fogDistanceVector );
		Vector4Copy( fp->fogDepthVector, uniform->fogDepthVector );
		uniform->fogEyeT[0] = fp->eyeT;
		if ( !fp->eyeInside ) {
			uniform->fogEyeT[1] = 0.0; // fog eye out
		} else {
			uniform->fogEyeT[1] = 1.0; // fog eye in
		}
		// fragment data
		Vector4Copy( fp->fogColor, uniform->fogColor );
		*fogStage = 1;
	} else {
		*fogStage = 0;
	}
}


#ifdef USE_PMLIGHT
static void VK_SetLightParams( vkUniform_t *uniform, const dlight_t *dl ) {
	float radius = R_GetDlightRadius( dl );
	float intensity = R_GetDlightIntensity( dl );

	R_GetDlightColor( dl, uniform->light.color );

#ifdef USE_VULKAN
	if ( !glConfig.deviceSupportsGamma && !vk.fboActive )
#else
	if ( !glConfig.deviceSupportsGamma )
#endif
		VectorScale( uniform->light.color, 2 * powf( r_intensity->value, r_gamma->value ), uniform->light.color );

	// vertex data
	VectorCopy( backEnd.orientation.viewOrigin, uniform->eyePos ); uniform->eyePos[3] = 0.0f;
	VectorCopy( dl->transformed, uniform->light.pos ); uniform->light.pos[3] = 0.0f;

	// fragment data
	if ( dl->flags & REF_DIRECTED_DLIGHT )
	{
		// directional lights have no position: light.pos holds the (rotated)
		// direction, there is no distance attenuation and intensity is applied
		// by the per-pixel shader
		uniform->light.color[3] = 0.0f;
		uniform->light.vector[3] = intensity;
	}
	else if ( dl->linear )
	{
		vec4_t ab;
		uniform->light.color[3] = 1.0f / Square( radius );
		VectorSubtract( dl->transformed2, dl->transformed, ab );
		ab[3] = 1.0f / DotProduct( ab, ab );
		Vector4Copy( ab, uniform->light.vector );
	}
	else
	{
		uniform->light.color[3] = 1.0f / Square( radius );
		// the per-pixel shader applies intensity and clamps the contribution
		// the same way legacy dynamic lights do
		uniform->light.vector[3] = intensity;
	}
}
#endif


uint32_t VK_PushUniform( const vkUniform_t *uniform ) {
	const uint32_t offset = vk.cmd->uniform_read_offset = PAD( vk.cmd->vertex_buffer_offset, (VkDeviceSize)vk.uniform_alignment );

	if ( offset + vk.uniform_item_size > vk.geometry_buffer_size )
		return ~0U;

	// push uniform
	Com_Memcpy( vk.cmd->vertex_buffer_ptr + offset, uniform, sizeof( *uniform ) );
	vk.cmd->vertex_buffer_offset = offset + vk.uniform_item_size;

	vk_reset_descriptor( VK_DESC_UNIFORM );
	vk_update_descriptor( VK_DESC_UNIFORM, vk.cmd->uniform_descriptor );
	vk_update_descriptor_offset( VK_DESC_UNIFORM, vk.cmd->uniform_read_offset );

	return offset;
}


/*
** VK_DisableGLFog
**
** Pushes the current uniform with the runtime glFog path disabled. The
** skybox uses the generic fixed-color shader but bypasses the stage iterator,
** so without this it would inherit the last world fog uniform.
*/
void VK_DisableGLFog( void ) {
	uniform.glFogParams[3] = -1.0f;
	VK_PushUniform( &uniform );
	s_glFogWasActive = qfalse;
	s_glFogStateValid = qtrue;
}


/*
** VK_ResetGLFogState
**
** Called on renderer init so the first stage batch uploads a known glFog
** state, even if the geometry buffer was recreated.
*/
void VK_ResetGLFogState( void ) {
	s_glFogWasActive = qfalse;
	s_glFogStateValid = qfalse;
	uniform.glFogParams[3] = -1.0f;
}


#ifdef USE_PMLIGHT
void VK_LightingPass( void )
{
	static uint32_t uniform_offset;
	static int fog_stage;
	uint32_t pipeline;
	const shaderStage_t *pStage;
	cullType_t cull;
	int abs_light;
	int stage, bundle;
	int poly;
	int stageEnv;
	vec4_t color;

	stage = R_GetDlightStage( tess.shader, &bundle );
	if ( stage < 0 )
		return;

	pStage = tess.xstages[ stage ];

	// we may need to update programs for fog transitions
	if ( tess.dlightUpdateParams ) {

		// fog parameters
		VK_SetFogParams( &uniform, &fog_stage );
		// light parameters
		VK_SetLightParams( &uniform, tess.light );

		uniform_offset = VK_PushUniform( &uniform );

		tess.dlightUpdateParams = qfalse;
	}

	if ( uniform_offset == ~0 )
		return; // no space left...

	cull = tess.shader->cullType;
	if ( backEnd.viewParms.portalView == PV_MIRROR ) {
		switch ( cull ) {
			case CT_FRONT_SIDED: cull = CT_BACK_SIDED; break;
			case CT_BACK_SIDED: cull = CT_FRONT_SIDED; break;
			default: break;
		}
	}

	abs_light = /* (pStage->stateBits & GLS_ATEST_BITS) && */ (cull == CT_TWO_SIDED) ? 1 : 0;
	poly = tess.shader->polygonOffset ? 1 : 0;
	stageEnv = ( pStage->tessFlags & TESS_ENV ) ? 1 : 0;

	if ( fog_stage )
		vk_update_descriptor( VK_DESC_FOG_DLIGHT, tr.fogImage->descriptor );

	if ( tess.light->flags & REF_DIRECTED_DLIGHT )
		pipeline = vk.dlight_dir_pipelines_x[cull][poly][fog_stage][abs_light];
	else if ( tess.light->linear )
		pipeline = vk.dlight1_pipelines_x[cull][poly][fog_stage][abs_light];
	else
		pipeline = vk.dlight_pipelines_x[cull][poly][fog_stage][abs_light];

	GL_SelectTexture( 0 );
	R_BindAnimatedImage( &pStage->bundle[ bundle ] );

#ifdef USE_VBO
	if ( tess.vboIndex == 0 )
#endif
	{
		R_ComputeTexCoords( bundle, &pStage->bundle[ bundle ] );
	}

	if ( tess.numSkinDraws > 0 ) {
		int i;

		if ( tess.light->flags & REF_DIRECTED_DLIGHT )
			pipeline = vk.dlight_dir_skin_pipelines_x[cull][poly][fog_stage][abs_light];
		else if ( tess.light->linear )
			pipeline = vk.dlight1_skin_pipelines_x[cull][poly][fog_stage][abs_light];
		else
			pipeline = vk.dlight_skin_pipelines_x[cull][poly][fog_stage][abs_light];

		color[0] = color[1] = color[2] = color[3] = 1.0f;
		vk_bind_pipeline( pipeline );
		vk_skin_set_stage_params( color, 0, stageEnv );
		vk_bind_index();
		for ( i = 0; i < tess.numSkinDraws; i++ ) {
			const vkSkinDraw_t *draw = &tess.skinDraws[i];

			vk_bind_skin_uniform( draw->bone_offset );
			vk_draw_skin_geometry( draw->num_indexes, draw->first_index, draw->first_vertex, tess.depthRange );
		}
		return;
	}

	if ( tess.numMd3GpuDraws > 0 ) {
		int i;

		if ( tess.light->flags & REF_DIRECTED_DLIGHT )
			pipeline = vk.dlight_dir_md3_pipelines_x[cull][poly][fog_stage][abs_light];
		else if ( tess.light->linear )
			pipeline = vk.dlight1_md3_pipelines_x[cull][poly][fog_stage][abs_light];
		else
			pipeline = vk.dlight_md3_pipelines_x[cull][poly][fog_stage][abs_light];

		color[0] = color[1] = color[2] = color[3] = 1.0f;
		vk_bind_pipeline( pipeline );
		vk_bind_skin_uniform( tess.md3GpuLightOffset );
		for ( i = 0; i < tess.numMd3GpuDraws; i++ ) {
			const vkMd3GpuDraw_t *draw = &tess.md3GpuDraws[i];

			vk_md3_set_stage_params( color, 0, draw->flags, draw->backlerp, stageEnv );
			if ( !vk_bind_md3_gpu_geometry( draw->new_offset, draw->old_offset, draw->st0_offset,
				draw->new_comp_offset, draw->old_comp_offset ) ) {
				continue;
			}
			vk_draw_md3_gpu_geometry( draw->num_indexes, draw->index_offset, tess.depthRange );
		}
		return;
	}

	if ( tess.numMd3Draws > 0 ) {
		int i;

		vk_bind_pipeline( pipeline );
		for ( i = 0; i < tess.numMd3Draws; i++ ) {
			const vkMd3Draw_t *draw = &tess.md3Draws[i];

			if ( !vk_bind_md3_lighting_geometry( draw->vertex_offset, draw->st0_offset, draw->normal_offset ) ) {
				continue;
			}
			vk_draw_md3_geometry( draw->num_indexes, draw->index_offset, tess.depthRange );
		}
		if ( tess.numVertexes > 0 && tess.numIndexes > 0 ) {
			vk_bind_index();
			vk_bind_lighting( stage, bundle );
			vk_draw_geometry( tess.depthRange, qtrue );
		}
		return;
	}

	vk_bind_pipeline( pipeline );
	vk_bind_index();
	vk_bind_lighting( stage, bundle );
	vk_draw_geometry( tess.depthRange, qtrue );
}
#endif // USE_PMLIGHT


void RB_StageIteratorGeneric( void )
{
#ifdef USE_VULKAN
	qboolean rebindIndex = qfalse;
#endif
	qboolean fogCollapse = qfalse;

#ifdef USE_VBO
	if ( tess.vboIndex != 0 ) {
		VBO_PrepareQueues();
		tess.vboStage = 0;
	} else
#endif
	RB_DeformTessGeometry();

	//
	// set "GL" fog
	//
	SetIteratorFog();

#ifdef USE_PMLIGHT
	if ( tess.dlightPass ) {
		VK_LightingPass();
		return;
	}
#endif

#ifdef USE_FOG_COLLAPSE
	fogCollapse = tess.fogNum && tess.shader->fogPass && tess.shader->fogCollapse &&
		!( ( tr.refdef.rdflags & RDF_SNOOPERVIEW ) || tess.shader->noFog || !r_wolffog->integer ) &&
		!( backEnd.refdef.rdflags & RDF_NOWORLDMODEL );
#endif

	// call shader function
	RB_IterateStagesGeneric( &tess, fogCollapse );

	// now do any dynamic lighting needed
#ifdef USE_LEGACY_DLIGHTS
#ifdef USE_PMLIGHT
	if ( r_dlightMode->integer == 0 )
#endif
	if ( tess.dlightBits && tess.shader->sort <= SS_OPAQUE && !(tess.shader->surfaceFlags & (SURF_NODLIGHT | SURF_SKY) ) ) {
		if ( !fogCollapse ) {
#ifdef USE_VULKAN
			rebindIndex = ProjectDlightTexture();
#else	
			ProjectDlightTexture();
#endif
		}
	}
#endif // USE_LEGACY_DLIGHTS

	// now do fog
	if ( tess.fogNum && tess.shader->fogPass && !fogCollapse ) {
#ifdef USE_VULKAN
		RB_FogPass( rebindIndex );
#else
		RB_FogPass();
#endif
	}
}

#else

/*
** RB_StageIteratorGeneric
*/
void RB_StageIteratorGeneric( void )
{
	shaderCommands_t *input;
	shader_t		*shader;

	RB_DeformTessGeometry();

	input = &tess;
	shader = input->shader;

	//
	// set face culling appropriately
	//
	GL_Cull( shader->cullType );

	// set polygon offset if necessary
	if ( shader->polygonOffset )
	{
		qglEnable( GL_POLYGON_OFFSET_FILL );
		qglPolygonOffset( r_offsetFactor->value, r_offsetUnits->value );
	}

	//
	// if there is only a single pass then we can enable color
	// and texture arrays before we compile, otherwise we need
	// to avoid compiling those arrays since they will change
	// during multipass rendering
	//
	if ( tess.numPasses > 1 )
	{
		setArraysOnce = qfalse;

		GL_ClientState( 1, CLS_NONE );
		GL_ClientState( 0, CLS_NONE );
	}
	else
	{
		// FIXME: we can't do that if going to lighting/fog later?
		setArraysOnce = qtrue;

		GL_ClientState( 0, CLS_COLOR_ARRAY | CLS_TEXCOORD_ARRAY );

		if ( tess.xstages[0] )
		{
			R_ComputeColors( 0, tess.svars.colors, tess.xstages[0] );
			qglColorPointer( 4, GL_UNSIGNED_BYTE, 0, tess.svars.colors[0].rgba );
			R_ComputeTexCoords( 0, &tess.xstages[0]->bundle[0] );
			qglTexCoordPointer( 2, GL_FLOAT, 0, tess.svars.texcoordPtr[0] );
			if ( shader->multitextureEnv )
			{
				GL_ClientState( 1, CLS_TEXCOORD_ARRAY );
				R_ComputeTexCoords( 1, &tess.xstages[0]->bundle[1] );
				qglTexCoordPointer( 2, GL_FLOAT, 0, tess.svars.texcoordPtr[1] );
			}
			else
			{
				GL_ClientState( 1, CLS_NONE );
			}
		}
	}

	qglVertexPointer( 3, GL_FLOAT, sizeof( input->xyz[0] ), input->xyz ); // padded for SIMD

	//
	// lock XYZ
	//
	if ( qglLockArraysEXT )
	{
		qglLockArraysEXT( 0, input->numVertexes );
	}

	//
	// call shader function
	//
	RB_IterateStagesGeneric( input );

	//
	// now do any dynamic lighting needed
	//
	if ( tess.dlightBits && tess.shader->sort <= SS_OPAQUE && !(tess.shader->surfaceFlags & (SURF_NODLIGHT | SURF_SKY) ) )
	{
		ProjectDlightTexture();
	}

	//
	// now do fog
	//
	if ( tess.fogNum && tess.shader->fogPass )
	{
		RB_FogPass();
	}

	//
	// unlock arrays
	//
	if ( qglUnlockArraysEXT )
	{
		qglUnlockArraysEXT();
	}

	GL_ClientState( 1, CLS_NONE );

	//
	// reset polygon offset
	//
	if ( shader->polygonOffset )
	{
		qglDisable( GL_POLYGON_OFFSET_FILL );
	}
}
#endif // !USE_VULKAN


/*
** RB_EndSurface
*/
void RB_EndSurface( void ) {
	shaderCommands_t *input;

	input = &tess;

	if ( input->numIndexes == 0
#ifdef USE_VULKAN
		&& input->numSkinDraws == 0 && input->numMd3Draws == 0 && input->numMd3GpuDraws == 0
#endif
		) {
		//VBO_UnBind();
		return;
	}

	if ( input->numIndexes > SHADER_MAX_INDEXES ) {
		ri.Error( ERR_DROP, "RB_EndSurface() - SHADER_MAX_INDEXES hit" );
	}

	if ( input->numVertexes > SHADER_MAX_VERTEXES ) {
		ri.Error( ERR_DROP, "RB_EndSurface() - SHADER_MAX_VERTEXES hit" );
	}

	if ( tess.shader == tr.shadowShader ) {
		RB_ShadowTessEnd();
		return;
	}

	// for debugging of sort order issues, stop rendering after a given sort value
	if ( r_debugSort->integer && r_debugSort->integer < tess.shader->sort && !backEnd.doneSurfaces ) {
#ifdef USE_VBO
		tess.vboIndex = 0; //VBO_UnBind();
#endif
		return;
	}

	//
	// update performance counters
	//
#ifdef USE_PMLIGHT
	if ( tess.dlightPass ) {
		backEnd.pc.c_lit_batches++;
		backEnd.pc.c_lit_vertices += tess.numVertexes;
		backEnd.pc.c_lit_indices += tess.numIndexes;
	} else
#endif
	{
		backEnd.pc.c_shaders++;
		backEnd.pc.c_vertexes += tess.numVertexes;
		backEnd.pc.c_indexes += tess.numIndexes;
	}
	backEnd.pc.c_totalIndexes += tess.numIndexes * tess.numPasses;

	//
	// call off to shader specific tess end function
	//
	tess.shader->optimalStageIteratorFunc();

	//
	// draw debugging stuff
	//
	if ( r_showtris->integer ) {
		DrawTris( input );
	}
	if ( r_shownormals->integer ) {
		DrawNormals( input );
	}

	// clear shader so we can tell we don't have any unclosed surfaces
	tess.numIndexes = 0;
	tess.numVertexes = 0;
#ifdef USE_VULKAN
	tess.numSkinDraws = 0;
	tess.numMd3Draws = 0;
	tess.numMd3GpuDraws = 0;
	tess.md3GpuLightOffset = 0;
	tess.md3GpuLightValid = qfalse;
#endif

#ifdef USE_VBO
	tess.vboIndex = 0;
	//VBO_ClearQueue();
#endif
}
