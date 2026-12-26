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

#include "tr_local.h"
#include "vk.h"

#ifdef USE_VBO

/*

General concept of this VBO implementation is to store all possible static data
(vertexes,colors,tex.coords[0..1],normals) in device-local memory
and accessing it via indexes ONLY.

Static data in current meaning is a world surfaces whose shader data
can be evaluated at map load time.

Every static surface gets unique item index which will be added to queue
instead of tesselation like for regular surfaces. Using items queue also
eleminates run-time tesselation limits.

When it is time to render - we sort queued items to get longest possible
index sequence run to check if it is long enough i.e. worth issuing a draw call.
So long device-local index runs are rendered via multiple draw calls,
all remaining short index sequences are grouped together into single
host-visible index buffer which is finally rendered via single draw call.

*/

#define MAX_VBO_STAGES MAX_SHADER_STAGES

#define MIN_IBO_RUN 320

//[ibo]: [index0][index1][index2]
//[vbo]: [index0][vertex0...][index1][vertex1...][index2][vertex2...]

typedef struct vbo_item_s {
	int			index_offset;  // device-local, relative to current shader
	int			soft_offset;   // host-visible, absolute
	int			num_indexes;
	int			num_vertexes;
	int			instance_offset; // index into the static foliage instance table, -1 if not instanced
	int			num_instances;
} vbo_item_t;

typedef struct ibo_item_s {
	int offset;
	int length;
} ibo_item_t;

typedef struct vbo_s {
	byte *vbo_buffer;
	int vbo_offset;
	int vbo_size;

	byte *ibo_buffer;
	int ibo_offset;
	int ibo_size;

	uint32_t soft_buffer_indexes;
	uint32_t soft_buffer_offset;

	ibo_item_t *ibo_items;
	int ibo_items_count;

	vbo_item_t *items;
	int items_count;

	int *items_queue;
	int items_queue_count;

} vbo_t;

static vbo_t world_vbo;

void VBO_Cleanup( void );

qboolean VBO_IsInstancedItem( int itemIndex )
{
	if ( itemIndex <= 0 || itemIndex > world_vbo.items_count || world_vbo.items == NULL )
		return qfalse;

	return world_vbo.items[itemIndex].instance_offset >= 0 ? qtrue : qfalse;
}


/*
=============
canInstanceFoliage

Foliage surfaces that can be drawn with instanced rendering: the
instance color transforms into a single uniform color per instance and the
texture coordinates do not depend on the translated vertex position.
=============
*/
static qboolean canInstanceFoliage( const srfFoliage_t *foliage, const shader_t *shader )
{
	const shaderStage_t *stage;
	int b;

	if ( foliage->numInstances <= 0 || foliage->numVerts <= 0 || foliage->numIndexes <= 0 )
		return qfalse;

	if ( foliage->numVerts > SHADER_MAX_VERTEXES || foliage->numIndexes > SHADER_MAX_INDEXES )
		return qfalse;

	// per-stage instance colors are stored in one instance record (one stage)
	if ( shader->numUnfoggedPasses != 1 )
		return qfalse;

	stage = shader->stages[0];
	if ( stage == NULL || !stage->active || stage->depthFragment )
		return qfalse;

	for ( b = 0; b < NUM_TEXTURE_BUNDLES; b++ ) {
		switch ( stage->bundle[b].rgbGen ) {
			case CGEN_BAD:
			case CGEN_IDENTITY_LIGHTING:
			case CGEN_IDENTITY:
			case CGEN_ENTITY:
			case CGEN_ONE_MINUS_ENTITY:
			case CGEN_EXACT_VERTEX:
			case CGEN_VERTEX:
			case CGEN_ONE_MINUS_VERTEX:
			case CGEN_CONST:
				break;
			default:
				return qfalse; // per-vertex lighting, waveform, fog
		}

		switch ( stage->bundle[b].alphaGen ) {
			case AGEN_IDENTITY:
			case AGEN_SKIP:
			case AGEN_ENTITY:
			case AGEN_ONE_MINUS_ENTITY:
			case AGEN_VERTEX:
			case AGEN_ONE_MINUS_VERTEX:
			case AGEN_CONST:
				break;
			default:
				return qfalse;
		}

		switch ( stage->bundle[b].tcGen ) {
			case TCGEN_BAD:
			case TCGEN_IDENTITY:
			case TCGEN_LIGHTMAP:
			case TCGEN_TEXTURE:
				break;
			default:
				return qfalse; // TCGEN_VECTOR depends on the instance origin
		}
	}

	return qtrue;
}


