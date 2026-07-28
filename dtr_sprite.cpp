// dtr_sprite.cpp - engine sprite management (see dtr_sprite.h) + the built-in
// billboard sampler that draws a .dtrs asset. The C opaque handles are these C++
// objects (dtr_sprite.hpp), same as the rest of the engine's C/C++ facade.

#include "dtr_sprite.h"
#include "dtr_sprite.hpp"
#include "dtr_graphical_context.hpp"

#include "dtr.h"                              // graphical-context C API (zbuffer, claim, ...)
#include "dtr_billboard_sprite_renderer.h"   // DTR_BillboardSprite + param structs
#include "dtr_draw_command.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// ===========================================================================
// Built-in billboard sampler
// ===========================================================================

// Per-screen-row horizontal-fusion index (one slot per bottom row): remembers the
// last command emitted at a given bottom row so the next column can widen it instead
// of emitting a new one. A per-sprite `gen` stamp scopes it to the current sampler
// call (no clearing between sprites, no false matches); geometry is re-checked.
typedef struct
{
    DTR_DrawCommand*    cmd;    // last command written at this bottom row
    int                 col;    // its column x; merge only if == current x - 1
    uint32_t            gen;    // sampler-call stamp
} DTR_SpriteHFusionSlot;

// Emit a 1px-wide vertical span [bot, top) of color rgba at column x, fusing it into
// the previous column's identical span (same bot/top/color, adjacent) when possible.
// `hidx` may be NULL (fusion disabled) -> always emits a fresh command.
static inline void emit_span(DTR_GraphicalContext* gc, DTR_DrawCommand* dc,
                             DTR_SpriteHFusionSlot* hidx, uint32_t gen,
                             int x, int bot, int top, uint32_t rgba)
{
    if (top <= bot)
        return;

    if (hidx)
    {
        DTR_SpriteHFusionSlot* slot = &hidx[bot];
        if (slot->gen == gen && slot->col == x - 1)
        {
            DTR_DrawCommand* c = slot->cmd;
            if (c->filled_rect.right == (int16_t)x &&
                c->filled_rect.bot   == (int16_t)bot &&
                c->filled_rect.top   == (int16_t)top &&
                c->filled_rect.color.rgba == rgba)
            {
                c->filled_rect.right = (int16_t)(x + 1);   // widen across this column
                slot->col = x;
                return;
            }
        }
    }

    uint32_t i;
    if (dtr_graphical_context_claim_draw_commands(gc, 1, &i) != DTR_ESuccess)
        return;
    dc[i].type = DTR_DCT_FILLED_RECT;
    dc[i].filled_rect.left  = (int16_t)x;
    dc[i].filled_rect.right = (int16_t)(x + 1);
    dc[i].filled_rect.bot   = (int16_t)bot;
    dc[i].filled_rect.top   = (int16_t)top;
    dc[i].filled_rect.color.rgba = rgba;

    if (hidx)
    {
        DTR_SpriteHFusionSlot* slot = &hidx[bot];
        slot->cmd = &dc[i];
        slot->col = x;
        slot->gen = gen;
    }
}

