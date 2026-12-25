/*
===========================================================================

Wolfenstein: Enemy Territory GPL Source Code
Copyright (C) 1999-2010 id Software LLC, a ZeniMax Media company. 

This file is part of the Wolfenstein: Enemy Territory GPL Source Code (Wolf ET Source Code).  

Wolf ET Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Wolf ET Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Wolf ET Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Wolf: ET Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Wolf ET Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

// tr_light.c

#include "tr_local.h"

#define DLIGHT_AT_RADIUS        16
// at the edge of a dlight's influence, this amount of light will be added

#define DLIGHT_MINIMUM_RADIUS   16
// never calculate a range less than this to prevent huge light numbers


/*
===============
R_TransformDlights

Transforms the origins of an array of dlights.
Used by both the front end (for DlightBmodel) and
the back end (before doing the lighting calculation)
===============
*/
void R_TransformDlights( int count, dlight_t *dl, orientationr_t *or) {
	int		i;
	vec3_t	temp, temp2;

	for ( i = 0 ; i < count ; i++, dl++ ) {
		if ( dl->flags & REF_DIRECTED_DLIGHT ) {
			// directional lights have no position: rotate the direction into
			// the same space as the surface normals
			dl->transformed[0] = DotProduct( dl->origin, or->axis[0] );
			dl->transformed[1] = DotProduct( dl->origin, or->axis[1] );
			dl->transformed[2] = DotProduct( dl->origin, or->axis[2] );
			continue;
		}

		VectorSubtract( dl->origin, or->origin, temp );
		dl->transformed[0] = DotProduct( temp, or->axis[0] );
		dl->transformed[1] = DotProduct( temp, or->axis[1] );
		dl->transformed[2] = DotProduct( temp, or->axis[2] );
		if ( dl->linear ) {
			VectorSubtract( dl->origin2, or->origin, temp2 );
			dl->transformed2[0] = DotProduct( temp2, or->axis[0] );
			dl->transformed2[1] = DotProduct( temp2, or->axis[1] );
			dl->transformed2[2] = DotProduct( temp2, or->axis[2] );
		}
	}
}


#ifdef USE_LEGACY_DLIGHTS
/*
=============
R_DlightBmodel

Determine which dynamic lights may effect this bmodel
=============
*/
void R_DlightBmodel( bmodel_t *bmodel ) {
	int i, j;
	const dlight_t	*dl;
	int mask;
	msurface_t  *surf;

	// transform all the lights
	R_TransformDlights( tr.refdef.num_dlights, tr.refdef.dlights, &tr.orientation );

	mask = 0;
	for ( i = 0; i < tr.refdef.num_dlights; i++ ) {
		dl = &tr.refdef.dlights[i];

		// ydnar: parallel dlights affect all entities
		if ( !( dl->flags & REF_DIRECTED_DLIGHT ) ) {
			// see if the point is close enough to the bounds to matter
			for ( j = 0 ; j < 3 ; j++ ) {
				if ( dl->transformed[j] - bmodel->bounds[1][j] > dl->radius ) {
					break;
				}
				if ( bmodel->bounds[0][j] - dl->transformed[j] > dl->radius ) {
					break;
				}
			}
			if ( j < 3 ) {
				continue;
			}
		}

		// we need to check this light
		mask |= 1 << i;
	}

	// RF, this is why some dlights wouldn't light up bmodels

	//tr.currentEntity->needDlights = (mask != 0);

	// (SA) isn't this dangerous to do to an enumerated type? (setting it to an int)
	//		meaning, shouldn't ->needDlights be changed to an int rather than a qbool?

	tr.currentEntity->needDlights = (mask != 0) ? 1 : 0;

	// set the dlight bits in all the surfaces
	for ( i = 0 ; i < bmodel->numSurfaces ; i++ ) {
		surf = bmodel->firstSurface + i;

		if ( *surf->data == SF_FACE ) {
			((srfSurfaceFace_t *)surf->data)->dlightBits = mask;
		} else if ( *surf->data == SF_GRID ) {
			((srfGridMesh_t *)surf->data)->dlightBits = mask;
		} else if ( *surf->data == SF_TRIANGLES ) {
			((srfTriangles_t *)surf->data)->dlightBits = mask;
//			((srfTriangles2_t *)surf->data)->dlightBits = mask;
		} else if ( *surf->data == SF_FOLIAGE ) {   // ydnar
			((srfFoliage_t *)surf->data)->dlightBits = mask;
		}
	}
}
#endif // USE_LEGACY_DLIGHTS