/*
=============
initFoliagePipelines

Creates the foliage variants of the stage pipelines. They use the same
render state and fragment shader as the normal stage pipelines, but take
the per-instance origin and color from the instance buffer.
=============
*/
static void initFoliagePipelines( shader_t *shader )
{
	shaderStage_t *stage = shader->stages[0];
	Vk_Pipeline_Def def;

	if ( stage == NULL || stage->vk_foliage_pipeline[0] != ~0U )
		return;

	vk_get_pipeline_def( stage->vk_pipeline[0], &def );
	def.foliage = qtrue;
	stage->vk_foliage_pipeline[0] = vk_find_pipeline_ext( 0, &def, qtrue );

	vk_get_pipeline_def( stage->vk_mirror_pipeline[0], &def );
	def.foliage = qtrue;
	stage->vk_foliage_mirror_pipeline[0] = vk_find_pipeline_ext( 0, &def, qfalse );

	if ( shader->fogCollapse ) {
		vk_get_pipeline_def( stage->vk_pipeline[1], &def );
		def.foliage = qtrue;
		stage->vk_foliage_pipeline[1] = vk_find_pipeline_ext( 0, &def, qfalse );

		vk_get_pipeline_def( stage->vk_mirror_pipeline[1], &def );
		def.foliage = qtrue;
		stage->vk_foliage_mirror_pipeline[1] = vk_find_pipeline_ext( 0, &def, qfalse );
	}
}

static qboolean isStaticRGBgen( colorGen_t cgen )
{
	switch ( cgen )
	{
		case CGEN_BAD:
		case CGEN_IDENTITY_LIGHTING:	// tr.identityLight
		case CGEN_IDENTITY:				// always (1,1,1,1)
		case CGEN_ENTITY:				// grabbed from entity's modulate field
		case CGEN_ONE_MINUS_ENTITY:		// grabbed from 1 - entity.modulate
		case CGEN_EXACT_VERTEX:			// tess.vertexColors
		case CGEN_VERTEX:				// tess.vertexColors * tr.identityLight
		case CGEN_ONE_MINUS_VERTEX:
		// case CGEN_WAVEFORM:			// programmatically generated
		case CGEN_LIGHTING_DIFFUSE:
		//case CGEN_FOG:				// standard fog
		case CGEN_CONST:				// fixed color
			return qtrue;
		default:
			return qfalse;
	}
}


static qboolean isStaticTCgen( const shaderStage_t *stage, int bundle )
{
	switch ( stage->bundle[bundle].tcGen )
	{
		case TCGEN_BAD:
		case TCGEN_IDENTITY:	// clear to 0,0
		case TCGEN_LIGHTMAP:
		case TCGEN_TEXTURE:
		//case TCGEN_ENVIRONMENT_MAPPED_FP:
		//case TCGEN_FIRERISEENV_MAPPED:
		//case TCGEN_FOG:
		case TCGEN_VECTOR:		// S and T from world coordinates
			return qtrue;
		case TCGEN_ENVIRONMENT_MAPPED:
			if ( bundle == 0 && (stage->tessFlags & TESS_ENV) )
				return qtrue;
			else
				return qfalse;
		default:
			return qfalse;
	}
}


static qboolean isStaticTCmod( const textureBundle_t *bundle )
{
	int i;

	for ( i = 0; i < bundle->numTexMods; i++ ) {
		switch ( bundle->texMods[i].type ) {
			case TMOD_NONE:
			case TMOD_SCALE:
			case TMOD_TRANSFORM:
			case TMOD_SWAP:
				break;
			default:
				return qfalse;
		}
	}

	return qtrue;
}


static qboolean isStaticAgen( alphaGen_t agen )
{
	switch ( agen )
	{
		case AGEN_IDENTITY:
		case AGEN_SKIP:
		case AGEN_ENTITY:
		case AGEN_ONE_MINUS_ENTITY:
		//case AGEN_NORMALZFADE:
		case AGEN_VERTEX:
		case AGEN_ONE_MINUS_VERTEX:
		//case AGEN_LIGHTING_SPECULAR:
		//case AGEN_WAVEFORM:
		//case AGEN_PORTAL:
		case AGEN_CONST:
			return qtrue;
		default:
			return qfalse;
	}
}


/*
=============
isStaticShader

Decide if we can put surface in static vbo
=============
*/
static qboolean isStaticShader( shader_t *shader )
{
	const shaderStage_t* stage;
	int i, b, svarsSize;

	if ( shader->isStaticShader )
		return qtrue;

	if ( shader->isSky || shader->remappedShader )
		return qfalse;

	if ( shader->numDeforms || shader->numUnfoggedPasses > MAX_VBO_STAGES )
		return qfalse;

	svarsSize = 0;

	for ( i = 0; i < shader->numUnfoggedPasses; i++ )
	{
		stage = shader->stages[ i ];
		if ( !stage || !stage->active )
			break;
		if ( stage->depthFragment )
			return qfalse;
		for ( b = 0; b < NUM_TEXTURE_BUNDLES; b++ ) {
			if ( !isStaticTCmod( &stage->bundle[b] ) )
				return qfalse;
			if ( !isStaticTCgen( stage, b ) )
				return qfalse;
			if ( stage->bundle[b].adjustColorsForFog != ACFF_NONE )
				return qfalse;
			if ( !isStaticRGBgen( stage->bundle[b].rgbGen ) )
				return qfalse;
			if ( !isStaticAgen( stage->bundle[b].alphaGen ) )
				return qfalse;
		}
		if ( stage->tessFlags & TESS_RGBA0 )
			svarsSize += sizeof( color4ub_t );
		if ( stage->tessFlags & TESS_RGBA1 )
			svarsSize += sizeof( color4ub_t );
		if ( stage->tessFlags & TESS_RGBA2 )
			svarsSize += sizeof( color4ub_t );
		if ( stage->tessFlags & TESS_ST0 )
			svarsSize += sizeof( vec2_t );
		if ( stage->tessFlags & TESS_ST1 )
			svarsSize += sizeof( vec2_t );
		if ( stage->tessFlags & TESS_ST2 )
			svarsSize += sizeof( vec2_t );
	}

	if ( i == 0 )
		return qfalse;

	shader->isStaticShader = qtrue;

	// TODO: alloc separate structure?
	shader->svarsSize = svarsSize;
	shader->iboOffset = -1;
	shader->vboOffset = -1;
	shader->curIndexes = 0;
	shader->curVertexes = 0;
	shader->numIndexes = 0;
	shader->numVertexes = 0;

	return qtrue;
}