// custom_renderer for the per-frame DTR_BillboardSprite list built below. The
// projection (screen rect, zbuffer value, view angle) is already done by
// dtr_billboard_sprite_renderer; here we pick the directional frame from the
// instance's animation state, sample the .dtrs grid, and clip against the terrain.
static void dtr__sprite_sampler(DTR_ParamBillboardSpriteCustomRenderer* params)
{
    DTR_GraphicalContext* gc = params->graphical_context;
    const DTR_CSprite* sp = (const DTR_CSprite*)params->billboard_sprite->data;
    if (!sp || !sp->asset)
        return;

    dtrs_pack* pack = sp->asset->pack->pack;
    const uint16_t sidx = sp->asset->sprite_index;

    uint16_t W = 0, H = 0, na = 0;
    dtrs_sprite_get_info(pack, sidx, &W, &H, &na, nullptr);
    if (na == 0 || sp->cur_anim < 0 || sp->cur_anim >= (int)na)
        return;
    const uint16_t anim = (uint16_t)sp->cur_anim;

    uint16_t frames = 0, angles = 0; uint32_t flags = 0;
    dtrs_animation_get_info(pack, sidx, anim, &frames, &angles, nullptr, &flags);
    if (frames == 0 || angles == 0)
        return;
    uint16_t frame = sp->cur_frame;
    if (frame >= frames) frame = (uint16_t)(frames - 1);

    // --- pick the stored angle nearest the view direction (mirror-aware) ---
    const float TWO_PI = 2.0f * (float)M_PI;
    float view = sp->angle_override;
    if (std::isnan(view))
        view = params->sprite_info.view_angle_from_facing;
    view -= TWO_PI * floorf(view / TWO_PI);              // normalize to [0, 2pi)

    uint16_t a = 0;
    int flip = 0;
    if (flags & DTRS_ANIM_FLAG_MIRROR)
    {
        // Stored angles cover the half-turn [0, pi); mirror horizontally for the rest.
        float fold = view;
        if (fold > (float)M_PI) { fold = TWO_PI - fold; flip = 1; }
        int ai = (int)lroundf(fold / (float)M_PI * (float)angles);
        if (ai < 0) ai = 0; else if (ai >= (int)angles) ai = angles - 1;
        a = (uint16_t)ai;
    }
    else
    {
        int ai = (int)lroundf(view / TWO_PI * (float)angles) % (int)angles;
        if (ai < 0) ai += angles;
        a = (uint16_t)ai;
    }

    // Decode the picked grid's column/voxel pool into a thread-local RGBA8888 scratch
    // (grown on demand, never freed). The stored format keeps only deduplicated columns
    // resident; we expand one grid at a time here, so peak RAM stays tiny.
    static thread_local DTR_ColorRGBA8888* tls_grid = nullptr;
    static thread_local size_t tls_grid_cap = 0;
    const size_t grid_texels = (size_t)W * (size_t)H;
    if (tls_grid_cap < grid_texels)
    {
        DTR_ColorRGBA8888* grown = (DTR_ColorRGBA8888*)realloc(tls_grid, grid_texels * sizeof(DTR_ColorRGBA8888));
        if (!grown)
            return;
        tls_grid = grown; tls_grid_cap = grid_texels;
    }
    if (dtrs_animation_decode_grid(pack, sidx, anim, frame, a, tls_grid) != DTRS_OK)
        return;
    const DTR_ColorRGBA8888* frame_base = tls_grid;

    // --- rasterize the billboard, clipped column-by-column against the zbuffer ---
    uint16_t wres = 0, hres = 0;
    dtr_graphical_context_get_render_resolution(gc, &wres, &hres);
    uint16_t* zbuffer = dtr_graphical_context_get_zbuffer(gc);
    DTR_DrawCommand* draw_command = dtr_graphical_context_get_draw_command_buffer(gc);

    // Horizontal-fusion index: thread-local, grown on demand (never freed), one slot
    // per screen row. Bumping `gen` each sampler call scopes it to this sprite without
    // re-clearing the array. If allocation fails, fusion is simply disabled.
    static thread_local DTR_SpriteHFusionSlot* tls_hidx = nullptr;
    static thread_local uint32_t tls_hidx_cap = 0;
    static thread_local uint32_t tls_hidx_gen = 0;
    if (tls_hidx_cap < hres)
    {
        DTR_SpriteHFusionSlot* grown = (DTR_SpriteHFusionSlot*)realloc(tls_hidx, (size_t)hres * sizeof(DTR_SpriteHFusionSlot));
        if (grown) { tls_hidx = grown; tls_hidx_cap = hres; memset(tls_hidx, 0, (size_t)hres * sizeof(DTR_SpriteHFusionSlot)); tls_hidx_gen = 0; }
    }
    DTR_SpriteHFusionSlot* hidx = (tls_hidx_cap >= hres) ? tls_hidx : nullptr;
    uint32_t gen = 0;
    if (hidx)
    {
        if (++tls_hidx_gen == 0) { memset(hidx, 0, (size_t)tls_hidx_cap * sizeof(DTR_SpriteHFusionSlot)); tls_hidx_gen = 1; }
        gen = tls_hidx_gen;
    }

    const auto& si = params->sprite_info;
    const float inv_w_screen = 1.0f / (si.screen_right - si.screen_left);
    const float inv_h_screen = 1.0f / (si.screen_top - si.screen_bot);   // top > bot

    const int x0   = (int)fmaxf(0.0f, ceilf(si.screen_left));
    const int x1   = (int)fminf((float)wres, ceilf(si.screen_right));
    const int row0 = (int)fmaxf(0.0f, ceilf(si.screen_bot));
    const int row1 = (int)fminf((float)hres, ceilf(si.screen_top));

    for (int x = x0; x < x1; ++x)
    {
        const float fu = ((x + 0.5f) - si.screen_left) * inv_w_screen;
        int u = (int)(fu * W);
        if (u < 0) u = 0; else if (u >= W) u = W - 1;
        if (flip) u = W - 1 - u;                     // mirrored half-turn

        const uint32_t col_base = (uint32_t)x * hres;

        bool run_open = false;
        int run_bot = 0;
        uint32_t run_rgba = 0;

        for (int row = row0; row < row1; ++row)
        {
            // Occlusion test against whatever is already closer here: the terrain, AND
            // any earlier sprite this frame (we write our depth below), so sprites
            // occlude each other correctly regardless of draw order.
            if (si.zbuffer_value >= zbuffer[col_base + row])
            {
                if (run_open) { emit_span(gc, draw_command, hidx, gen, x, run_bot, row, run_rgba); run_open = false; }
                continue;
            }
            const float fb = ((row + 0.5f) - si.screen_bot) * inv_h_screen; // 0 bottom .. 1 top
            int v = (int)((1.0f - fb) * H);                  // flip: screen-top -> texture v=0
            if (v < 0) v = 0; else if (v >= H) v = H - 1;

            const DTR_ColorRGBA8888 texel = frame_base[(size_t)v * W + u];
            if (texel.a == 0)                                // transparent -> gap
            {
                if (run_open) { emit_span(gc, draw_command, hidx, gen, x, run_bot, row, run_rgba); run_open = false; }
                continue;
            }
            // This pixel is drawn: claim it in the zbuffer so nearer/farther sprites
            // drawn later resolve against it (write only where opaque = cutout mask).
            zbuffer[col_base + row] = si.zbuffer_value;
            if (run_open && texel.rgba == run_rgba)
                continue;
            if (run_open)
                emit_span(gc, draw_command, hidx, gen, x, run_bot, row, run_rgba);
            run_open = true; run_bot = row; run_rgba = texel.rgba;
        }
        if (run_open)
            emit_span(gc, draw_command, hidx, gen, x, run_bot, row1, run_rgba);
    }
}

