// Terrain renderer
#ifndef DTR_TERRAIN_RENDERER_H
#define DTR_TERRAIN_RENDERER_H

#include <stdint.h>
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

typedef struct DTR_TerrainMapVoxel
{
	DTR_ETerrainMapDimension	    width;          // level 0 dimensions
	DTR_ETerrainMapDimension	    height;
    DTR_TerrainVoxelColumn*         columns;        // == mip_columns[0] (kept as an alias for compatibility)
	DTR_TerrainVoxel*               voxel_pool;     // SHARED by every mip level (index_start_voxel is global)
    uint8_t                         mip_level_count;    // >= 1 (1 means no mipmaps, only level 0)
    // Per-level column arrays. Level L has (width>>L)*(height>>L) columns in Morton z-order.
    DTR_TerrainVoxelColumn*         mip_columns[DTR_TERRAIN_MAP_MAX_MIP_LEVELS];
}DTR_TerrainMapVoxel;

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