static void VBO_AddGeometry( vbo_t *vbo, vbo_item_t *vi, shaderCommands_t *input )
{
	uint32_t size, offs;
	uint32_t offs_st[NUM_TEXTURE_BUNDLES];
	uint32_t offs_cl[NUM_TEXTURE_BUNDLES];
	int i;

	offs_st[0] = offs_st[1] = offs_st[2] = 0;
	offs_cl[0] = offs_cl[1] = offs_cl[2] = 0;

	if ( input->shader->iboOffset == -1 || input->shader->vboOffset == -1 ) {

		// allocate indexes
		input->shader->iboOffset = vbo->vbo_offset;
		vbo->vbo_offset += input->shader->numIndexes * sizeof( input->indexes[0] );

		// allocate xyz + normals + svars
		input->shader->vboOffset = vbo->vbo_offset;
		vbo->vbo_offset += input->shader->numVertexes * ( sizeof( input->xyz[0] ) + sizeof( input->normal[0] ) + input->shader->svarsSize );

		// go to normals offset
		input->shader->normalOffset = input->shader->vboOffset + input->shader->numVertexes * sizeof( input->xyz[0] );

		// go to first color offset
		offs = input->shader->normalOffset + input->shader->numVertexes * sizeof( input->normal[0] );

		for ( i = 0; i < MAX_VBO_STAGES; i++ )
		{
			shaderStage_t *pStage = input->xstages[ i ];
			if ( !pStage )
				break;

			if ( pStage->tessFlags & TESS_RGBA0 ) {
				offs_cl[0] = offs;
				pStage->rgb_offset[0] = offs; offs += input->shader->numVertexes * sizeof( color4ub_t );
			} else {
				pStage->rgb_offset[0] = offs_cl[0];
			}

			if ( pStage->tessFlags & TESS_RGBA1 ) {
				offs_cl[1] = offs;
				pStage->rgb_offset[1] = offs; offs += input->shader->numVertexes * sizeof( color4ub_t );
			} else {
				pStage->rgb_offset[1] = offs_cl[1];
			}

			if ( pStage->tessFlags & TESS_RGBA2 ) {
				offs_cl[2] = offs;
				pStage->rgb_offset[2] = offs; offs += input->shader->numVertexes * sizeof( color4ub_t );
			} else {
				pStage->rgb_offset[2] = offs_cl[2];
			}

			if ( pStage->tessFlags & TESS_ST0 )	{
				offs_st[0] = offs;
				pStage->tex_offset[0] = offs; offs += input->shader->numVertexes * sizeof( vec2_t );
			} else {
				pStage->tex_offset[0] = offs_st[0];
			}
			if ( pStage->tessFlags & TESS_ST1 ) {
				offs_st[1] = offs;
				pStage->tex_offset[1] = offs; offs += input->shader->numVertexes * sizeof( vec2_t );
			} else {
				pStage->tex_offset[1] = offs_st[1];
			}
			if ( pStage->tessFlags & TESS_ST2 ) {
				offs_st[2] = offs;
				pStage->tex_offset[2] = offs; offs += input->shader->numVertexes * sizeof( vec2_t );
			} else {
				pStage->tex_offset[2] = offs_st[2];
			}
		}

		input->shader->curVertexes = 0;
		input->shader->curIndexes = 0;
	}

	// shift indexes relative to current shader
	for ( i = 0; i < input->numIndexes; i++ )
		input->indexes[ i ] += input->shader->curVertexes;

	if ( vi->index_offset == -1 ) // one-time initialization
	{
		// initialize geometry offsets relative to current shader
		vi->index_offset = input->shader->curIndexes;
		vi->soft_offset = vbo->ibo_offset;
	}

	offs = input->shader->iboOffset + input->shader->curIndexes * sizeof( input->indexes[0] );
	size = input->numIndexes * sizeof( input->indexes[ 0 ] );
	if ( offs + size > vbo->vbo_size ) {
		ri.Error( ERR_DROP, "Index0 overflow" );
	}
	memcpy( vbo->vbo_buffer + offs, input->indexes, size );

	// fill soft buffer too
	if ( vbo->ibo_offset + size > vbo->ibo_size ) {
		ri.Error( ERR_DROP, "Index1 overflow" );
	}
	memcpy( vbo->ibo_buffer + vbo->ibo_offset, input->indexes, size );
	vbo->ibo_offset += size;
	//Com_Printf( "i offs=%i size=%i\n", offs, size );

	// vertexes
	offs = input->shader->vboOffset + input->shader->curVertexes * sizeof( input->xyz[0] );
	size = input->numVertexes * sizeof( input->xyz[ 0 ] );
	if ( offs + size > vbo->vbo_size ) {
		ri.Error( ERR_DROP, "Vertex overflow" );
	}
	//Com_Printf( "v offs=%i size=%i\n", offs, size );
	memcpy( vbo->vbo_buffer + offs, input->xyz, size );

	// normals
	offs = input->shader->normalOffset + input->shader->curVertexes * sizeof( input->normal[0] );
	size = input->numVertexes * sizeof( input->normal[ 0 ] );
	if ( offs + size > vbo->vbo_size ) {
		ri.Error( ERR_DROP, "Normals overflow" );
	}
	//Com_Printf( "v offs=%i size=%i\n", offs, size );
	memcpy( vbo->vbo_buffer + offs, input->normal, size );

	vi->num_indexes += input->numIndexes;
	vi->num_vertexes += input->numVertexes;
}