// Build the per-frame billboard list from the context's declared sprites and run
// the pipeline's billboard stage over it. Called by render_frame (dtr.cpp).
void dtr__render_context_sprites(DTR_GraphicalContext* context)
{
    DTR_CGraphicalContext* ctx = reinterpret_cast<DTR_CGraphicalContext*>(context);
    std::vector<DTR_CSprite*>& sprites = ctx->sprites();
    if (sprites.empty())
        return;

    DTR_GraphicalPipeline* pipeline = dtr_graphical_context_get_graphical_pipeline(context);
    if (!pipeline || pipeline->billboard_sprite_renderer == nullptr)
        return;

    std::vector<DTR_BillboardSprite> billboards;
    billboards.reserve(sprites.size());
    for (DTR_CSprite* s : sprites)
    {
        if (!s->visible || !s->asset)
            continue;
        DTR_BillboardSprite b;
        b.x = s->x; b.y = s->y; b.z = s->z;
        b.width = s->width; b.height = s->height;
        b.custom_renderer = &dtr__sprite_sampler;
        b.data = s;
        b.facing_angle = s->facing;
        billboards.push_back(b);
    }
    if (billboards.empty())
        return;

    DTR_ParamBillboardSpritesRenderer p;
    p.graphical_context = context;
    p.billboard_sprites = billboards.data();
    p.nb_billboard_sprites = (uint32_t)billboards.size();
    pipeline->billboard_sprite_renderer(&p);
}

// ===========================================================================
// C API : packs / assets
// ===========================================================================