/*
=============================================================================

LIGHT SAMPLING

=============================================================================
*/

extern cvar_t  *r_ambientScale;
extern cvar_t  *r_directedScale;
extern cvar_t  *r_debugLight;

/*
=================
R_SetupEntityLightingGrid

=================
*/
static void R_SetupEntityLightingGrid( trRefEntity_t *ent ) {
	vec3_t lightOrigin;
	int pos[3];
	int i, j;
	byte    *gridData;
	float frac[3];
	int gridStep[3];
	vec3_t direction;
	float totalFactor;

	if ( ent->e.renderfx & RF_LIGHTING_ORIGIN ) {
		// seperate lightOrigins are needed so an object that is
		// sinking into the ground can still be lit, and so
		// multi-part models can be lit identically
		VectorCopy( ent->e.lightingOrigin, lightOrigin );
	} else {
		VectorCopy( ent->e.origin, lightOrigin );
	}

	VectorSubtract( lightOrigin, tr.world->lightGridOrigin, lightOrigin );
	for ( i = 0 ; i < 3 ; i++ ) {
		float v;

		v = lightOrigin[i] * tr.world->lightGridInverseSize[i];
		pos[i] = floor( v );
		frac[i] = v - pos[i];
		if ( pos[i] < 0 ) {
			pos[i] = 0;
		} else if ( pos[i] > tr.world->lightGridBounds[i] - 1 ) {
			pos[i] = tr.world->lightGridBounds[i] - 1;
		}
	}

	VectorClear( ent->ambientLight );
	VectorClear( ent->directedLight );
	VectorClear( direction );

	assert( tr.world->lightGridData ); // bk010103 - NULL with -nolight maps

	// trilerp the light value
	gridStep[0] = 8;
	gridStep[1] = 8 * tr.world->lightGridBounds[0];
	gridStep[2] = 8 * tr.world->lightGridBounds[0] * tr.world->lightGridBounds[1];
	gridData = tr.world->lightGridData + pos[0] * gridStep[0]
			   + pos[1] * gridStep[1] + pos[2] * gridStep[2];

	totalFactor = 0;
	for ( i = 0 ; i < 8 ; i++ ) {
		float factor;
		byte    *data;
		int lat, lng;
		vec3_t normal;

		factor = 1.0;
		data = gridData;
		for ( j = 0 ; j < 3 ; j++ ) {
			if ( i & ( 1 << j ) ) {
				if ( pos[j] + 1 > tr.world->lightGridBounds[j] - 1 ) {
					break; // ignore values outside lightgrid
				}
				factor *= frac[j];
				data += gridStep[j];
			} else {
				factor *= ( 1.0f - frac[j] );
			}
		}

		if ( j != 3 ) {
			continue;
		}

		if ( !( data[0] + data[1] + data[2] ) ) {
			continue;   // ignore samples in walls
		}
		totalFactor += factor;

		ent->ambientLight[0] += factor * data[0];
		ent->ambientLight[1] += factor * data[1];
		ent->ambientLight[2] += factor * data[2];

		ent->directedLight[0] += factor * data[3];
		ent->directedLight[1] += factor * data[4];
		ent->directedLight[2] += factor * data[5];

		lat = data[7];
		lng = data[6];
		lat *= ( FUNCTABLE_SIZE / 256 );
		lng *= ( FUNCTABLE_SIZE / 256 );

		// decode X as cos( lat ) * sin( long )
		// decode Y as sin( lat ) * sin( long )
		// decode Z as cos( long )

		normal[0] = tr.sinTable[( lat + ( FUNCTABLE_SIZE / 4 ) ) & FUNCTABLE_MASK] * tr.sinTable[lng];
		normal[1] = tr.sinTable[lat] * tr.sinTable[lng];
		normal[2] = tr.sinTable[( lng + ( FUNCTABLE_SIZE / 4 ) ) & FUNCTABLE_MASK];

		VectorMA( direction, factor, normal, direction );

		// ydnar: test code
		//%	if( strstr( tr.models[ ent->e.hModel ]->name, ".mdm" ) && i == 0 )
		//%		ri.Printf( PRINT_ALL, "lat: %3d lng: %3d dir: %2.3f %2.3f %2.3f\n",
		//%			data[ 7 ], data[ 8 ], normal[ 0 ], normal[ 1 ], normal[ 2 ] );
	}

	if ( totalFactor > 0 && totalFactor < 0.99 ) {
		totalFactor = 1.0f / totalFactor;
		VectorScale( ent->ambientLight, totalFactor, ent->ambientLight );
		VectorScale( ent->directedLight, totalFactor, ent->directedLight );
	}

	VectorScale( ent->ambientLight, r_ambientScale->value, ent->ambientLight );
	VectorScale( ent->directedLight, r_directedScale->value, ent->directedLight );

//----(SA)	added
	// cheats?  check for single player?
	if ( tr.lightGridMulDirected ) {
		VectorScale( ent->directedLight, tr.lightGridMulDirected, ent->directedLight );
	}
	if ( tr.lightGridMulAmbient ) {
		VectorScale( ent->ambientLight, tr.lightGridMulAmbient, ent->ambientLight );
	}
//----(SA)	end

	VectorNormalize2( direction, ent->lightDir );

	// ydnar: debug hack
	//%	VectorSubtract( vec3_origin, direction, ent->lightDir );
}