static void VBO_AddStageColors( vbo_t *vbo, const int stage, const shaderCommands_t *input, const int bundle )
{
	const int offs = input->xstages[ stage ]->rgb_offset[ bundle ] + input->shader->curVertexes * sizeof( color4ub_t );
	const int size = input->numVertexes * sizeof( color4ub_t );

	memcpy( vbo->vbo_buffer + offs, input->svars.colors[bundle], size );
}


static void VBO_AddStageTxCoords( vbo_t *vbo, const int stage, const shaderCommands_t *input, const int bundle )
{
	const int offs = input->xstages[ stage ]->tex_offset[ bundle ] + input->shader->curVertexes * sizeof( vec2_t );
	const int size = input->numVertexes * sizeof( vec2_t );

	memcpy( vbo->vbo_buffer + offs, input->svars.texcoordPtr[ bundle ], size );
}


void VBO_PushData( int itemIndex, shaderCommands_t *input )
{
	const shaderStage_t *pStage;
	vbo_t *vbo = &world_vbo;
	vbo_item_t *vi = vbo->items + itemIndex;
	int i;

	VBO_AddGeometry( vbo, vi, input );

	for ( i = 0; i < MAX_VBO_STAGES; i++ )
	{
		pStage = input->xstages[ i ];
		if ( !pStage )
			break;

		if ( pStage->tessFlags & TESS_RGBA0 )
		{
			R_ComputeColors( 0, tess.svars.colors[0], pStage );
			VBO_AddStageColors( vbo, i, input, 0 );
		}
		if ( pStage->tessFlags & TESS_RGBA1 )
		{
			R_ComputeColors( 1, tess.svars.colors[1], pStage );
			VBO_AddStageColors( vbo, i, input, 1 );
		}
		if ( pStage->tessFlags & TESS_RGBA2 )
		{
			R_ComputeColors( 2, tess.svars.colors[2], pStage );
			VBO_AddStageColors( vbo, i, input, 2 );
		}

		if ( pStage->tessFlags & TESS_ST0 )
		{
			R_ComputeTexCoords( 0, &pStage->bundle[0] );
			VBO_AddStageTxCoords( vbo, i, input, 0 );
		}
		if ( pStage->tessFlags & TESS_ST1 )
		{
			R_ComputeTexCoords( 1, &pStage->bundle[1] );
			VBO_AddStageTxCoords( vbo, i, input, 1 );
		}
		if ( pStage->tessFlags & TESS_ST2 )
		{
			R_ComputeTexCoords( 2, &pStage->bundle[2] );
			VBO_AddStageTxCoords( vbo, i, input, 2 );
		}
	}

	input->shader->curVertexes += input->numVertexes;
	input->shader->curIndexes += input->numIndexes;

	//Com_Printf( "%s: vert %i (of %i), ind %i (of %i)\n", input->shader->name,
	//	input->shader->curVertexes, input->shader->numVertexes,
	//	input->shader->curIndexes, input->shader->numIndexes );
}


void VBO_UnBind( void )
{
	tess.vboIndex = 0;
}


static int surfSortFunc( const void *a, const void *b )
{
	const msurface_t **sa = (const msurface_t **)a;
	const msurface_t **sb = (const msurface_t **)b;
	return (*sa)->shader - (*sb)->shader;
}


static void initItem( vbo_item_t *item )
{
	item->num_vertexes = 0;
	item->num_indexes = 0;

	item->index_offset = -1;
	item->soft_offset = -1;
	item->instance_offset = -1;
	item->num_instances = 0;
}


static void buildFoliageInstances( byte *buffer, int firstInstance, const srfFoliage_t *foliage, const shader_t *shader )
{
	vkFoliageInstance_t *dst = (vkFoliageInstance_t *)buffer + firstInstance;
	const shaderStage_t *stage = shader->stages[0];
	int o, b;

	for ( o = 0; o < foliage->numInstances; o++, dst++ ) {
		const foliageInstance_t *src = &foliage->instances[o];

		Com_Memset( dst, 0, sizeof( *dst ) );
		VectorCopy( src->origin, dst->origin );

		tess.numVertexes = 1;
		tess.vertexColors[0] = src->color;
		for ( b = 0; b < VK_FOLIAGE_COLOR_COUNT; b++ ) {
			if ( stage->tessFlags & ( TESS_RGBA0 << b ) ) {
				R_ComputeColors( b, &dst->color[b], stage );
			}
		}
	}

	tess.numVertexes = foliage->numVerts;
}


