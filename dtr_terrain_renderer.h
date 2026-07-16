// Terrain renderer
#ifndef DTR_TERRAIN_RENDERER_H
#define DTR_TERRAIN_RENDERER_H

#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include "dtr_color.h"
#include "dtr_math.h"

#ifdef __cplusplus
extern "C" 
{
#endif

typedef struct DTR_Camera DTR_Camera;
typedef struct DTR_Engine DTR_Engine;
typedef struct DTR_GraphicalContext DTR_GraphicalContext;
typedef struct DTR_DrawCommand DTR_DrawCommand;


/**
* @brief Represents a unique terrain voxel.
*/
typedef struct DTR_TerrainVoxel
{
    DTR_ColorRGBA8862           color;
    uint8_t                     height;
}DTR_TerrainVoxel;

/**
* @brief Represents data of each column of voxel in the terrain map.
* 
* index_start_batch: index of the starting batch of the column in the batch's array.
*/
//typedef struct DTR_TerrainVoxelColumn
//{
//	uint32_t                index_start_voxel   : 19;             // index in the pool of the first voxel in the column
//    uint32_t                nb_voxels           : 5;
//    uint32_t				height_offset       : 8;
//}DTR_TerrainVoxelColumn;

typedef struct DTR_TerrainVoxelColumn
{
    uint32_t                index_start_voxel;             // index in the pool of the first voxel in the column
    uint16_t                nb_voxels;
    int16_t				    height_offset;
}DTR_TerrainVoxelColumn;

/**
* Terrain map dimensions must be a power of 2, use this enum for safe map dimensions.
*/
typedef enum DTR_ETerrainMapDimension
{
    DTR_ETMD_1 =       1,
    DTR_ETMD_2 =       2,
    DTR_ETMD_4 =       4,
    DTR_ETMD_8 =       8,
    DTR_ETMD_16 =      16,
    DTR_ETMD_32 =      32,
    DTR_ETMD_64 =      64,
    DTR_ETMD_128 =     128,
    DTR_ETMD_256 =     256,
    DTR_ETMD_512 =     512,
    DTR_ETMD_1024 =    1024,
    DTR_ETMD_2048 =    2048,
    DTR_ETMD_4096 =    4096,
    DTR_ETMD_8192 =    8192,
}DTR_ETerrainMapDimension;

// Maximum number of mipmap levels: a 8192-wide map has log2(8192)=13 halvings down
// to 1, so 14 levels including level 0.
#define DTR_TERRAIN_MAP_MAX_MIP_LEVELS 14

// ---------------------------------------------------------------------------
// Chunked column layout (see docs/dtrt_v4_chunked_layout.md)
//
// Column descriptors are grouped into DTRT_CHUNK_DIM x DTRT_CHUNK_DIM chunks and
// deduplicated (like the voxel pool dedups columns): the per-level table stores a
// small DTR_TerrainChunkRef per chunk cell, and the actual descriptors live once
// each in a shared chunk_pool. This collapses the O(width*height) resident column
// table (measured -49% on dust2, -96% on the 8192^2 dust4x).
// ---------------------------------------------------------------------------

#define DTRT_CHUNK_DIM      16u                              // chunk side in columns (power of 2)
#define DTRT_CHUNK_SHIFT    4u                               // log2(DTRT_CHUNK_DIM)
#define DTRT_CHUNK_AREA     (DTRT_CHUNK_DIM * DTRT_CHUNK_DIM)// columns per chunk (256)

// Chunk table entry: bits [0..23] = chunk index into chunk_pool, bits [24..31] =
// signed i8 base height offset added to each column's (chunk-relative) height_offset.
// 4 bytes -> 16 refs per 64-byte cache line; z-order keeps 2D locality.
typedef uint32_t DTR_TerrainChunkRef;

#define DTR_CHUNKREF_INDEX(r)   ((uint32_t)((r) & 0x00FFFFFFu))
#define DTR_CHUNKREF_BASE(r)    ((int32_t)(int8_t)((uint32_t)(r) >> 24))
#define DTR_CHUNKREF_MAKE(i, b) ((uint32_t)((uint32_t)(i) & 0x00FFFFFFu) | ((uint32_t)(uint8_t)(int8_t)(b) << 24))

typedef struct DTR_TerrainMapVoxel
{
	DTR_ETerrainMapDimension	    width;          // level 0 dimensions
	DTR_ETerrainMapDimension	    height;
    uint8_t                         mip_level_count;    // >= 1 (1 means no mipmaps, only level 0)
    uint8_t                         chunk_dim;          // == DTRT_CHUNK_DIM (validated on load)

	DTR_TerrainVoxel*               voxel_pool;     // SHARED by every level (index_start_voxel is global)

    // Shared chunk pool: chunk_count chunks, each DTRT_CHUNK_AREA columns in LOCAL
    // z-order. height_offset here is RELATIVE to the chunk base (see the table).
    DTR_TerrainVoxelColumn*         chunk_pool;     // [chunk_count * DTRT_CHUNK_AREA]
    uint32_t                        chunk_count;

    // Per-level chunk table (ALL levels chunked; coarse levels < DTRT_CHUNK_DIM are
    // a single under-filled chunk). Level L has ceil((width>>L)/D)*ceil((height>>L)/D)
    // entries in Morton z-order over the chunk grid.
    DTR_TerrainChunkRef*            mip_chunk_table[DTR_TERRAIN_MAP_MAX_MIP_LEVELS];
}DTR_TerrainMapVoxel;

/**
* @brief Resolves the column at level-L grid coordinate (col_x, col_y).
*
* col_x/col_y are already reduced into the level dimensions (i.e. (raw >> L) then
* pmod into (width>>L, height>>L)). *out_base receives the chunk base to add to the
* returned column's (chunk-relative) height_offset for the absolute elevation.
* Branch-free: every level is chunked.
*/
static inline const DTR_TerrainVoxelColumn*
dtr_terrain_column_at(const DTR_TerrainMapVoxel* m, uint8_t L,
                      uint32_t col_x, uint32_t col_y, int32_t* out_base)
{
    const uint32_t cx = col_x >> DTRT_CHUNK_SHIFT, cy = col_y >> DTRT_CHUNK_SHIFT;
    const DTR_TerrainChunkRef ref = m->mip_chunk_table[L][xy_to_zorder_index(cx, cy)];
    *out_base = DTR_CHUNKREF_BASE(ref);
    const uint32_t lx = col_x & (DTRT_CHUNK_DIM - 1u), ly = col_y & (DTRT_CHUNK_DIM - 1u);
    return m->chunk_pool + (size_t)DTR_CHUNKREF_INDEX(ref) * DTRT_CHUNK_AREA
                         + xy_to_zorder_index(lx, ly);
}

/**
* @brief Parameters for the terrain renderer (terrain to draw commands)
*/
typedef struct DTR_ParamTerrainRenderer
{
	DTR_GraphicalContext*               graphical_context;
	const DTR_TerrainMapVoxel*          terrain_map;
	uint32_t							max_draw_commands_per_ray;          // max number of draw commands per ray

}DTR_ParamTerrainRenderer;

/**
* @brief Generates draw commands from a terrain map and a camera.
* 
* This function update the zbuffer and the draw_commands array.
* @param params Parameters for the terrain renderer (terrain to draw commands)
*/
void dtr_terrain_renderer(DTR_ParamTerrainRenderer* params);

#ifdef __cplusplus
}
#endif 

#endif // DTR_TERRAIN_RENDERER_H
