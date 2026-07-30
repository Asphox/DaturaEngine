#include <iostream>
#include <thread>
#include <cmath>
#include <vector>
#include <array>

#include "dtr.h"          // engine + backend + event C API (windowing is internal now)
#include "dtr_camera.h"
#include "dtr_color.h"
#include "dtr_draw_command.h"
#include "dtrt/dtrt.h"

#include "voxtrot.hpp"

// This file is now purely the APPLICATION: it creates the engine, loads the
// scene, registers lifecycle/event callbacks holding the demo logic, and calls
// dtr_run(). All windowing/GPU/event handling lives inside the engine's default
// sokol backend (dtr_sokol_backend.cpp) behind the backend-agnostic API.

// Debug "reveal": SPACE toggles a slow-mo that presents only the first N draw
// commands (N grows each frame from 0 to the total, then loops). Purely a
// presentation throttle (dtr_graphical_context_set_draw_limit) -- neither the
// engine nor the draw-command buffer is affected.
static bool s_debug_slowmo = false;
static int  s_debug_reveal = 0;          // draw commands revealed this frame
static int  s_debug_reveal_step = 16;    // added per frame (H = -, J = +)

static constexpr uint32_t MAX_DRAW_COMMANDS_PER_RAY = 1080;

// --- FPS controls: ZQSD to move, mouse to look, R/F up/down ---
static constexpr float MOVE_SPEED       = 120.0f;   // units / SECOND (framerate independent)
static constexpr float MOUSE_SENS_YAW   = 0.0004f;  // yaw: radians per pixel
static constexpr float MOUSE_SENS_PITCH = 0.0015f;  // pitch (z_angle) per pixel
static constexpr float PITCH_LIMIT      = 1.5f;     // pitch clamp (z_angle)

// Application state. The sokol callbacks used to be C function pointers, hence a
// global; we keep it (passed as DTR_AppCallbacks::user_data) for the demo logic.
struct AppState
{
    DTR_Engine*           engine = nullptr;
    DTR_GraphicalContext* gc = nullptr;
    DTR_Camera*           camera = nullptr;
    DTR_TerrainMapVoxel   terrain_map = {};
    DTR_SpritePack*       sprite_pack = nullptr;
    DTR_Sprite*           runners[4] = { nullptr, nullptr, nullptr, nullptr };

    // Input: we keep our own key-state array (no polling API), updated in on_event.
    // Indexed by DTR_KeyCode (< DTR_KEY_MAX).
    std::array<bool, DTR_KEY_MAX> keys = {};
    bool  mouse_look_enabled = true;
    float mouse_dx_accum = 0.0f;   // relative mouse deltas accumulated since last frame
    float mouse_dy_accum = 0.0f;

    float sprite_orbit_t = 0.0f;
};
static AppState g_app;

// ------------------------------------------------------------------------------
// Unused-but-kept billboard custom-renderer demo (directional sprite emitting
// draw commands with per-row zbuffer occlusion). Not registered in the current
// flow (which uses .dtrs sprites), preserved for reference.
// ------------------------------------------------------------------------------
struct DirectionalSprite
{
    uint16_t width = 0;
    uint16_t height = 0;
    uint16_t num_directions = 0;   // N (>=1)
    std::vector<DTR_ColorRGBA8888> frames;
};

static DTR_ColorRGBA8888 hsv_to_rgba8888(float h_deg, float s, float v, uint8_t a)
{
    const float c = v * s;
    const float hp = h_deg / 60.0f;
    const float xq = c * (1.0f - fabsf(fmodf(hp, 2.0f) - 1.0f));
    float r = 0.f, g = 0.f, b = 0.f;
    if (hp < 1.f) { r = c; g = xq; }
    else if (hp < 2.f) { r = xq; g = c; }
    else if (hp < 3.f) { g = c; b = xq; }
    else if (hp < 4.f) { g = xq; b = c; }
    else if (hp < 5.f) { r = xq; b = c; }
    else { r = c; b = xq; }
    const float m = v - c;
    DTR_ColorRGBA8888 col;
    col.r = (uint8_t)((r + m) * 255.0f);
    col.g = (uint8_t)((g + m) * 255.0f);
    col.b = (uint8_t)((b + m) * 255.0f);
    col.a = a;
    return col;
}