extern "C" {

DTR_SpritePack* dtr_sprite_pack_load(const char* path)
{
    if (!path)
        return nullptr;
    dtrs_pack* dp = nullptr;
    if (dtrs_load(path, &dp) != DTRS_OK)
        return nullptr;

    DTR_CSpritePack* cp = new (std::nothrow) DTR_CSpritePack();
    if (!cp) { dtrs_free_pack(dp); return nullptr; }
    cp->pack = dp;
    const uint16_t n = dtrs_pack_sprite_count(dp);
    cp->assets.reserve(n);
    for (uint16_t i = 0; i < n; ++i)
    {
        DTR_CSpriteAsset a;
        a.pack = cp;
        a.sprite_index = i;
        cp->assets.push_back(a);
    }
    return reinterpret_cast<DTR_SpritePack*>(cp);
}

void dtr_sprite_pack_destroy(DTR_SpritePack* pack)
{
    if (!pack)
        return;
    DTR_CSpritePack* cp = reinterpret_cast<DTR_CSpritePack*>(pack);
    dtrs_free_pack(cp->pack);
    delete cp;
}

uint16_t dtr_sprite_pack_get_sprite_count(const DTR_SpritePack* pack)
{
    if (!pack)
        return 0;
    const DTR_CSpritePack* cp = reinterpret_cast<const DTR_CSpritePack*>(pack);
    return dtrs_pack_sprite_count(cp->pack);
}

DTR_SpriteAsset* dtr_sprite_pack_get_asset(DTR_SpritePack* pack, uint16_t index)
{
    if (!pack)
        return nullptr;
    DTR_CSpritePack* cp = reinterpret_cast<DTR_CSpritePack*>(pack);
    if (index >= cp->assets.size())
        return nullptr;
    return reinterpret_cast<DTR_SpriteAsset*>(&cp->assets[index]);
}

DTR_SpriteAsset* dtr_sprite_pack_find_asset(DTR_SpritePack* pack, const char* name)
{
    if (!pack)
        return nullptr;
    DTR_CSpritePack* cp = reinterpret_cast<DTR_CSpritePack*>(pack);
    const int i = dtrs_pack_find_sprite(cp->pack, name);
    if (i < 0)
        return nullptr;
    return reinterpret_cast<DTR_SpriteAsset*>(&cp->assets[(uint16_t)i]);
}

void dtr_sprite_asset_get_info(const DTR_SpriteAsset* asset,
                               uint16_t* out_width, uint16_t* out_height,
                               uint16_t* out_animation_count)
{
    if (!asset)
        return;
    const DTR_CSpriteAsset* a = reinterpret_cast<const DTR_CSpriteAsset*>(asset);
    dtrs_sprite_get_info(a->pack->pack, a->sprite_index, out_width, out_height, out_animation_count, nullptr);
}

int dtr_sprite_asset_find_animation(const DTR_SpriteAsset* asset, const char* name)
{
    if (!asset)
        return -1;
    const DTR_CSpriteAsset* a = reinterpret_cast<const DTR_CSpriteAsset*>(asset);
    return dtrs_sprite_find_animation(a->pack->pack, a->sprite_index, name);
}

// ===========================================================================
// C API : instances
// ===========================================================================

DTR_Sprite* dtr_graphical_context_add_sprite(DTR_GraphicalContext* context, DTR_SpriteAsset* asset)
{
    if (!context || !asset)
        return nullptr;
    DTR_CGraphicalContext* ctx = reinterpret_cast<DTR_CGraphicalContext*>(context);
    DTR_CSpriteAsset* a = reinterpret_cast<DTR_CSpriteAsset*>(asset);
    DTR_CSprite* s = ctx->add_sprite(a);
    if (!s)
        return nullptr;
    // Default world size from the asset's texel aspect ratio (height 16).
    uint16_t W = 0, H = 0;
    dtrs_sprite_get_info(a->pack->pack, a->sprite_index, &W, &H, nullptr, nullptr);
    if (H > 0) { s->height = 16.0f; s->width = 16.0f * (float)W / (float)H; }
    return reinterpret_cast<DTR_Sprite*>(s);
}

void dtr_graphical_context_remove_sprite(DTR_GraphicalContext* context, DTR_Sprite* sprite)
{
    if (!context || !sprite)
        return;
    reinterpret_cast<DTR_CGraphicalContext*>(context)->remove_sprite(reinterpret_cast<DTR_CSprite*>(sprite));
}

void dtr_graphical_context_update(DTR_GraphicalContext* context, float dt)
{
    if (!context)
        return;
    DTR_CGraphicalContext* ctx = reinterpret_cast<DTR_CGraphicalContext*>(context);
    for (DTR_CSprite* s : ctx->sprites())
    {
        if (!s->playing || !s->asset || s->fps <= 0.0f)
            continue;
        dtrs_pack* pack = s->asset->pack->pack;
        uint16_t frames = 0, angles = 0;
        if (dtrs_animation_get_info(pack, s->asset->sprite_index, (uint16_t)s->cur_anim,
                                    &frames, &angles, nullptr, nullptr) != DTRS_OK)
            continue;
        if (frames <= 1)
            continue;
        s->accum += dt;
        const float spf = 1.0f / s->fps;
        while (s->accum >= spf)
        {
            s->accum -= spf;
            if (s->cur_frame + 1 < frames)
                s->cur_frame++;
            else if (s->loop)
                s->cur_frame = 0;
            else { s->playing = false; s->accum = 0.0f; break; }
        }
    }
}

void dtr_sprite_set_position(DTR_Sprite* sprite, float x, float y, float z)
{
    if (!sprite) return;
    DTR_CSprite* s = reinterpret_cast<DTR_CSprite*>(sprite);
    s->x = x; s->y = y; s->z = z;
}

void dtr_sprite_get_position(const DTR_Sprite* sprite, float* out_x, float* out_y, float* out_z)
{
    if (!sprite) return;
    const DTR_CSprite* s = reinterpret_cast<const DTR_CSprite*>(sprite);
    if (out_x) *out_x = s->x;
    if (out_y) *out_y = s->y;
    if (out_z) *out_z = s->z;
}

void dtr_sprite_set_size(DTR_Sprite* sprite, float width, float height)
{
    if (!sprite) return;
    DTR_CSprite* s = reinterpret_cast<DTR_CSprite*>(sprite);
    s->width = width; s->height = height;
}

void dtr_sprite_get_size(const DTR_Sprite* sprite, float* out_width, float* out_height)
{
    if (!sprite) return;
    const DTR_CSprite* s = reinterpret_cast<const DTR_CSprite*>(sprite);
    if (out_width)  *out_width  = s->width;
    if (out_height) *out_height = s->height;
}

void dtr_sprite_set_facing(DTR_Sprite* sprite, float facing_angle)
{
    if (!sprite) return;
    reinterpret_cast<DTR_CSprite*>(sprite)->facing = facing_angle;
}

float dtr_sprite_get_facing(const DTR_Sprite* sprite)
{
    return sprite ? reinterpret_cast<const DTR_CSprite*>(sprite)->facing : 0.0f;
}

void dtr_sprite_set_visible(DTR_Sprite* sprite, int visible)
{
    if (!sprite) return;
    reinterpret_cast<DTR_CSprite*>(sprite)->visible = (visible != 0);
}

void dtr_sprite_set_animation(DTR_Sprite* sprite, int animation)
{
    if (!sprite) return;
    DTR_CSprite* s = reinterpret_cast<DTR_CSprite*>(sprite);
    s->cur_anim = animation;
    s->cur_frame = 0;
    s->playing = false;
    s->accum = 0.0f;
}

void dtr_sprite_set_frame(DTR_Sprite* sprite, uint16_t frame)
{
    if (!sprite) return;
    DTR_CSprite* s = reinterpret_cast<DTR_CSprite*>(sprite);
    uint16_t frames = 0, angles = 0;
    if (s->asset &&
        dtrs_animation_get_info(s->asset->pack->pack, s->asset->sprite_index, (uint16_t)s->cur_anim,
                                &frames, &angles, nullptr, nullptr) == DTRS_OK &&
        frames > 0 && frame >= frames)
        frame = (uint16_t)(frames - 1);
    s->cur_frame = frame;
}

void dtr_sprite_get_animation(const DTR_Sprite* sprite, int* out_animation, uint16_t* out_frame)
{
    if (!sprite) return;
    const DTR_CSprite* s = reinterpret_cast<const DTR_CSprite*>(sprite);
    if (out_animation) *out_animation = s->cur_anim;
    if (out_frame)     *out_frame     = s->cur_frame;
}

void dtr_sprite_animation_start(DTR_Sprite* sprite, int animation, float fps, int loop)
{
    if (!sprite) return;
    DTR_CSprite* s = reinterpret_cast<DTR_CSprite*>(sprite);
    s->cur_anim = animation;
    s->cur_frame = 0;
    s->accum = 0.0f;
    s->loop = (loop != 0);

    float use_fps = fps;
    if (use_fps <= 0.0f && s->asset)          // fall back to the asset's stored fps
    {
        float afps = 0.0f;
        if (dtrs_animation_get_info(s->asset->pack->pack, s->asset->sprite_index, (uint16_t)animation,
                                    nullptr, nullptr, &afps, nullptr) == DTRS_OK)
            use_fps = afps;
    }
    s->fps = use_fps;
    s->playing = (use_fps > 0.0f);
}

void dtr_sprite_animation_stop(DTR_Sprite* sprite)
{
    if (!sprite) return;
    reinterpret_cast<DTR_CSprite*>(sprite)->playing = false;
}

void dtr_sprite_set_angle_override(DTR_Sprite* sprite, float angle_or_nan)
{
    if (!sprite) return;
    reinterpret_cast<DTR_CSprite*>(sprite)->angle_override = angle_or_nan;
}

} // extern "C"