/*
===============
LogLight
===============
*/
static void LogLight( const trRefEntity_t *ent ) {
	int max1, max2;

	if ( !( ent->e.renderfx & RF_FIRST_PERSON ) ) {
		return;
	}

	max1 = ent->ambientLight[0];
	if ( ent->ambientLight[1] > max1 ) {
		max1 = ent->ambientLight[1];
	} else if ( ent->ambientLight[2] > max1 ) {
		max1 = ent->ambientLight[2];
	}

	max2 = ent->directedLight[0];
	if ( ent->directedLight[1] > max2 ) {
		max2 = ent->directedLight[1];
	} else if ( ent->directedLight[2] > max2 ) {
		max2 = ent->directedLight[2];
	}

	ri.Printf( PRINT_ALL, "amb:%i  dir:%i\n", max1, max2 );
}

/*
=================
R_AddPmlightShadowDir

Adds one pmlight-shaded dlight to the stencil shadow direction vector.
Returns qtrue if the light contributed.
=================
*/
#ifdef USE_PMLIGHT
static qboolean R_AddPmlightShadowDir( vec3_t shadowLightDir, const dlight_t *dl, const vec3_t lightOrigin ) {
	vec3_t	dir, lightColor;
	float	d, power, radius;

	if ( dl->shader || ( dl->flags & REF_JUNIOR_DLIGHT ) ) {
		return qfalse;
	}

	R_GetDlightColor( dl, lightColor );
	radius = R_GetDlightRadius( dl );

	if ( dl->flags & REF_DIRECTED_DLIGHT ) {
		VectorCopy( dl->origin, dir );
		power = R_GetDlightIntensity( dl );
	} else if ( dl->linear ) {
		vec3_t ab;
		float t;

		VectorSubtract( dl->origin2, dl->origin, ab );
		t = DotProduct( ab, ab );
		if ( t <= 0.0f ) {
			return qfalse;
		}
		VectorSubtract( lightOrigin, dl->origin, dir );
		t = DotProduct( dir, ab ) / t;
		if ( t < 0.0f ) {
			t = 0.0f;
		} else if ( t > 1.0f ) {
			t = 1.0f;
		}
		VectorMA( dl->origin, t, ab, dir );
		VectorSubtract( dir, lightOrigin, dir );
		d = VectorNormalize( dir );
		power = 1.0f - ( d * d ) / ( radius * radius );
		if ( power <= 0.0f ) {
			return qfalse;
		}
		power *= R_GetDlightIntensity( dl );
	} else {
		VectorSubtract( dl->origin, lightOrigin, dir );
		d = VectorNormalize( dir );
		power = 1.0f - ( d * d ) / ( radius * radius );
		if ( power <= 0.0f ) {
			return qfalse;
		}
		power *= R_GetDlightIntensity( dl );
	}

	// keep the weighting comparable to the 0-255 entity directedLight scale
	power *= LUMA( lightColor[0], lightColor[1], lightColor[2] ) * 255.0f;
	if ( power <= 0.0f ) {
		return qfalse;
	}

	VectorMA( shadowLightDir, power, dir, shadowLightDir );
	return qtrue;
}
#endif // USE_PMLIGHT