static void make_test_directional_sprite(DirectionalSprite& out, uint16_t W, uint16_t H, uint16_t N)
{
    out.width = W; out.height = H; out.num_directions = N;
    DTR_ColorRGBA8888 transparent; transparent.rgba = 0; // a = 0
    out.frames.assign((size_t)N * W * H, transparent);

    const float cx = (W - 1) * 0.5f, cy = (H - 1) * 0.5f;
    const float radius = (W < H ? W : H) * 0.5f;
    for (uint16_t f = 0; f < N; ++f)
    {
        const DTR_ColorRGBA8888 base = hsv_to_rgba8888(360.0f * f / (float)N, 1.0f, 1.0f, 255);
        const uint16_t marker_u = (uint16_t)(((f + 0.5f) / (float)N) * W); // sweeping column
        for (uint16_t v = 0; v < H; ++v)
        {
            for (uint16_t u = 0; u < W; ++u)
            {
                const float du = u - cx, dv = v - cy;
                if (du * du + dv * dv > radius * radius)
                    continue; // outside disc => stays transparent
                DTR_ColorRGBA8888 col = base;
                if (u == marker_u) { col.r = 255; col.g = 255; col.b = 255; } // white marker
                col.a = 255;
                out.frames[((size_t)f * H + v) * W + u] = col;
            }
        }
    }
}

static inline void emit_sprite_span(DTR_GraphicalContext* gc, DTR_DrawCommand* dc,
                                    int x, int bot, int top, uint32_t rgba)
{
    if (top <= bot) return;
    uint32_t i;
    dtr_graphical_context_claim_draw_commands(gc, 1, &i);
    dc[i].type = DTR_DCT_FILLED_RECT;
    dc[i].filled_rect.left = (int16_t)x;
    dc[i].filled_rect.right = (int16_t)(x + 1);
    dc[i].filled_rect.bot = (int16_t)bot;
    dc[i].filled_rect.top = (int16_t)top;
    dc[i].filled_rect.color.rgba = rgba;
}

void render_sprite_billboard(DTR_ParamBillboardSpriteCustomRenderer* params)
{
    DTR_GraphicalContext* gc = params->graphical_context;
    uint16_t* zbuffer = dtr_graphical_context_get_zbuffer(gc);
    DTR_DrawCommand* draw_command = dtr_graphical_context_get_draw_command_buffer(gc);
    uint16_t width_resolution, height_resolution;
    dtr_graphical_context_get_render_resolution(gc, &width_resolution, &height_resolution);

    const DTR_BillboardSprite* sprite = params->billboard_sprite;
    const DirectionalSprite* dir = (const DirectionalSprite*)sprite->data;
    if (dir == nullptr || dir->frames.empty())
        return;
    const auto& si = params->sprite_info;
    const uint16_t W = dir->width, H = dir->height, N = dir->num_directions;

    int frame = 0;
    if (N > 1)
    {
        const float TWO_PI = 2.0f * (float)M_PI;
        frame = (int)lroundf(si.view_angle_from_facing / TWO_PI * (float)N) % (int)N;
        if (frame < 0) frame += N;
    }
    const DTR_ColorRGBA8888* frame_base = &dir->frames[(size_t)frame * W * H];

    const float inv_w_screen = 1.0f / (si.screen_right - si.screen_left);
    const float inv_h_screen = 1.0f / (si.screen_top - si.screen_bot);

    const int x0 = (int)fmaxf(0.0f, ceilf(si.screen_left));
    const int x1 = (int)fminf((float)width_resolution, ceilf(si.screen_right));
    const int row0 = (int)fmaxf(0.0f, ceilf(si.screen_bot));
    const int row1 = (int)fminf((float)height_resolution, ceilf(si.screen_top));

    for (int x = x0; x < x1; ++x)
    {
        const float fu = ((x + 0.5f) - si.screen_left) * inv_w_screen;
        int u = (int)(fu * W);
        if (u < 0) u = 0; else if (u >= W) u = W - 1;

        const uint32_t col_base = (uint32_t)x * height_resolution;

        bool run_open = false;
        int run_bot = 0;
        uint32_t run_rgba = 0;

        for (int row = row0; row < row1; ++row)
        {
            if (si.zbuffer_value >= zbuffer[col_base + row])
            {
                if (run_open) { emit_sprite_span(gc, draw_command, x, run_bot, row, run_rgba); run_open = false; }
                continue;
            }
            const float fb = ((row + 0.5f) - si.screen_bot) * inv_h_screen;
            int v = (int)((1.0f - fb) * H);
            if (v < 0) v = 0; else if (v >= H) v = H - 1;

            const DTR_ColorRGBA8888 texel = frame_base[(size_t)v * W + u];
            if (texel.a == 0)
            {
                if (run_open) { emit_sprite_span(gc, draw_command, x, run_bot, row, run_rgba); run_open = false; }
                continue;
            }
            if (run_open && texel.rgba == run_rgba)
                continue;
            if (run_open)
                emit_sprite_span(gc, draw_command, x, run_bot, row, run_rgba);
            run_open = true; run_bot = row; run_rgba = texel.rgba;
        }
        if (run_open)
            emit_sprite_span(gc, draw_command, x, run_bot, row1, run_rgba);
    }
}

