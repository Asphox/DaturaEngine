#ifndef DTR_SPRITE_HPP
#define DTR_SPRITE_HPP

// Engine-internal sprite types behind the opaque dtr_sprite.h handles.
// (Same "one object, two views" pattern as the rest of the engine: the C opaque
// DTR_SpritePack/DTR_SpriteAsset/DTR_Sprite ARE these C++ objects.)

#include <cmath>
#include <vector>

#include "dtrs/dtrs.h"

struct DTR_CSpritePack;

// One sprite within a pack (borrowed handle). Stored inside the pack so the
// address is stable for the pack's lifetime.
struct DTR_CSpriteAsset
{
    DTR_CSpritePack*    pack;
    uint16_t            sprite_index;
};

struct DTR_CSpritePack
{
    dtrs_pack*                       pack;      // owned (freed in dtr_sprite_pack_destroy)
    std::vector<DTR_CSpriteAsset>    assets;    // one per sprite, stable addresses
};

// A sprite instance declared to a graphical context.
struct DTR_CSprite
{
    const DTR_CSpriteAsset* asset = nullptr;

    // World transform.
    float x = 0.0f, y = 0.0f, z = 0.0f;
    float width = 16.0f, height = 16.0f;
    float facing = 0.0f;                 // world yaw the sprite "looks" toward

    // View-angle override (NaN = automatic, from the camera).
    float angle_override = NAN;

    // Animation / playback state.
    int      cur_anim = 0;
    uint16_t cur_frame = 0;
    bool     playing = false;
    bool     loop = false;
    float    fps = 0.0f;                 // effective playback fps (0 => none)
    float    accum = 0.0f;               // seconds accumulated toward the next frame

    bool     visible = true;
};

// Internal hooks used by dtr_graphical_context_render_frame (dtr.cpp): build the
// per-frame billboard list from the context's declared sprites and drive the
// pipeline's billboard stage.
struct DTR_GraphicalContext;
void dtr__render_context_sprites(DTR_GraphicalContext* context);

#endif // DTR_SPRITE_HPP
