// dtrt.h - .dtrt terrain file format (DTR Terrain)
//
// Public C API to build, serialize and load Voxtrot terrains.
//
// A terrain is a power-of-2 sized grid of voxel columns. Each column is a
// vertical stack of DTR_TerrainVoxel (color + height) plus a base elevation
// (height_offset). Columns are addressed by their (x, y) grid coordinates and
// stored internally in Morton z-order, matching the layout expected by the
// terrain renderer (see dtr_terrain_renderer.h).
//
// On export (dtrt_save) the terrain is compressed in two stages:
//   1. Column merging: identical column voxel-sequences are deduplicated and a
//      column that is a contiguous sub-portion of a larger one reuses that
//      slice of the shared voxel pool. height_offset is stored per-column, so
//      columns with the same shape at different elevations also share data.
//   2. The serialized payload (map header + columns + voxel pool) is laid out
//      stream-by-stream (SoA), delta-coded where it helps, then packed with
//      zstd (long-distance matching + a large window), which exploits the long,
//      low-entropy runs that repeat across the whole map.
//
// File layout:
//   'D' 'T' 'R' 'T'                      (4 byte magic)
//   uint32  version                      (DTRT_VERSION)
//   uint32  payload_uncompressed_size
//   uint32  payload_compressed_size
//   uint8   payload[payload_compressed_size]   (zstd-compressed SoA payload)

#ifndef DTRT_H
#define DTRT_H

#include <stdint.h>
#include "dtr_terrain_renderer.h"   // DTR_TerrainVoxel, DTR_TerrainVoxelColumn, DTR_TerrainMapVoxel

#ifdef __cplusplus
extern "C" {
#endif

// Export macro. Files are currently compiled directly into the application.
// To later build a DLL, compile dtrt.c with DTRT_BUILD_DLL and consumers with
// DTRT_USE_DLL; nothing else in the API needs to change.
#if defined(DTRT_BUILD_DLL)
#  define DTRT_API __declspec(dllexport)
#elif defined(DTRT_USE_DLL)
#  define DTRT_API __declspec(dllimport)
#else
#  define DTRT_API
#endif

// v3: payload compressed with zstd (was a built-in LZSS in v2). The SoA payload
// layout is otherwise unchanged from v2.
#define DTRT_VERSION 3u

/**
* @brief Result codes returned by the dtrt API.
*/
typedef enum dtrt_result
{
    DTRT_OK = 0,
    DTRT_ERR_INVALID_ARG,   // null pointer, out-of-range coordinate, non power-of-2 size, ...
    DTRT_ERR_OOM,           // allocation failed
    DTRT_ERR_IO,            // could not open / read / write the file
    DTRT_ERR_BAD_MAGIC,     // file does not start with 'DTRT'
    DTRT_ERR_BAD_VERSION,   // unsupported version
    DTRT_ERR_CORRUPT        // truncated / inconsistent payload
} dtrt_result;

/**
* @brief Opaque terrain builder handle (creation side of the API).
*/
typedef struct dtrt_terrain dtrt_terrain;

/**
* @brief Creates a new empty terrain.
* @param width  Terrain width  (power of 2, 1..8192).
* @param height Terrain height (power of 2, 1..8192).
* @return A new terrain to be freed with dtrt_free_terrain, or NULL on error.
*/
DTRT_API dtrt_terrain* dtrt_new_terrain(uint32_t width, uint32_t height);

/**
* @brief Frees a terrain created by dtrt_new_terrain.
*/
DTRT_API void dtrt_free_terrain(dtrt_terrain* terrain);

/**
* @brief Declares the voxel column at grid coordinate (x, y).
*
* The voxels are copied into the terrain; the caller keeps ownership of its
* buffer. Calling this twice on the same (x, y) replaces the previous column.
*
* @param terrain        Terrain to fill.
* @param voxels         Array of voxels, bottom to top.
* @param nb_voxels      Number of voxels in the column (>= 1).
* @param height_offset  Base elevation of the column (0 for ground level).
* @param x              Column X coordinate (< width).
* @param y              Column Y coordinate (< height).
*/
DTRT_API dtrt_result dtrt_push_voxel_column(dtrt_terrain* terrain,
                                            const DTR_TerrainVoxel* voxels,
                                            uint32_t nb_voxels,
                                            int16_t height_offset,
                                            uint32_t x, uint32_t y);

/**
* @brief Compresses (column merge) and serializes the terrain to a .dtrt file.
* @param terrain Terrain to export.
* @param path    Destination file path.
*/
DTRT_API dtrt_result dtrt_save(const dtrt_terrain* terrain, const char* path);

/**
* @brief Loads a .dtrt file into a renderer-ready terrain map.
*
* On success out_map->columns and out_map->voxel_pool are freshly allocated and
* must be released with dtrt_free_loaded_map. The columns array is in Morton
* z-order, directly usable by dtr_terrain_renderer.
*
* @param path    Source file path.
* @param out_map Destination map (its previous contents are overwritten).
*/
DTRT_API dtrt_result dtrt_load(const char* path, DTR_TerrainMapVoxel* out_map);

/**
* @brief Frees the columns / voxel_pool arrays allocated by dtrt_load.
* Safe to call on a zero-initialized / already-freed map.
*/
DTRT_API void dtrt_free_loaded_map(DTR_TerrainMapVoxel* map);

#ifdef __cplusplus
}
#endif

#endif // DTRT_H