// ------------------------------------------------------------------------------
// Application callbacks (registered on the engine via dtr_run)
// ------------------------------------------------------------------------------

// GPU + engine ready. Set the camera, declare the demo sprites, capture the mouse.
static void app_on_init(DTR_Engine* engine, void* user_data)
{
    AppState& app = *(AppState*)user_data;
    DTR_GraphicalContext* gc = dtr_engine_get_graphical_context(engine);
    app.gc = gc;
    app.camera = dtr_graphical_context_get_camera(gc);

    // Spawn: ground-level view facing +X to show the sprites (obstacle + sprites centered).
    const float map_h = (float)app.terrain_map.height;
    DTR_Camera* camera = app.camera;
    camera->x = 8.0f;
    camera->z = 0.5f * map_h;    // laterally centered (~64)
    camera->y = 14.0f;           // eye height above flat ground
    camera->x_angle = 0.f;
    camera->z_angle = -0.15f;    // slight downward tilt
    camera->y_angle = 0.f;       // facing +X (toward the obstacle and sprites)
    camera->render_distance = 4000;
    camera->fov = 3.1415f / 2.5f;
    camera->mipmap_aggressiveness = 2.0f;
    camera->fisheye_factor = 1.0f;
    camera->aspect_ratio = (float)WIDTH / (float)HEIGHT;

    // --- Demo sprites: loaded from demo.dtrs and declared to the context ---
    app.sprite_pack = dtr_sprite_pack_load("demo.dtrs");
    if (app.sprite_pack)
    {
        const float ground = 4.0f;   // flat surface of the demo terrain
        DTR_SpriteAsset* a_sphere = dtr_sprite_pack_find_asset(app.sprite_pack, "sphere");
        DTR_SpriteAsset* a_knight = dtr_sprite_pack_find_asset(app.sprite_pack, "knight");
        DTR_SpriteAsset* a_runner = dtr_sprite_pack_find_asset(app.sprite_pack, "runner");

        if (a_sphere)
        {
            DTR_Sprite* s = dtr_graphical_context_add_sprite(gc, a_sphere);
            dtr_sprite_set_size(s, 14.f, 14.f);
            dtr_sprite_set_position(s, 52.f, ground + 7.f, 50.f);
        }
        if (a_knight)
        {
            DTR_Sprite* s = dtr_graphical_context_add_sprite(gc, a_knight);
            dtr_sprite_set_size(s, 14.f, 20.f);
            dtr_sprite_set_position(s, 80.f, ground + 10.f, 78.f);
        }
        if (a_runner)
        {
            const int run_anim = dtr_sprite_asset_find_animation(a_runner, "run");
            for (int k = 0; k < 4; ++k)
            {
                app.runners[k] = dtr_graphical_context_add_sprite(gc, a_runner);
                dtr_sprite_set_size(app.runners[k], 14.f, 20.f);
                dtr_sprite_animation_start(app.runners[k], run_anim, 0.f, 1);
                dtr_sprite_set_frame(app.runners[k], (uint16_t)(k * 2));
            }
        }
    }
    else
    {
        std::cerr << "demo.dtrs introuvable : lance le generateur de sprites d'abord." << std::endl;
    }

    // Capture the mouse (relative deltas via MOUSE_MOVE events).
    app.mouse_look_enabled = true;
    dtr_set_mouse_locked(app.engine, 1);
}