void R_BuildWorldVBO( msurface_t *surf, int surfCount )
{
	vbo_t *vbo = &world_vbo;
	msurface_t **surfList;
	srfSurfaceFace_t *face;
	srfTriangles_t *tris;
	srfFoliage_t *foliage;
#ifdef USE_VBO_GRID
	srfGridMesh_t *grid;
#endif
	msurface_t *sf;
	int ibo_size;
	int vbo_size;
	int instance_size;
	int instanceCursor;
	int i, n;

	int numStaticSurfaces = 0;
	int numStaticIndexes = 0;
	int numStaticVertexes = 0;
	int numFoliageInstances = 0;
	int numInstancedFoliageSurfaces = 0;

	if ( !r_vbo->integer )
		return;

	if ( glConfig.numTextureUnits < 3 ) {
		ri.Printf( PRINT_WARNING, "... not enough texture units for VBO\n" );
		return;
	}

	VBO_Cleanup();

	vbo_size = 0;

	// initial scan to count surfaces/indexes/vertexes for memory allocation
	for ( i = 0, sf = surf; i < surfCount; i++, sf++ ) {
		face = (srfSurfaceFace_t *) sf->data;
		if ( face->surfaceType == SF_FACE && isStaticShader( sf->shader ) ) {
			face->vboItemIndex = ++numStaticSurfaces;
			numStaticVertexes += face->numPoints;
			numStaticIndexes += face->numIndices;

			vbo_size += face->numPoints * (sf->shader->svarsSize + sizeof( tess.xyz[0] ) + sizeof( tess.normal[0] ) );
			sf->shader->numVertexes += face->numPoints;
			sf->shader->numIndexes += face->numIndices;
			continue;
		}
		tris = (srfTriangles_t *) sf->data;
		if ( tris->surfaceType == SF_TRIANGLES && isStaticShader( sf->shader ) ) {
			tris->vboItemIndex = ++numStaticSurfaces;
			numStaticVertexes += tris->numVerts;
			numStaticIndexes += tris->numIndexes;

			vbo_size += tris->numVerts * (sf->shader->svarsSize + sizeof( tess.xyz[0] ) + sizeof( tess.normal[0] ) );
			sf->shader->numVertexes += tris->numVerts;
			sf->shader->numIndexes += tris->numIndexes;
			continue;
		}
		foliage = (srfFoliage_t *) sf->data;
		if ( foliage->surfaceType == SF_FOLIAGE && isStaticShader( sf->shader ) ) {
			foliage->vboItemIndex = ++numStaticSurfaces;
			if ( canInstanceFoliage( foliage, sf->shader ) ) {
				initFoliagePipelines( sf->shader );
				numStaticVertexes += foliage->numVerts;
				numStaticIndexes += foliage->numIndexes;

				vbo_size += foliage->numVerts * (sf->shader->svarsSize + sizeof( tess.xyz[0] ) + sizeof( tess.normal[0] ) );
				sf->shader->numVertexes += foliage->numVerts;
				sf->shader->numIndexes += foliage->numIndexes;
				numFoliageInstances += foliage->numInstances;
				numInstancedFoliageSurfaces++;
				continue;
			}

			numStaticVertexes += (foliage->numVerts * foliage->numInstances);
			numStaticIndexes += (foliage->numIndexes * foliage->numInstances);

			vbo_size += (foliage->numVerts * foliage->numInstances) * (sf->shader->svarsSize + sizeof( tess.xyz[0] ) + sizeof( tess.normal[0] ) );
			sf->shader->numVertexes += (foliage->numVerts * foliage->numInstances);
			sf->shader->numIndexes += (foliage->numIndexes * foliage->numInstances);
			continue;
		}
#ifdef USE_VBO_GRID
		grid = (srfGridMesh_t *) sf->data;
		if ( grid->surfaceType == SF_GRID && isStaticShader( sf->shader ) ) {
			grid->vboItemIndex = ++numStaticSurfaces;
			RB_SurfaceGridEstimate( grid, &grid->vboExpectVertices, &grid->vboExpectIndices );
			numStaticVertexes += grid->vboExpectVertices;
			numStaticIndexes += grid->vboExpectIndices;

			vbo_size += grid->vboExpectVertices * (sf->shader->svarsSize + sizeof( tess.xyz[0] ) + sizeof( tess.normal[0] ) );
			sf->shader->numVertexes += grid->vboExpectVertices;
			sf->shader->numIndexes += grid->vboExpectIndices;
			continue;
		}
#endif // USE_VBO_GRID
	}
	if ( numStaticSurfaces == 0 ) {
		ri.Printf( PRINT_ALL, "...no static surfaces for VBO\n" );
		return;
	}

	vbo_size = PAD( vbo_size, 32 );

	ibo_size = numStaticIndexes * sizeof( tess.indexes[0] );
	ibo_size = PAD( ibo_size, 32 );

	instance_size = numFoliageInstances * (int)sizeof( vkFoliageInstance_t );
	instance_size = PAD( instance_size, 32 );

	// 0 item is unused
	vbo->items = ri.Hunk_Alloc( ( numStaticSurfaces + 1 ) * sizeof( vbo_item_t ), h_low );
	vbo->items_count = numStaticSurfaces;

	// last item will be used for run length termination
	vbo->items_queue = ri.Hunk_Alloc( ( numStaticSurfaces + 1 ) * sizeof( int ), h_low );
	vbo->items_queue_count = 0;

	ri.Printf( PRINT_ALL, "...found %i VBO surfaces (%i vertexes, %i indexes)\n",
		numStaticSurfaces, numStaticVertexes, numStaticIndexes );
	if ( numInstancedFoliageSurfaces ) {
		ri.Printf( PRINT_ALL, "...instanced foliage: %i surfaces, %i instances\n",
			numInstancedFoliageSurfaces, numFoliageInstances );
	}

	//Com_Printf( S_COLOR_CYAN "VBO size: %i\n", vbo_size );
	//Com_Printf( S_COLOR_CYAN "IBO size: %i\n", ibo_size );

	// vertex buffer: foliage instances are stored first (bound as instance
	// vertex buffer at offset 0), followed by geometry and indexes
	vbo_size += ibo_size + instance_size;
	vbo->vbo_buffer = ri.Hunk_AllocateTempMemory( vbo_size );
	vbo->vbo_offset = instance_size;
	vbo->vbo_size = vbo_size;

	// index buffer
	vbo->ibo_buffer = ri.Hunk_Alloc( ibo_size, h_low );
	vbo->ibo_offset = 0;
	vbo->ibo_size = ibo_size;

	// ibo runs buffer
	vbo->ibo_items = ri.Hunk_Alloc( ( (numStaticIndexes / MIN_IBO_RUN) + 1 ) * sizeof( ibo_item_t ), h_low );
	vbo->ibo_items_count = 0;

	surfList = ri.Hunk_AllocateTempMemory( numStaticSurfaces * sizeof( msurface_t* ) );

	for ( i = 0, n = 0, sf = surf; i < surfCount; i++, sf++ ) {
		face = (srfSurfaceFace_t *) sf->data;
		if ( face->surfaceType == SF_FACE && face->vboItemIndex ) {
			surfList[ n++ ] = sf;
			continue;
		}
		tris = (srfTriangles_t *) sf->data;
		if ( tris->surfaceType == SF_TRIANGLES && tris->vboItemIndex ) {
			surfList[ n++ ] = sf;
			continue;
		}
		foliage = (srfFoliage_t *) sf->data;
		if ( foliage->surfaceType == SF_FOLIAGE && foliage->vboItemIndex ) {
			surfList[ n++ ] = sf;
			continue;
		}
#ifdef USE_VBO_GRID
		grid = (srfGridMesh_t *) sf->data;
		if ( grid->surfaceType == SF_GRID && grid->vboItemIndex ) {
			surfList[ n++ ] = sf;
			continue;
		}
#endif // USE_VBO_GRID
	}

	if ( n != numStaticSurfaces ) {
		ri.Error( ERR_DROP, "Invalid VBO surface count" );
	}

	// sort surfaces by shader
	qsort( surfList, numStaticSurfaces, sizeof( surfList[0] ), surfSortFunc );

	tess.numIndexes = 0;
	tess.numVertexes = 0;

	Com_Memset( &backEnd.viewParms, 0, sizeof( backEnd.viewParms ) );
	backEnd.currentEntity = &tr.worldEntity;
	instanceCursor = 0;

	for ( i = 0; i < numStaticSurfaces; i++ )
	{
		sf = surfList[ i ];
		face = (srfSurfaceFace_t *) sf->data;
		tris = (srfTriangles_t *) sf->data;
		foliage = (srfFoliage_t *) sf->data;
#ifdef USE_VBO_GRID
		grid = (srfGridMesh_t *) sf->data;
#endif
		if ( face->surfaceType == SF_FACE )
			face->vboItemIndex = i + 1;
		else if ( tris->surfaceType == SF_TRIANGLES ) {
			tris->vboItemIndex = i + 1;
		} else if ( foliage->surfaceType == SF_FOLIAGE ) {
			foliage->vboItemIndex = i + 1;
#ifdef USE_VBO_GRID
		} else if ( grid->surfaceType == SF_GRID ) {
			grid->vboItemIndex = i + 1;
#endif
		} else {
			ri.Error( ERR_DROP, "Unexpected surface type" );
		}
		initItem( vbo->items + i + 1 );
		RB_BeginSurface( sf->shader, 0 );
		tess.allowVBO = qfalse; // block execution of VBO path as we need to tesselate geometry
#ifdef USE_TESS_NEEDS_NORMAL
		tess.needsNormal = qtrue;
#endif
#ifdef USE_TESS_NEEDS_ST2
		tess.needsST2 = qtrue;
#endif
		if ( foliage->surfaceType == SF_FOLIAGE && canInstanceFoliage( foliage, sf->shader ) ) {
			vbo_item_t *vi = vbo->items + i + 1;

			vi->instance_offset = instanceCursor;
			vi->num_instances = foliage->numInstances;

			// shared mesh: only one copy of the model vertices/indexes
			tess.numIndexes = foliage->numIndexes;
			tess.numVertexes = foliage->numVerts;
			Com_Memcpy( tess.indexes, foliage->indexes, foliage->numIndexes * sizeof( tess.indexes[0] ) );
			Com_Memcpy( tess.xyz, foliage->xyz, foliage->numVerts * sizeof( foliage->xyz[0] ) );
			Com_Memcpy( tess.normal, foliage->normal, foliage->numVerts * sizeof( foliage->normal[0] ) );
			Com_Memcpy( tess.texCoords[0], foliage->texCoords, foliage->numVerts * sizeof( foliage->texCoords[0] ) );
			Com_Memcpy( tess.texCoords[1], foliage->lmTexCoords, foliage->numVerts * sizeof( foliage->lmTexCoords[0] ) );
			Com_Memset( tess.vertexColors, 0xff, foliage->numVerts * sizeof( tess.vertexColors[0] ) );

			buildFoliageInstances( vbo->vbo_buffer, instanceCursor, foliage, sf->shader );
			VBO_PushData( i + 1, &tess );

			instanceCursor += foliage->numInstances;
		} else {
			// tesselate
			rb_surfaceTable[ *sf->data ]( sf->data ); // VBO_PushData() may be called multiple times there
			// setup colors and texture coordinates
			VBO_PushData( i + 1, &tess );
		}
#ifdef USE_VBO_GRID
		if ( grid->surfaceType == SF_GRID ) {
			vbo_item_t *vi = vbo->items + i + 1;
			if ( vi->num_vertexes != grid->vboExpectVertices || vi->num_indexes != grid->vboExpectIndices ) {
				ri.Error( ERR_DROP, "Unexpected grid vertexes/indexes count" );
			}
		}
#endif // USE_VBO_GRID
		tess.numIndexes = 0;
		tess.numVertexes = 0;
	}

	if ( instanceCursor != numFoliageInstances ) {
		ri.Error( ERR_DROP, "Invalid foliage instance count" );
	}

	ri.Hunk_FreeTempMemory( surfList );

//__fail:
	vk_alloc_vbo( vbo->vbo_buffer, vbo->vbo_size );

	//if ( err == GL_OUT_OF_MEMORY )
	//	ri.Printf( PRINT_WARNING, "%s: out of memory\n", __func__ );
	//else
	//	ri.Printf( PRINT_ERROR, "%s: error %i\n", __func__, err );
#if 0
	// reset vbo markers
	for ( i = 0, sf = surf; i < surfCount; i++, sf++ ) {
		face = (srfSurfaceFace_t *) sf->data;
		if ( face->surfaceType == SF_FACE ) {
			face->vboItemIndex = 0;
			continue;
		}
		tris = (srfTriangles_t *) sf->data;
		if ( tris->surfaceType == SF_TRIANGLES ) {
			tris->vboItemIndex = 0;
			continue;
		}
		grid = (srfGridMesh_t *) sf->data;
		if ( grid->surfaceType == SF_GRID ) {
			grid->vboItemIndex = 0;
			continue;
		}
	}
#endif

	// release host memory
	ri.Hunk_FreeTempMemory( vbo->vbo_buffer );
	vbo->vbo_buffer = NULL;

	// release GPU resources
	//VBO_Cleanup();
}


