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
// On export (dtrt_save) the terrain is compressed in three stages:
//   1. Column merging: identical column voxel-sequences are deduplicated and a
//      column that is a contiguous sub-portion of a larger one reuses that
//      slice of the shared voxel pool. height_offset is stored per-column, so
//      columns with the same shape at different elevations also share data.
//   2. Chunk dedup (v4): the resolved column descriptors are grouped into
//      DTRT_CHUNK_DIM x DTRT_CHUNK_DIM chunks, normalized against a per-chunk i8
//      base height, and deduplicated into a shared chunk pool. Each level then
//      stores only a small chunk table (u24 pool index + i8 base) per chunk cell.
//   3. The serialized payload (header + per-level chunk tables + chunk pool +
//      voxel pool) is laid out stream-by-stream (SoA), delta-coded where it helps,
//      then packed with zstd (long-distance matching + a large window).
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

// v4: column descriptors are grouped into DTRT_CHUNK_DIM^2 chunks and deduplicated
// (a spatial analogue of the voxel-pool column dedup), collapsing the resident
// column table. The per-level payload becomes a small chunk table (u24 index +
// i8 base) plus one shared, deduplicated chunk pool. See docs/dtrt_v4_chunked_layout.md.
// No backward compatibility: the loader reads v4 only.
// v3: payload compressed with zstd (was a built-in LZSS in v2).
#define DTRT_VERSION 4u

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
* On success out_map->chunk_pool, out_map->mip_chunk_table[*] and
* out_map->voxel_pool are freshly allocated and must be released with
* dtrt_free_loaded_map. The layout (chunk tables + shared chunk pool, Morton
* z-order) is directly usable by dtr_terrain_renderer.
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

/**
* @brief Reads a .dtrt file's header counts without loading the whole terrain.
*
* Streaming-decompresses only the payload header, so it is cheap even on large
* files. Any out-param may be NULL. Useful for tooling / stats (e.g. the Blender
* exporter) that needs the real voxel-pool and chunk counts.
*
* @param path                 Source file path.
* @param out_width            Map width  (may be NULL).
* @param out_height           Map height (may be NULL).
* @param out_voxel_pool_count Shared voxel-pool voxel count (may be NULL).
* @param out_chunk_count      Deduplicated chunk count (may be NULL).
* @param out_mip_level_count  Mip level count (may be NULL).
* @param out_chunk_dim        Chunk side used at save (may be NULL).
*/
DTRT_API dtrt_result dtrt_read_info(const char* path,
                                    uint32_t* out_width, uint32_t* out_height,
                                    uint32_t* out_voxel_pool_count, uint32_t* out_chunk_count,
                                    uint8_t* out_mip_level_count, uint8_t* out_chunk_dim);

/**
* @brief Computes chunk-usage statistics for a .dtrt file (loads it internally).
*
* Any out-param may be NULL. Chunks are shared across all mip levels, so the
* counts are global:
*   - total_cells   : total chunk-table cells over ALL mip levels (references);
*   - unique_chunks : distinct chunks in the shared pool (== chunk_count);
*   - empty_chunks  : distinct chunks whose columns are ALL empty;
*   - empty_cells   : cells referencing an all-empty chunk.
* Reuse can be derived as (total_cells - unique_chunks) / total_cells.
*/
DTRT_API dtrt_result dtrt_read_chunk_stats(const char* path,
                                           uint32_t* out_mip_levels,
                                           uint32_t* out_total_cells,
                                           uint32_t* out_unique_chunks,
                                           uint32_t* out_empty_chunks,
                                           uint32_t* out_empty_cells);

#ifdef __cplusplus
}
#endif

#endif // DTRT_H