/*
=================
R_SetupEntityLighting

Calculates all the lighting values that will be used
by the Calc_* functions
=================
*/
void R_SetupEntityLighting( const trRefdef_t *refdef, trRefEntity_t *ent, qboolean skipDlights ) {
	int				i;
	const dlight_t		*dl;
	vec3_t			dir;
	float			d, power;
	vec3_t			lightDir;
	vec3_t			lightOrigin;
	vec3_t			lightValue;
	byte            *entityLight;
#ifdef USE_PMLIGHT
	vec3_t			shadowLightDir;
#endif

	// lighting calculations
	if ( ent->lightingCalculated ) {
		return;
	}
	ent->lightingCalculated = qtrue;
#ifdef USE_PMLIGHT
	ent->shadowLightDirValid = qfalse;
#endif

	//
	// trace a sample point down to find ambient light
	//
	if ( ent->e.renderfx & RF_LIGHTING_ORIGIN ) {
		// separate lightOrigins are needed so an object that is
		// sinking into the ground can still be lit, and so
		// multi-part models can be lit identically
		VectorCopy( ent->e.lightingOrigin, lightOrigin );
	} else {
		VectorCopy( ent->e.origin, lightOrigin );
	}

	// if NOWORLDMODEL, only use dynamic lights (menu system, etc)
	if ( tr.world && tr.world->lightGridData &&
		 ( !( refdef->rdflags & RDF_NOWORLDMODEL ) ||
		   ( ( refdef->rdflags & RDF_NOWORLDMODEL ) && ( ent->e.renderfx & RF_LIGHTING_ORIGIN ) ) ) ) {
		R_SetupEntityLightingGrid( ent );
	} else
	{
		//%	ent->ambientLight[0] = ent->ambientLight[1] = ent->ambientLight[2] = tr.identityLight * 150;
		//%	ent->directedLight[0] = ent->directedLight[1] = ent->directedLight[2] = tr.identityLight * 150;
		//%	VectorCopy( tr.sunDirection, ent->lightDir );
		ent->ambientLight[ 0 ] = tr.identityLight * 64;
		ent->ambientLight[ 1 ] = tr.identityLight * 64;
		ent->ambientLight[ 2 ] = tr.identityLight * 96;
		ent->directedLight[ 0 ] = tr.identityLight * 255;
		ent->directedLight[ 1 ] = tr.identityLight * 232;
		ent->directedLight[ 2 ] = tr.identityLight * 224;
		VectorSet( ent->lightDir, -1, 1, 1.25 );
		VectorNormalize( ent->lightDir );
	}

	if ( ent->e.hilightIntensity ) {
		// level of intensity was set because the item was looked at
		ent->ambientLight[0] += tr.identityLight * 128 * ent->e.hilightIntensity;
		ent->ambientLight[1] += tr.identityLight * 128 * ent->e.hilightIntensity;
		ent->ambientLight[2] += tr.identityLight * 128 * ent->e.hilightIntensity;
	} else if ( ent->e.renderfx & RF_MINLIGHT ) {
		// give everything a minimum light add
		ent->ambientLight[0] += tr.identityLight * 32;
		ent->ambientLight[1] += tr.identityLight * 32;
		ent->ambientLight[2] += tr.identityLight * 32;
	}


	if ( ent->e.entityNum < MAX_CLIENTS && ( refdef->rdflags & RDF_SNOOPERVIEW ) ) {
		VectorSet( ent->ambientLight, 245, 245, 245 );    // allow a little room for flicker from directed light
	}


	//
	// modify the light by dynamic lights
	//
	d = VectorLength( ent->directedLight );
	VectorScale( ent->lightDir, d, lightDir );
#ifdef USE_PMLIGHT
	{
		qboolean pmlightBsp = skipDlights;
		qboolean pmlightModel = ( R_GetDlightMode() == 2 && !skipDlights );

		for ( i = 0 ; i < refdef->num_dlights ; i++ ) {
			dl = &refdef->dlights[i];

			if ( dl->shader ) { //----(SA)	if the dlight has a diff shader specified, you don't know what it does, so don't let it affect entities lighting
				continue;
			}

			// junior lights are entity-lighting only in all modes
			if ( !( dl->flags & REF_JUNIOR_DLIGHT ) ) {
				if ( pmlightBsp ) {
					continue;
				}
				if ( pmlightModel && !( dl->flags & REF_DIRECTED_DLIGHT ) ) {
					continue; // ball/linear are applied per-pixel on mode 2 models
				}
			}

			// directional dlight, origin is a directional normal
			if ( dl->flags & REF_DIRECTED_DLIGHT ) {
				power = dl->intensity * 255.0f;
				VectorCopy( dl->origin, dir );
			}
			// ball dlight
			else
			{
				VectorSubtract( dl->origin, lightOrigin, dir );
				d = dl->radius - VectorNormalize( dir );
				if ( d <= 0.0f ) {
					power = 0;
				} else {
					power = dl->intensity * d;
				}
			}

			VectorMA( ent->directedLight, power, dl->color, ent->directedLight );
			VectorMA( lightDir, power, dir, lightDir );
		}

		// build a shadow direction from the per-pixel dlights. directed
		// lights on mode 2 models are already included in lightDir above.
		if ( ( pmlightBsp || pmlightModel ) && r_shadows->integer == 2 ) {
			VectorCopy( lightDir, shadowLightDir );
			for ( i = 0 ; i < refdef->num_dlights ; i++ ) {
				dl = &refdef->dlights[i];
				if ( pmlightModel && ( dl->flags & REF_DIRECTED_DLIGHT ) ) {
					continue;
				}
				if ( R_AddPmlightShadowDir( shadowLightDir, dl, lightOrigin ) ) {
					ent->shadowLightDirValid = qtrue;
				}
			}
		}
	}
#else
	for ( i = 0 ; i < refdef->num_dlights ; i++ ) {
		dl = &refdef->dlights[i];

		if ( dl->shader ) { //----(SA)	if the dlight has a diff shader specified, you don't know what it does, so don't let it affect entities lighting
			continue;
		}

		// directional dlight, origin is a directional normal
		if ( dl->flags & REF_DIRECTED_DLIGHT ) {
			power = dl->intensity * 255.0f;
			VectorCopy( dl->origin, dir );
		}
		// ball dlight
		else
		{
			VectorSubtract( dl->origin, lightOrigin, dir );
			d = dl->radius - VectorNormalize( dir );
			if ( d <= 0.0f ) {
				power = 0;
			} else {
				power = dl->intensity * d;
			}
		}

		VectorMA( ent->directedLight, power, dl->color, ent->directedLight );
		VectorMA( lightDir, power, dir, lightDir );
	}
#endif

	// clamp ambient
	for ( i = 0 ; i < 3 ; i++ ) {
		if ( ent->ambientLight[i] > tr.identityLightByte ) {
			ent->ambientLight[i] = tr.identityLightByte;
		}
	}

	if ( r_debugLight->integer ) {
		LogLight( ent );
	}

	// ydnar: test code
	//%	VectorClear( ent->ambientLight );

	// save out the byte packet version
	( (byte *)&ent->ambientLightInt )[0] = Q_ftol( ent->ambientLight[0] );
	( (byte *)&ent->ambientLightInt )[1] = Q_ftol( ent->ambientLight[1] );
	( (byte *)&ent->ambientLightInt )[2] = Q_ftol( ent->ambientLight[2] );
	( (byte *)&ent->ambientLightInt )[3] = 0xff;

	// ydnar: save out the light table
	d = 0.0f;
	entityLight = (byte*) ent->entityLightInt;
	power = 1.0f / ( ENTITY_LIGHT_STEPS - 1 );
	for ( i = 0; i < ENTITY_LIGHT_STEPS; i++ )
	{
		VectorMA( ent->ambientLight, d, ent->directedLight, lightValue );
		entityLight[ 0 ] = lightValue[ 0 ] > 255.0f ? 255 : Q_ftol( lightValue[ 0 ] );
		entityLight[ 1 ] = lightValue[ 1 ] > 255.0f ? 255 : Q_ftol( lightValue[ 1 ] );
		entityLight[ 2 ] = lightValue[ 2 ] > 255.0f ? 255 : Q_ftol( lightValue[ 2 ] );
		entityLight[ 3 ] = 0xFF;

		d += power;
		entityLight += 4;
	}

	// ydnar: test code
	//%	VectorSet( lightDir, 0, 0, 1 );

	// transform the direction to local space
	VectorNormalize( lightDir );
	ent->lightDir[0] = DotProduct( lightDir, ent->e.axis[0] );
	ent->lightDir[1] = DotProduct( lightDir, ent->e.axis[1] );
	ent->lightDir[2] = DotProduct( lightDir, ent->e.axis[2] );

	// ydnar: renormalize if necessary
	if ( ent->e.nonNormalizedAxes ) {
		VectorNormalize( ent->lightDir );
	}

#ifdef USE_PMLIGHT
	if ( r_shadows->integer == 2 && ent->shadowLightDirValid ) {
		VectorNormalize( shadowLightDir );
		ent->shadowLightDir[0] = DotProduct( shadowLightDir, ent->e.axis[0] );
		ent->shadowLightDir[1] = DotProduct( shadowLightDir, ent->e.axis[1] );
		ent->shadowLightDir[2] = DotProduct( shadowLightDir, ent->e.axis[2] );
	}
#endif

	// ydnar: test code
	//%	if( strstr( tr.models[ ent->e.hModel ]->name, ".mdm" ) )
	//%		ri.Printf( PRINT_ALL, "vec: %f %f %f   localvec: %f %f %f\n",
	//%			lightDir[ 0 ], lightDir[ 1 ], lightDir[ 2 ],
	//%			ent->lightDir[ 0 ], ent->lightDir[ 1 ], ent->lightDir[ 2 ] );
}