void VBO_Cleanup( void )
{
	int i;

	memset( &world_vbo, 0, sizeof( world_vbo ) );

	for ( i = 0; i < tr.numShaders; i++ )
	{
		tr.shaders[ i ]->isStaticShader = qfalse;
		tr.shaders[ i ]->iboOffset = -1;
		tr.shaders[ i ]->vboOffset = -1;
	}
}


/*
=============
qsort_int
=============
*/
static void qsort_int( int *a, const int n ) {
	int temp, m;
	int i, j;

	if ( n < 32 ) { // CUTOFF
		for ( i = 1 ; i < n + 1 ; i++ ) {
			j = i;
			while ( j > 0 && a[j] < a[j-1] ) {
				temp = a[j];
				a[j] = a[j-1];
				a[j-1] = temp;
				j--;
			}
		}
		return;
	}

	i = 0;
	j = n;
	m = a[ n>>1 ];

	do {
		while ( a[i] < m ) i++;
		while ( a[j] > m ) j--;
		if ( i <= j ) {
			temp = a[i];
			a[i] = a[j];
			a[j] = temp;
			i++;
			j--;
		}
	} while ( i <= j );

	if ( j > 0 ) qsort_int( a, j );
	if ( n > i ) qsort_int( a+i, n-i );
}


