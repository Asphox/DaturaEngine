#ifndef DTR_SPRITE_H
#define DTR_SPRITE_H

// High-level sprite management for the engine.
//
//   DTR_SpritePack   - a loaded .dtrs file (opaque, owned by the app).
//   DTR_SpriteAsset  - one sprite inside a pack (opaque, borrowed; valid while the
//                      pack lives). Shared by many instances.
//   DTR_Sprite       - an instance DECLARED to a graphical context (opaque). Holds a
//                      world transform + animation/playback state and references an
//                      asset. Owned by the context.
//
// Rendering: the context's built-in billboard sampler reads the asset's grids,
// picks the stored angle nearest to the camera view (honoring the per-animation
// MIRROR flag) and the instance's current animation frame, and clips against the
// terrain zbuffer. Declare sprites once, then each frame call
// dtr_graphical_context_update (to advance playbacks) before
// dtr_graphical_context_render_frame (which draws all declared sprites).

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct DTR_GraphicalContext DTR_GraphicalContext;

typedef struct DTR_SpritePack  DTR_SpritePack;
typedef struct DTR_SpriteAsset DTR_SpriteAsset;
typedef struct DTR_Sprite      DTR_Sprite;

// Anchor of a sprite instance on its billboard (mirrors dtrs_pivot).
typedef enum DTR_SpritePivot
{
    DTR_SPRITE_PIVOT_CENTER = 0,
    DTR_SPRITE_PIVOT_FEET   = 1
} DTR_SpritePivot;

// ===========================================================================
// Pack (owned by the application)
// ===========================================================================

/**
* @brief Loads a .dtrs sprite pack. Free it with dtr_sprite_pack_destroy.
* @return The pack, or NULL on failure (missing / corrupt file).
*/
DTR_SpritePack* dtr_sprite_pack_load(const char* path);

/**
* @brief Frees a pack. Any DTR_SpriteAsset from it, and any DTR_Sprite instance
*        referencing those assets, become dangling -- remove/stop using them first.
*/
void dtr_sprite_pack_destroy(DTR_SpritePack* pack);

/**
* @brief Number of sprites in the pack.
*/
uint16_t dtr_sprite_pack_get_sprite_count(const DTR_SpritePack* pack);

/**
* @brief Borrowed asset handle for sprite `index` (NULL if out of range).
*/
DTR_SpriteAsset* dtr_sprite_pack_get_asset(DTR_SpritePack* pack, uint16_t index);

/**
* @brief Borrowed asset handle for the sprite named `name` (NULL if none).
*/
DTR_SpriteAsset* dtr_sprite_pack_find_asset(DTR_SpritePack* pack, const char* name);

/**
* @brief Reads an asset's texel size + animation count. Any out-param may be NULL.
*/
void dtr_sprite_asset_get_info(const DTR_SpriteAsset* asset,
                               uint16_t* out_width, uint16_t* out_height,
                               uint16_t* out_animation_count);

/**
* @brief Finds an animation of an asset by name (-1 if none).
*/
int dtr_sprite_asset_find_animation(const DTR_SpriteAsset* asset, const char* name);

// ===========================================================================
// Instances (declared to a graphical context)
// ===========================================================================

/**
* @brief Declares a sprite instance backed by `asset` to the context.
*
* The instance defaults to: position (0,0,0), animation 0 stopped on frame 0,
* visible, automatic view angle, and a world size derived from the asset's texel
* aspect ratio (height 16). Returns the instance, or NULL on error. Owned by the
* context (freed by dtr_graphical_context_remove_sprite or when the context dies).
*/
DTR_Sprite* dtr_graphical_context_add_sprite(DTR_GraphicalContext* context, DTR_SpriteAsset* asset);

/**
* @brief Removes and frees a sprite instance previously added to the context.
*/
void dtr_graphical_context_remove_sprite(DTR_GraphicalContext* context, DTR_Sprite* sprite);

/**
* @brief Advances all playing animations of the context's sprites by `dt` seconds.
*        Call once per frame before dtr_graphical_context_render_frame.
*/
void dtr_graphical_context_update(DTR_GraphicalContext* context, float dt);

// --- per-instance set / get ---
void dtr_sprite_set_position(DTR_Sprite* sprite, float x, float y, float z);
void dtr_sprite_get_position(const DTR_Sprite* sprite, float* out_x, float* out_y, float* out_z);
void dtr_sprite_set_size(DTR_Sprite* sprite, float width, float height);
void dtr_sprite_get_size(const DTR_Sprite* sprite, float* out_width, float* out_height);
void dtr_sprite_set_facing(DTR_Sprite* sprite, float facing_angle);
float dtr_sprite_get_facing(const DTR_Sprite* sprite);
void dtr_sprite_set_visible(DTR_Sprite* sprite, int visible);

/**
* @brief Selects the current animation and resets to frame 0 (stopped).
*/
void dtr_sprite_set_animation(DTR_Sprite* sprite, int animation);

/**
* @brief Sets the current frame (clamped to the animation's frame count).
*/
void dtr_sprite_set_frame(DTR_Sprite* sprite, uint16_t frame);

/**
* @brief Gets the currently displayed animation / frame. Out-params may be NULL.
*/
void dtr_sprite_get_animation(const DTR_Sprite* sprite, int* out_animation, uint16_t* out_frame);

/**
* @brief Starts engine-driven playback of `animation`. fps <= 0 uses the asset's
*        stored fps; loop != 0 loops (otherwise it stops on the last frame).
*        dtr_graphical_context_update advances it.
*/
void dtr_sprite_animation_start(DTR_Sprite* sprite, int animation, float fps, int loop);

/**
* @brief Stops playback (keeps the current frame).
*/
void dtr_sprite_animation_stop(DTR_Sprite* sprite);

/**
* @brief Overrides the view angle used to pick the directional frame. Pass a NaN to
*        restore automatic (camera-relative) selection.
*/
void dtr_sprite_set_angle_override(DTR_Sprite* sprite, float angle_or_nan);

#ifdef __cplusplus
}
#endif

#endif // DTR_SPRITE_H
