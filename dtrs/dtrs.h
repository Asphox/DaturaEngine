// dtrs.h - .dtrs sprite pack file format (DTR Sprite)
//
// Public C API to build, serialize and load Voxtrot sprite packs.
//
// A .dtrs file is a *pack*: it holds several sprites (each optionally named). A
// sprite is a set of directional, animated billboards addressed on three axes:
//
//     grid = sprite[s].animation[a].frame[f].angle[k]     -> a W x H texel image
//
//   - animation : M per sprite, each with a variable frame count and an optional
//                 name (ask "walk", "death", ... by name or by index);
//   - frame     : F_a frames within an animation (variable length);
//   - angle     : A_a stored viewing directions (the sprite "turns" with the
//                 camera). A_a is per animation, so a "death" anim can store 1
//                 angle while "walk" stores 8.
//
// Angles are uniform: stored angle k covers direction k / A * 2pi (or k / A * pi
// when the animation's MIRROR flag is set -- see DTRS_ANIM_FLAG_MIRROR). Mapping a
// continuous view angle to the nearest stored angle (and the mirror decision) is
// the renderer's job; this format only stores the grids + the flag.
//
// Storage (v2): instead of flat RGBA8888 grids, each grid is stored the way .dtrt
// stores terrain -- as vertical run-length COLUMNS of voxels (DTR_ColorRGBA8862
// color + 1-byte height) drawn from ONE shared, deduplicated voxel pool, with
// sub-part (substring) reuse: a short column can point into the middle of a longer
// one. A transparent texel (alpha 0) is a "hole"; leading/trailing transparency is
// free (a per-column height_offset + truncation), internal gaps are transparent
// voxels. This cuts resident memory ~17x vs the old flat RGBA8888 grids; the on-disk
// zstd size is about the same (zstd already deduped the flat texels). The builder
// still TAKES RGBA8888 grids and quantizes them to RGBA8862 at save time -- so the
// stored color is lossy (blue -> 6 bits, alpha -> 1 bit: opaque or hole).
//
// A column descriptor is 4 bytes packed: 19-bit voxel-pool offset | 7-bit voxel
// count | 6-bit height_offset. The 6-bit height_offset is why sprite HEIGHT is
// capped at DTRS_MAX_HEIGHT (64); width is not constrained by the descriptor.
//
// Grids read back through dtrs_animation_decode_grid, which expands one grid's
// columns into a caller-provided RGBA8888 buffer (v = 0 = the TOP row).
//
// File layout (mirrors .dtrt):
//   'D' 'T' 'R' 'S'                      (4 byte magic)
//   uint32  version                      (DTRS_VERSION)
//   uint32  payload_uncompressed_size
//   uint32  payload_compressed_size
//   uint8   payload[payload_compressed_size]   (zstd-compressed payload:
//           header, sprite table, anim table, string blob, column descriptors, voxel pool)

#ifndef DTRS_H
#define DTRS_H

#include <stdint.h>
#include "dtr_color.h"   // DTR_ColorRGBA8888