static int run_length( const int *a, int from, int to, int *count )
{
	vbo_t *vbo = &world_vbo;
	int i, n, cnt;
	for ( cnt = 0, n = 1, i = from; i < to; i++, n++ )
	{
		cnt += vbo->items[a[i]].num_indexes;
		if ( a[i]+1 != a[i+1] )
			break;
	}
	*count = cnt;
	return n;
}


void VBO_QueueItem( int itemIndex )
{
	vbo_t *vbo = &world_vbo;

	if ( vbo->items_queue_count < vbo->items_count )
	{
		vbo->items_queue[vbo->items_queue_count++] = itemIndex;
	}
	else
	{
		ri.Error( ERR_DROP, "VBO queue overflow" );
	}
}


void VBO_ClearQueue( void )
{
	vbo_t *vbo = &world_vbo;
	vbo->items_queue_count = 0;
}


void VBO_Flush( void )
{
	if ( tess.vboIndex )
	{
		RB_EndSurface();
		tess.vboIndex = 0;
		RB_BeginSurface( tess.shader, tess.fogNum );
	}
}


/*
=============
VBO_BeginItem

Switches the current batch to a static VBO item. Instanced foliage and
regular geometry use different pipelines, so they cannot share a batch.
=============
*/
void VBO_BeginItem( int itemIndex )
{
	if ( tess.vboIndex == 0 || ( VBO_IsInstancedItem( tess.vboIndex ) != VBO_IsInstancedItem( itemIndex ) ) ) {
		RB_EndSurface();
		RB_BeginSurface( tess.shader, tess.fogNum );
		// set some dummy parameters for RB_EndSurface
		tess.numIndexes = 1;
		tess.numVertexes = 0;
		VBO_ClearQueue();
	}
}