// Start of frame: consume input, move the camera (dt-scaled), advance sprites.
static void app_on_frame_begin(DTR_Engine* engine, void* user_data)
{
    AppState& app = *(AppState*)user_data;
    DTR_GraphicalContext* gc = dtr_engine_get_graphical_context(engine);
    DTR_Camera* camera = app.camera;
    if (!camera) return;

    float dt = dtr_graphical_context_get_frame_dt(gc);
    if (dt > 0.1f) dt = 0.1f; // clamp big hitches / pauses

    // --- Mouse look (yaw = y_angle, pitch = z_angle) ---
    if (app.mouse_look_enabled)
    {
        camera->y_angle += app.mouse_dx_accum * MOUSE_SENS_YAW;
        camera->z_angle -= app.mouse_dy_accum * MOUSE_SENS_PITCH;
        if (camera->z_angle >  PITCH_LIMIT) camera->z_angle =  PITCH_LIMIT;
        if (camera->z_angle < -PITCH_LIMIT) camera->z_angle = -PITCH_LIMIT;
    }
    app.mouse_dx_accum = 0.0f;
    app.mouse_dy_accum = 0.0f;

    // SHIFT (either) : x3 movement boost.
    const bool speed_boost = app.keys[DTR_KEY_LEFT_SHIFT] || app.keys[DTR_KEY_RIGHT_SHIFT];
    const float move = MOVE_SPEED * dt * (speed_boost ? 3.0f : 1.0f);

    // Animate + orbit the runners around the obstacle.
    app.sprite_orbit_t += dt;
    {
        const float cxo = 64.0f, czo = 64.0f, rad = 22.0f;
        for (int k = 0; k < 4; ++k)
        {
            if (!app.runners[k]) continue;
            const float ang = app.sprite_orbit_t * 0.6f + (float)k * 1.5707963f;  // 90 deg apart
            dtr_sprite_set_position(app.runners[k], cxo + cosf(ang) * rad, 14.0f, czo + sinf(ang) * rad);
            dtr_sprite_set_facing(app.runners[k], ang + 1.5707963f);
        }
    }
    // Advance declared sprite animations before rendering.
    dtr_graphical_context_update(gc, dt);

    // --- Continuous ZQSD movement relative to the camera orientation ---
    const float fwd_cos = cosf(camera->y_angle);
    const float fwd_sin = sinf(camera->y_angle);
    if (app.keys[DTR_KEY_W]) { camera->x += fwd_cos * move; camera->z += fwd_sin * move; } // forward
    if (app.keys[DTR_KEY_S]) { camera->x -= fwd_cos * move; camera->z -= fwd_sin * move; } // back
    if (app.keys[DTR_KEY_A]) { camera->x += fwd_sin * move; camera->z -= fwd_cos * move; } // strafe left
    if (app.keys[DTR_KEY_D]) { camera->x -= fwd_sin * move; camera->z += fwd_cos * move; } // strafe right
    if (app.keys[DTR_KEY_R])   camera->y += move; // up
    if (app.keys[DTR_KEY_F])   camera->y -= move; // down

    // Experimental terrain follow (result unused: camera->y line stays commented).
    {
        const uint32_t pos_x_i = (uint32_t)pfmodf(camera->x, (float)app.terrain_map.width);
        const uint32_t pos_z_i = (uint32_t)pfmodf(camera->z, (float)app.terrain_map.height);
        int32_t follow_base = 0;
        const DTR_TerrainVoxelColumn* follow_col = dtr_terrain_column_at(&app.terrain_map, 0, pos_x_i, pos_z_i, &follow_base);
        const uint32_t index_voxel = follow_col->index_start_voxel;
        const float offset_height = (float)(follow_base + (int32_t)follow_col->height_offset);
        (void)index_voxel; (void)offset_height;
        //camera->y = fmaxf(app.terrain_map.voxel_pool[index_voxel].height + 20.0f + offset_height, camera->y);
    }

    // Slow-mo reveal: cap how many draw commands the backend presents this frame.
    dtr_graphical_context_set_draw_limit(gc, s_debug_slowmo ? (uint32_t)s_debug_reveal : UINT32_MAX);
}

// End of frame (after present): advance slow-mo reveal, print stats.
static void app_on_frame_end(DTR_Engine* engine, void* user_data)
{
    (void)user_data;
    DTR_GraphicalContext* gc = dtr_engine_get_graphical_context(engine);
    const uint32_t rects = dtr_graphical_context_get_frame_draw_command_count(gc);

    if (s_debug_slowmo)
    {
        if (rects < (uint32_t)s_debug_reveal)
            s_debug_reveal = 0;                 // fully revealed -> loop
        else
            s_debug_reveal += s_debug_reveal_step;
    }

    const float dt = dtr_graphical_context_get_frame_dt(gc);
    std::cout << "dt: " << dt * 1000.0f << " ms"
              << " | fps: " << (dt > 0.0f ? 1.0f / dt : 0.0f)
              << " | rects: " << rects
              << std::endl;
}