#ifdef __cplusplus
extern "C" {
#endif

// Export macro. Files are currently compiled directly into the application (and
// straight into the test runner). To later build a DLL, compile dtrs.c with
// DTRS_BUILD_DLL and consumers with DTRS_USE_DLL; nothing else in the API changes.
#if defined(DTRS_BUILD_DLL)
#  define DTRS_API __declspec(dllexport)
#elif defined(DTRS_USE_DLL)
#  define DTRS_API __declspec(dllimport)
#else
#  define DTRS_API
#endif

// v2: one pack = K sprites, each with M animations of (frame x angle) grids stored
// as a deduplicated column/voxel pool (RGBA8862 + height). Whole payload zstd-
// compressed. No backward compatibility: loader reads v2 only.
#define DTRS_VERSION 2u

// Bounds (guard the size arithmetic; generous for real sprites).
#define DTRS_MAX_DIM    4096u   // max sprite width (columns per grid)
#define DTRS_MAX_HEIGHT 64u     // max sprite height -- the 4-byte column descriptor
                                // carries a 6-bit height_offset (0..63)

// Per-animation flags (stored in the file).
#define DTRS_ANIM_FLAG_MIRROR 0x01u   // stored angles cover a HALF turn [0,pi); the
                                      // renderer mirrors horizontally for [pi,2pi).
#define DTRS_ANIM_FLAG_LOOP   0x02u   // default playback loops.

// Sprite anchor: where the instance's world position maps on the billboard.
typedef enum dtrs_pivot
{
    DTRS_PIVOT_CENTER = 0,   // world pos = center of the quad
    DTRS_PIVOT_FEET   = 1    // world pos = bottom-center (feet on the ground)
} dtrs_pivot;

/**
* @brief Result codes returned by the dtrs API.
*/
typedef enum dtrs_result
{
    DTRS_OK = 0,
    DTRS_ERR_INVALID_ARG,   // null pointer, out-of-range index/dimension, ...
    DTRS_ERR_OOM,           // allocation failed
    DTRS_ERR_IO,            // could not open / read / write the file
    DTRS_ERR_BAD_MAGIC,     // file does not start with 'DTRS'
    DTRS_ERR_BAD_VERSION,   // unsupported version
    DTRS_ERR_CORRUPT        // truncated / inconsistent payload
} dtrs_result;

// ===========================================================================
// Builder (creation / serialization side)
// ===========================================================================

/**
* @brief Opaque sprite-pack builder handle.
*/
typedef struct dtrs_builder dtrs_builder;

/**
* @brief Creates a new empty pack builder (freed with dtrs_free_builder).
*/
DTRS_API dtrs_builder* dtrs_new_builder(void);

/**
* @brief Frees a builder created by dtrs_new_builder.
*/
DTRS_API void dtrs_free_builder(dtrs_builder* builder);

/**
* @brief Adds a sprite to the pack.
* @param builder Builder to fill.
* @param name    Optional sprite name (copied; NULL = unnamed).
* @param width   Sprite width  in texels (1..DTRS_MAX_DIM).
* @param height  Sprite height in texels (1..DTRS_MAX_DIM).
* @param pivot   Anchor mode (DTRS_PIVOT_*).
* @return The new sprite index (>= 0), or -1 on error (OOM / bad args).
*/
DTRS_API int dtrs_add_sprite(dtrs_builder* builder, const char* name,
                             uint16_t width, uint16_t height, dtrs_pivot pivot);

/**
* @brief Adds an animation (a block of frame x angle grids) to a sprite.
*
* @param builder      Builder holding the sprite.
* @param sprite       Sprite index returned by dtrs_add_sprite.
* @param name         Optional animation name (copied; NULL = unnamed).
* @param frame_count  Number of frames (>= 1).
* @param angle_count  Number of stored viewing angles (>= 1).
* @param fps          Default playback speed (frames per second).
* @param flags        DTRS_ANIM_FLAG_* bitfield.
* @param grids        frame_count*angle_count grids of width*height RGBA8888 texels,
*                     grid(f,k) at offset (f*angle_count + k)*width*height. Copied.
*                     May be NULL to leave the grids fully transparent (zeroed).
* @return The animation index within the sprite (>= 0), or -1 on error.
*/
DTRS_API int dtrs_add_animation(dtrs_builder* builder, int sprite, const char* name,
                                uint16_t frame_count, uint16_t angle_count,
                                float fps, uint32_t flags,
                                const DTR_ColorRGBA8888* grids);

/**
* @brief Serializes the pack to a .dtrs file (zstd-compressed).
*/
DTRS_API dtrs_result dtrs_save(const dtrs_builder* builder, const char* path);

// ===========================================================================
// Pack (loaded / query side)
// ===========================================================================

/**
* @brief Opaque loaded sprite pack (freed with dtrs_free_pack).
*/
typedef struct dtrs_pack dtrs_pack;

/**
* @brief Loads a .dtrs file into an opaque pack.
* @param path     Source file path.
* @param out_pack Receives the loaded pack on success (NULL on failure).
*/
DTRS_API dtrs_result dtrs_load(const char* path, dtrs_pack** out_pack);

/**
* @brief Frees a pack returned by dtrs_load. Safe on NULL.
*/
DTRS_API void dtrs_free_pack(dtrs_pack* pack);

/**
* @brief Number of sprites in the pack.
*/
DTRS_API uint16_t dtrs_pack_sprite_count(const dtrs_pack* pack);

/**
* @brief Finds a sprite by name.
* @return The sprite index, or -1 if no sprite carries that name.
*/
DTRS_API int dtrs_pack_find_sprite(const dtrs_pack* pack, const char* name);

/**
* @brief Name of a sprite, or NULL if it is unnamed / index is out of range.
*/
DTRS_API const char* dtrs_pack_sprite_name(const dtrs_pack* pack, uint16_t sprite);

/**
* @brief Reads a sprite's info. Any out-param may be NULL.
*/
DTRS_API dtrs_result dtrs_sprite_get_info(const dtrs_pack* pack, uint16_t sprite,
                                          uint16_t* out_width, uint16_t* out_height,
                                          uint16_t* out_animation_count, dtrs_pivot* out_pivot);

/**
* @brief Finds an animation of a sprite by name.
* @return The animation index within the sprite, or -1 if none matches.
*/
DTRS_API int dtrs_sprite_find_animation(const dtrs_pack* pack, uint16_t sprite, const char* name);

/**
* @brief Name of an animation, or NULL if unnamed / index out of range.
*/
DTRS_API const char* dtrs_animation_name(const dtrs_pack* pack, uint16_t sprite, uint16_t animation);

/**
* @brief Reads an animation's info. Any out-param may be NULL.
*/
DTRS_API dtrs_result dtrs_animation_get_info(const dtrs_pack* pack, uint16_t sprite, uint16_t animation,
                                             uint16_t* out_frame_count, uint16_t* out_angle_count,
                                             float* out_fps, uint32_t* out_flags);

/**
* @brief Decodes one stored grid into a caller-provided RGBA8888 buffer.
*
* Expands the column/voxel pool for the STORED grid at stored angle index `angle` in
* [0, angle_count) into `out`, which must hold width*height texels (row-major, v=0 =
* top row). Colors come back as the RGBA8862 -> RGBA8888 round-trip (lossy vs the
* originally-added grid); holes (originally transparent texels) are written as fully
* transparent (rgba = 0). Mirror handling for the far half-turn is the renderer's
* responsibility (see the MIRROR flag).
*
* @return DTRS_OK, or DTRS_ERR_INVALID_ARG if any index/pointer is out of range.
*/
DTRS_API dtrs_result dtrs_animation_decode_grid(const dtrs_pack* pack,
                                                uint16_t sprite, uint16_t animation,
                                                uint16_t frame, uint16_t angle,
                                                DTR_ColorRGBA8888* out);

#ifdef __cplusplus
}
#endif

#endif // DTRS_H