static void VBO_AddItemDataToSoftBuffer( int itemIndex )
{
	vbo_t *vbo = &world_vbo;
	const vbo_item_t *vi = vbo->items + itemIndex;

	const uint32_t offset = vk_tess_index( vi->num_indexes, vbo->ibo_buffer + vi->soft_offset );

	if ( vbo->soft_buffer_indexes == 0 )
	{
		// start recording into host-visible memory
		vbo->soft_buffer_offset = offset;
	}

	vbo->soft_buffer_indexes += vi->num_indexes;
}


static void VBO_AddItemRangeToIBOBuffer( int offset, int length )
{
	vbo_t *vbo = &world_vbo;
	ibo_item_t *it;

	it = vbo->ibo_items + vbo->ibo_items_count++;

	it->offset = offset;
	it->length = length;
}


void VBO_RenderIBOItems( void )
{
	const vbo_t *vbo = &world_vbo;
	int i;

	// from device-local memory
	if ( vbo->ibo_items_count )
	{
		vk_bind_index_buffer( vk.vbo.vertex_buffer, tess.shader->iboOffset );

		for ( i = 0; i < vbo->ibo_items_count; i++ )
		{
			vk_draw_indexed( vbo->ibo_items[ i ].length, vbo->ibo_items[ i ].offset );
		}
	}
}


void VBO_RenderSoftItems( void )
{
	const vbo_t *vbo = &world_vbo;

	// from host-visible memory
	if ( vbo->soft_buffer_indexes )
	{
		vk_bind_index_buffer( vk.cmd->vertex_buffer, vbo->soft_buffer_offset );

		vk_draw_indexed( vbo->soft_buffer_indexes, 0 );
	}
}


void VBO_RenderFoliageItems( void )
{
	const vbo_t *vbo = &world_vbo;
	int i;

	if ( vbo->items_queue_count == 0 )
		return;

	vk_bind_index_buffer( vk.vbo.vertex_buffer, tess.shader->iboOffset );

	for ( i = 0; i < vbo->items_queue_count; i++ ) {
		const vbo_item_t *vi = vbo->items + vbo->items_queue[i];

		if ( vi->num_indexes && vi->num_instances ) {
			vk_draw_indexed_instanced( vi->num_indexes, vi->num_instances, vi->index_offset, vi->instance_offset );
		}
	}
}


void VBO_PrepareQueues( void )
{
	vbo_t *vbo = &world_vbo;
	int i, item_run, index_run, n;
	const int *a;

	vbo->soft_buffer_indexes = 0;
	vbo->ibo_items_count = 0;

	if ( vbo->items_queue_count == 0 )
		return;

	// instanced foliage batches are drawn per foliage surface; all items in
	// the batch are foliage items (VBO_BeginItem keeps batches homogeneous)
	if ( tess.vboIndex && VBO_IsInstancedItem( tess.vboIndex ) ) {
		if ( vbo->items_queue_count > 1 )
			qsort_int( vbo->items_queue, vbo->items_queue_count - 1 );
		return;
	}

	vbo->items_queue[ vbo->items_queue_count ] = 0; // terminate run

	// sort items so we can scan for longest runs
	if ( vbo->items_queue_count > 1 )
		qsort_int( vbo->items_queue, vbo->items_queue_count-1 );

	a = vbo->items_queue;
	i = 0;
	while ( i < vbo->items_queue_count )
	{
		item_run = run_length( a, i, vbo->items_queue_count, &index_run );
		if ( index_run < MIN_IBO_RUN )
		{
			for ( n = 0; n < item_run; n++ )
				VBO_AddItemDataToSoftBuffer( a[ i + n ] );
		}
		else
		{
			vbo_item_t *start = vbo->items + a[ i ];
			vbo_item_t *end = vbo->items + a[ i + item_run - 1 ];
			n = (end->index_offset - start->index_offset) + end->num_indexes;
			VBO_AddItemRangeToIBOBuffer( start->index_offset, n );
		}
		i += item_run;
	}
}

#endif // USE_VBO