/*
=================
R_LightForPoint
=================
*/
int R_LightForPoint( vec3_t point, vec3_t ambientLight, vec3_t directedLight, vec3_t lightDir ) {
	trRefEntity_t ent;

	// bk010103 - this segfaults with -nolight maps
	if ( tr.world->lightGridData == NULL ) {
		return qfalse;
	}

	Com_Memset( &ent, 0, sizeof( ent ) );
	VectorCopy( point, ent.e.origin );
	R_SetupEntityLightingGrid( &ent );
	VectorCopy( ent.ambientLight, ambientLight );
	VectorCopy( ent.directedLight, directedLight );
	VectorCopy( ent.lightDir, lightDir );

	return qtrue;
}

#ifdef USE_PMLIGHT
/*
=============
R_GetDlightRadius / R_GetDlightIntensity / R_GetDlightColor

Return the pmlight-scaled values without baking them into dlight_t, so
r_dlightMode 1 can keep the original values for entity lighting.
=============
*/
float R_GetDlightRadius( const dlight_t *dl )
{
	return dl->radius * r_dlightScale->value;
}

float R_GetDlightIntensity( const dlight_t *dl )
{
	float intensity = dl->intensity;

	if ( dl->linear ) {
		// linear lights encode their strength in the radius and historically
		// used r_dlightScale for intensity instead of radius
		intensity *= r_dlightScale->value;
	} else if ( !( dl->flags & REF_DIRECTED_DLIGHT ) && r_dlightMaxIntensity->value > 0.0f && intensity > r_dlightMaxIntensity->value ) {
		// directed lights keep their full intensity so the style/flicker
		// amplitude matches r_dlightMode 0
		intensity = r_dlightMaxIntensity->value;
	}

	return intensity;
}

void R_GetDlightColor( const dlight_t *dl, vec3_t color )
{
	VectorScale( dl->color, r_dlightIntensity->value, color );
}
#endif // USE_PMLIGHT


/*
=============
R_GetDlightMode

Get the dynamic lighing method used

Return 0 for legacy vertex lighting
       1 for per pixel lighting
	   2 for per pixel lighting also affecting MD3 models
=============
*/

int R_GetDlightMode( void )
{
#ifdef USE_PMLIGHT
	if (!qglGenProgramsARB) {
		return 0;
	} else {
		return r_dlightMode->integer;
	}
#else
	return 0;
#endif
}