// Backend-agnostic input events.
static void app_on_event(const DTR_Event* e, DTR_Engine* engine, void* user_data)
{
    (void)engine;
    AppState& app = *(AppState*)user_data;
    switch (e->type)
    {
    case DTR_EVT_KEY_DOWN:
        if ((size_t)e->key_code < app.keys.size())
            app.keys[e->key_code] = true;
        if (!e->key_repeat)
        {
            switch (e->key_code)
            {
            case DTR_KEY_ESCAPE:
                // toggle mouse capture (to leave the window)
                app.mouse_look_enabled = !app.mouse_look_enabled;
                dtr_set_mouse_locked(app.engine, app.mouse_look_enabled ? 1 : 0);
                break;
            case DTR_KEY_0: if (app.camera) app.camera->fov += 0.2f; break;
            case DTR_KEY_9: if (app.camera) app.camera->fov -= 0.2f; break;
            case DTR_KEY_KP_MULTIPLY: if (app.camera) app.camera->fisheye_factor = 1.0f; break;
            case DTR_KEY_KP_DIVIDE:   if (app.camera) app.camera->fisheye_factor = 0.0f; break;
            case DTR_KEY_SPACE: s_debug_slowmo = !s_debug_slowmo; s_debug_reveal = 0; break;
            case DTR_KEY_H: s_debug_reveal_step = (s_debug_reveal_step > 1) ? s_debug_reveal_step / 2 : 1; break; // slower
            case DTR_KEY_J: s_debug_reveal_step *= 2; break;                                                       // faster
            default: break;
            }
        }
        break;
    case DTR_EVT_KEY_UP:
        if ((size_t)e->key_code < app.keys.size())
            app.keys[e->key_code] = false;
        break;
    case DTR_EVT_MOUSE_MOVE:
        // Relative deltas (valid even while the cursor is captured).
        app.mouse_dx_accum += e->mouse_dx;
        app.mouse_dy_accum += e->mouse_dy;
        break;
    default:
        break;
    }
}

int main(int argc, char* argv[])
{
    (void)argc; (void)argv;

    // The map is loaded exclusively from a .dtrt (v4 format only).
    const dtrt_result load_result = dtrt_load("dust2.dtrt", &g_app.terrain_map);
    if (load_result != DTRT_OK)
    {
        std::cerr << "Impossible de charger dust2.dtrt (code " << (int)load_result << ")." << std::endl;
        return 1;
    }

    g_app.engine = dtr_create_engine();
    if (!g_app.engine)
    {
        std::cerr << "dtr_create_engine a echoue." << std::endl;
        dtrt_free_loaded_map(&g_app.terrain_map);
        return 1;
    }
    g_app.gc = dtr_engine_get_graphical_context(g_app.engine);

    // The frame step rasterizes this terrain each frame.
    dtr_graphical_context_set_terrain(g_app.gc, &g_app.terrain_map, MAX_DRAW_COMMANDS_PER_RAY);

    intptr_t worker_count = std::thread::hardware_concurrency();
    dtr_engine_set_option(g_app.engine, DTR_ENGINE_OPTION_TERRAIN_RENDERER_WORKER_COUNT, (void*)worker_count);

    DTR_AppCallbacks callbacks = {};
    callbacks.on_init        = app_on_init;
    callbacks.on_frame_begin = app_on_frame_begin;
    callbacks.on_frame_end   = app_on_frame_end;
    callbacks.on_event       = app_on_event;
    callbacks.user_data      = &g_app;

    DTR_WindowConfig window = {};
    window.width         = WIDTH;
    window.height        = HEIGHT;
    window.render_width  = WIDTH;    // fixed internal render resolution
    window.render_height = HEIGHT;
    window.title         = "Voxtrot !";
    window.high_dpi      = 0;        // framebuffer = window size (render space is fixed WIDTH x HEIGHT)
    window.sample_count  = 1;
    window.vsync         = 0;
    window.fullscreen    = 0;

    // Blocks until the window is closed (default backend = sokol/D3D11).
    dtr_run(g_app.engine, &window, &callbacks);

    // Teardown: engine first (frees the sprites borrowing the pack assets), then
    // the pack, then the loaded map.
    dtr_destroy_engine(g_app.engine);
    if (g_app.sprite_pack) dtr_sprite_pack_destroy(g_app.sprite_pack);
    dtrt_free_loaded_map(&g_app.terrain_map);
    return 0;
}
