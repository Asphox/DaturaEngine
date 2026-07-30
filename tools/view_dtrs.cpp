// view_dtrs.cpp - a small standalone Sokol viewer for a .dtrs sprite pack.
//
// Loads a .dtrs (default "demo.dtrs", or argv[1]) and shows, for every sprite /
// animation:
//   - a LIVE preview that rotates through the stored angles and plays the frames
//     at the animation's fps (so you can eyeball the rotation + the animation);
//   - a CONTACT SHEET of every (frame x angle) grid.
// Transparent texels show the dark checker background. Scroll with the mouse wheel
// or the up/down arrows, Esc to quit.
//
// NOTE: this viewer used to be an SFML app; it was ported to Sokol (D3D11) to drop
// the SFML dependency. Text labels (sprite/anim names) were removed in the port
// (they were already optional under SFML). To re-add them, vendor sokol_debugtext.h
// and draw with sdtx_* inside the pass.
//
// Build (from the repo root, in a VS 2022 x64 developer prompt) - no external libs
// to link, Sokol pulls in d3d11/dxgi/etc. via #pragma comment(lib); d3dcompiler_47.dll
// (Windows SDK) is loaded on demand to compile the HLSL:
//   cl /nologo /O2 /EHsc /std:c++20 /MD /I . /I ThirdParties\sokol /I ThirdParties\zstd\lib ^
//      tools\view_dtrs.cpp dtrs\dtrs.c ThirdParties\zstd\zstd_unity.c /Fe:view_dtrs.exe

#define SOKOL_IMPL
#define SOKOL_D3D11
#define SOKOL_WIN32_FORCE_MAIN   // console-friendly entry point (see dtr_sokol_impl.c)
#include "sokol_log.h"
#include "sokol_app.h"
#include "sokol_gfx.h"
#include "sokol_glue.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "dtrs/dtrs.h"

namespace {

constexpr int WIN_W = 1500;
constexpr int WIN_H = 900;

struct ColVertex { float x, y; std::uint32_t rgba; };   // fonds unis (POSITION + COLOR/UBYTE4N)
struct TexVertex { float x, y, u, v; };                 // sprites texturés (POSITION + TEXCOORD)
struct VsParams  { float scale_x, scale_y, pad0, pad1; };

inline std::uint32_t rgba8(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a = 255)
{
    return (std::uint32_t)r | ((std::uint32_t)g << 8) | ((std::uint32_t)b << 16) | ((std::uint32_t)a << 24);
}

// One animation's worth of grids (frame x angle), plus its meta.
struct AnimView
{
    std::string spriteName;
    std::string animName;
    std::uint16_t W = 0, H = 0, frames = 0, angles = 0;
    float fps = 0.0f;
    std::uint32_t flags = 0;
    std::size_t texStart = 0;   // index into g.views/g.images of grid (f=0, a=0)
};

std::size_t texIndex(const AnimView& v, std::uint16_t f, std::uint16_t a)
{
    return v.texStart + (std::size_t)f * v.angles + a;
}

// HLSL (D3D11). VS partagé : pixels écran (origine haut-gauche, y vers le bas) -> NDC.
const char* VS_COL = R"(
cbuffer vs_params : register(b0) { float4 scale; };
struct vs_in  { float2 pos : POSITION; float4 color : COLOR; };
struct vs_out { float4 color : COLOR0; float4 pos : SV_Position; };
vs_out main(vs_in inp) {
    vs_out o;
    o.pos = float4(inp.pos.x * scale.x - 1.0, 1.0 - inp.pos.y * scale.y, 0.0, 1.0);
    o.color = inp.color;
    return o;
}
)";
const char* FS_COL = R"(
float4 main(float4 color : COLOR0) : SV_Target { return color; }
)";

const char* VS_TEX = R"(
cbuffer vs_params : register(b0) { float4 scale; };
struct vs_in  { float2 pos : POSITION; float2 uv : TEXCOORD0; };
struct vs_out { float2 uv : TEXCOORD0; float4 pos : SV_Position; };
vs_out main(vs_in inp) {
    vs_out o;
    o.pos = float4(inp.pos.x * scale.x - 1.0, 1.0 - inp.pos.y * scale.y, 0.0, 1.0);
    o.uv = inp.uv;
    return o;
}
)";
const char* FS_TEX = R"(
Texture2D tex : register(t0);
SamplerState smp : register(s0);
float4 main(float2 uv : TEXCOORD0) : SV_Target { return tex.Sample(smp, uv); }
)";

struct App
{
    dtrs_pack* pack = nullptr;
    std::string path;

    std::vector<AnimView> anims;
    std::vector<sg_image> images;
    std::vector<sg_view>  views;
    sg_sampler sampler = {};

    sg_pipeline pip_col = {};
    sg_pipeline pip_tex = {};
    sg_buffer   vb_col = {};   // fonds : update complet une fois par frame
    sg_buffer   vb_tex = {};   // sprites : append par quad
    sg_pass_action pass_action = {};

    std::vector<ColVertex> colVerts;
    struct TexDraw { int offset; sg_view view; };
    std::vector<TexDraw> texDraws;

    float scrollY = 0.0f;
    float contentHeight = 0.0f;
    std::chrono::steady_clock::time_point t0;
};
App g;

// Plafonds des vertex buffers stream (dimensionnés après lecture du pack, cf. init).
size_t s_col_cap = 0;
size_t s_tex_cap = 0;

void addColQuad(float x, float y, float w, float h, std::uint32_t rgba)
{
    if (g.colVerts.size() + 6 > s_col_cap) return;
    const ColVertex tl{ x,     y,     rgba };
    const ColVertex tr{ x + w, y,     rgba };
    const ColVertex bl{ x,     y + h, rgba };
    const ColVertex br{ x + w, y + h, rgba };
    g.colVerts.push_back(tl); g.colVerts.push_back(tr); g.colVerts.push_back(bl);
    g.colVerts.push_back(bl); g.colVerts.push_back(tr); g.colVerts.push_back(br);
}

// Append d'un quad texturé AVANT le pass (sg_append_buffer interdit pendant un pass).
// uv : (0,0) = coin haut-gauche du grid (v=0 = ligne du haut, comme les données).
void addTexQuad(float x, float y, float w, float h, sg_view view)
{
    static size_t appended = 0;   // suivi grossier pour le garde-fou (reset chaque frame)
    if (appended + 6 > s_tex_cap) return;
    const TexVertex tl{ x,     y,     0.0f, 0.0f };
    const TexVertex tr{ x + w, y,     1.0f, 0.0f };
    const TexVertex bl{ x,     y + h, 0.0f, 1.0f };
    const TexVertex br{ x + w, y + h, 1.0f, 1.0f };
    const TexVertex quad[6] = { tl, tr, bl, bl, tr, br };
    sg_range r; r.ptr = quad; r.size = sizeof(quad);
    const int off = sg_append_buffer(g.vb_tex, &r);
    g.texDraws.push_back({ off, view });
    appended += 6;
    if (g.texDraws.size() == 1) appended = 6;   // (borne : l'append interne repart de 0 à chaque frame)
}

} // namespace

static void init_cb(void)
{
    sg_desc d = {};
    d.environment = sglue_environment();
    d.logger.func = slog_func;
    sg_setup(&d);

    // Compte les grids pour dimensionner les buffers/textures, puis crée une texture
    // + une vue par grid et enregistre une AnimView par animation.
    std::size_t total_grids = 0;
    for (std::uint16_t s = 0; s < dtrs_pack_sprite_count(g.pack); s++)
    {
        std::uint16_t na = 0;
        dtrs_sprite_get_info(g.pack, s, nullptr, nullptr, &na, nullptr);
        for (std::uint16_t a = 0; a < na; a++)
        {
            std::uint16_t fc = 0, ac = 0;
            dtrs_animation_get_info(g.pack, s, a, &fc, &ac, nullptr, nullptr);
            total_grids += (std::size_t)fc * ac;
        }
    }
    g.images.reserve(total_grids);
    g.views.reserve(total_grids);

    std::size_t anim_count = 0;
    for (std::uint16_t s = 0; s < dtrs_pack_sprite_count(g.pack); s++)
    {
        std::uint16_t W = 0, H = 0, na = 0;
        dtrs_sprite_get_info(g.pack, s, &W, &H, &na, nullptr);
        const char* sname = dtrs_pack_sprite_name(g.pack, s);

        for (std::uint16_t a = 0; a < na; a++)
        {
            AnimView v;
            v.spriteName = sname ? sname : "(unnamed)";
            const char* aname = dtrs_animation_name(g.pack, s, a);
            v.animName = aname ? aname : "(unnamed)";
            v.W = W; v.H = H;
            dtrs_animation_get_info(g.pack, s, a, &v.frames, &v.angles, &v.fps, &v.flags);
            v.texStart = g.images.size();

            std::vector<DTR_ColorRGBA8888> px((std::size_t)W * H);
            for (std::uint16_t f = 0; f < v.frames; f++)
                for (std::uint16_t ang = 0; ang < v.angles; ang++)
                {
                    dtrs_animation_decode_grid(g.pack, s, a, f, ang, px.data());

                    sg_image_desc id = {};
                    id.width = W;
                    id.height = H;
                    id.pixel_format = SG_PIXELFORMAT_RGBA8;   // octets r,g,b,a = layout DTR_ColorRGBA8888
                    id.data.mip_levels[0].ptr = px.data();
                    id.data.mip_levels[0].size = px.size() * sizeof(DTR_ColorRGBA8888);
                    const sg_image img = sg_make_image(&id);

                    sg_view_desc vd = {};
                    vd.texture.image = img;
                    const sg_view view = sg_make_view(&vd);

                    g.images.push_back(img);
                    g.views.push_back(view);
                }
            g.anims.push_back(std::move(v));
            anim_count++;
        }
    }

    // Sampler nearest (équiv. setSmooth(false)).
    sg_sampler_desc smp = {};
    smp.min_filter = SG_FILTER_NEAREST;
    smp.mag_filter = SG_FILTER_NEAREST;
    smp.wrap_u = SG_WRAP_CLAMP_TO_EDGE;
    smp.wrap_v = SG_WRAP_CLAMP_TO_EDGE;
    g.sampler = sg_make_sampler(&smp);

    // Pipeline "fonds unis" (POSITION + COLOR).
    {
        sg_shader_desc sd = {};
        sd.vertex_func.source = VS_COL;   sd.vertex_func.entry = "main";
        sd.fragment_func.source = FS_COL; sd.fragment_func.entry = "main";
        sd.attrs[0].hlsl_sem_name = "POSITION"; sd.attrs[0].hlsl_sem_index = 0;
        sd.attrs[1].hlsl_sem_name = "COLOR";    sd.attrs[1].hlsl_sem_index = 0;
        sd.uniform_blocks[0].stage = SG_SHADERSTAGE_VERTEX;
        sd.uniform_blocks[0].size = sizeof(VsParams);
        sd.uniform_blocks[0].hlsl_register_b_n = 0;
        sd.label = "dtrs-col-shader";

        sg_pipeline_desc pd = {};
        pd.shader = sg_make_shader(&sd);
        pd.layout.attrs[0].format = SG_VERTEXFORMAT_FLOAT2;
        pd.layout.attrs[1].format = SG_VERTEXFORMAT_UBYTE4N;
        pd.primitive_type = SG_PRIMITIVETYPE_TRIANGLES;
        pd.colors[0].blend.enabled = true;
        pd.colors[0].blend.src_factor_rgb = SG_BLENDFACTOR_SRC_ALPHA;
        pd.colors[0].blend.dst_factor_rgb = SG_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        pd.colors[0].blend.op_rgb = SG_BLENDOP_ADD;
        pd.colors[0].blend.src_factor_alpha = SG_BLENDFACTOR_ONE;
        pd.colors[0].blend.dst_factor_alpha = SG_BLENDFACTOR_ZERO;
        pd.colors[0].blend.op_alpha = SG_BLENDOP_ADD;
        pd.label = "dtrs-col-pipeline";
        g.pip_col = sg_make_pipeline(&pd);
    }

    // Pipeline "sprites texturés" (POSITION + TEXCOORD, sample tex).
    {
        sg_shader_desc sd = {};
        sd.vertex_func.source = VS_TEX;   sd.vertex_func.entry = "main";
        sd.fragment_func.source = FS_TEX; sd.fragment_func.entry = "main";
        sd.attrs[0].hlsl_sem_name = "POSITION"; sd.attrs[0].hlsl_sem_index = 0;
        sd.attrs[1].hlsl_sem_name = "TEXCOORD"; sd.attrs[1].hlsl_sem_index = 0;
        sd.uniform_blocks[0].stage = SG_SHADERSTAGE_VERTEX;
        sd.uniform_blocks[0].size = sizeof(VsParams);
        sd.uniform_blocks[0].hlsl_register_b_n = 0;
        sd.views[0].texture.stage = SG_SHADERSTAGE_FRAGMENT;
        sd.views[0].texture.image_type = SG_IMAGETYPE_2D;
        sd.views[0].texture.sample_type = SG_IMAGESAMPLETYPE_FLOAT;
        sd.views[0].texture.hlsl_register_t_n = 0;
        sd.samplers[0].stage = SG_SHADERSTAGE_FRAGMENT;
        sd.samplers[0].sampler_type = SG_SAMPLERTYPE_FILTERING;
        sd.samplers[0].hlsl_register_s_n = 0;
        sd.texture_sampler_pairs[0].stage = SG_SHADERSTAGE_FRAGMENT;
        sd.texture_sampler_pairs[0].view_slot = 0;
        sd.texture_sampler_pairs[0].sampler_slot = 0;
        sd.label = "dtrs-tex-shader";

        sg_pipeline_desc pd = {};
        pd.shader = sg_make_shader(&sd);
        pd.layout.attrs[0].format = SG_VERTEXFORMAT_FLOAT2;
        pd.layout.attrs[1].format = SG_VERTEXFORMAT_FLOAT2;
        pd.primitive_type = SG_PRIMITIVETYPE_TRIANGLES;
        pd.colors[0].blend.enabled = true;
        pd.colors[0].blend.src_factor_rgb = SG_BLENDFACTOR_SRC_ALPHA;
        pd.colors[0].blend.dst_factor_rgb = SG_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        pd.colors[0].blend.op_rgb = SG_BLENDOP_ADD;
        pd.colors[0].blend.src_factor_alpha = SG_BLENDFACTOR_ONE;
        pd.colors[0].blend.dst_factor_alpha = SG_BLENDFACTOR_ZERO;
        pd.colors[0].blend.op_alpha = SG_BLENDOP_ADD;
        pd.label = "dtrs-tex-pipeline";
        g.pip_tex = sg_make_pipeline(&pd);
    }

    // Buffers stream. Fonds : 1 (live) + frames*angles cellules par anim -> ~total_grids.
    // Sprites : total_grids (contact sheets) + anim_count (live previews).
    s_col_cap = (total_grids + anim_count + 16) * 6;
    s_tex_cap = (total_grids + anim_count + 16) * 6;
    {
        sg_buffer_desc bd = {};
        bd.size = s_col_cap * sizeof(ColVertex);
        bd.usage.vertex_buffer = true;
        bd.usage.stream_update = true;
        bd.label = "dtrs-col-vbuf";
        g.vb_col = sg_make_buffer(&bd);
    }
    {
        sg_buffer_desc bd = {};
        bd.size = s_tex_cap * sizeof(TexVertex);
        bd.usage.vertex_buffer = true;
        bd.usage.stream_update = true;
        bd.label = "dtrs-tex-vbuf";
        g.vb_tex = sg_make_buffer(&bd);
    }
    g.colVerts.reserve(s_col_cap);

    g.pass_action.colors[0].load_action = SG_LOADACTION_CLEAR;
    g.pass_action.colors[0].clear_value = { 24.0f / 255.0f, 24.0f / 255.0f, 30.0f / 255.0f, 1.0f };

    g.t0 = std::chrono::steady_clock::now();
}

static void frame_cb(void)
{
    const float t = std::chrono::duration<float>(std::chrono::steady_clock::now() - g.t0).count();

    // Clamp du scroll sur la hauteur de contenu (calculée à la frame précédente).
    const float maxScroll = (g.contentHeight > (float)WIN_H) ? (g.contentHeight - (float)WIN_H + 20.0f) : 0.0f;
    if (g.scrollY < 0.0f) g.scrollY = 0.0f;
    if (g.scrollY > maxScroll) g.scrollY = maxScroll;

    const std::uint32_t CELL_BG  = rgba8(44, 44, 56);
    const std::uint32_t CELL_BG2 = rgba8(54, 54, 68);
    const std::uint32_t LIVE_BG  = rgba8(30, 40, 34);

    // --- Construction de la scène (AVANT le pass : les append/update y sont interdits) ---
    g.colVerts.clear();
    g.texDraws.clear();

    const float margin = 14.0f;
    float y = margin - g.scrollY;
    y += 34.0f;   // (emplacement de l'ancien titre)

    for (const AnimView& v : g.anims)
    {
        y += 24.0f;   // (emplacement de l'ancien header)

        // --- live preview (rotation des angles sur ~5 s, frames à fps) ---
        const float liveScale = 4.0f;
        const float liveW = v.W * liveScale, liveH = v.H * liveScale;
        addColQuad(margin, y, liveW, liveH, LIVE_BG);

        const std::uint16_t curAngle =
            v.angles > 1 ? (std::uint16_t)((std::size_t)(t / 5.0f * v.angles) % v.angles) : 0;
        std::uint16_t curFrame = 0;
        if (v.frames > 1)
        {
            const float f = (v.fps > 0.0f) ? v.fps : 8.0f;
            curFrame = (std::uint16_t)((std::size_t)(t * f) % v.frames);
        }
        addTexQuad(margin, y, liveW, liveH, g.views[texIndex(v, curFrame, curAngle)]);

        // --- contact sheet (lignes = frames, colonnes = angles) ---
        const float sheetScale = 2.0f;
        const float cellW = v.W * sheetScale, cellH = v.H * sheetScale;
        const float gap = 3.0f;
        const float sheetX = margin + liveW + 30.0f;

        for (std::uint16_t f = 0; f < v.frames; f++)
            for (std::uint16_t a = 0; a < v.angles; a++)
            {
                const float cx = sheetX + a * (cellW + gap);
                const float cy = y + f * (cellH + gap);
                addColQuad(cx, cy, cellW, cellH, ((a + f) & 1) ? CELL_BG : CELL_BG2);
                addTexQuad(cx, cy, cellW, cellH, g.views[texIndex(v, f, a)]);
            }

        const float sheetH = v.frames * (cellH + gap);
        const float blockH = (liveH + 18.0f > sheetH ? liveH + 18.0f : sheetH);
        y += blockH + 26.0f;
    }

    g.contentHeight = y + g.scrollY + margin;   // total, indépendant du scroll courant

    if (!g.colVerts.empty())
    {
        sg_range r; r.ptr = g.colVerts.data(); r.size = g.colVerts.size() * sizeof(ColVertex);
        sg_update_buffer(g.vb_col, &r);
    }

    // --- Rendu ---
    VsParams vsp{ 2.0f / (float)WIN_W, 2.0f / (float)WIN_H, 0.0f, 0.0f };
    sg_range uni; uni.ptr = &vsp; uni.size = sizeof(vsp);

    sg_pass pass = {};
    pass.action = g.pass_action;
    pass.swapchain = sglue_swapchain();
    sg_begin_pass(&pass);

    // Fonds (un seul draw).
    if (!g.colVerts.empty())
    {
        sg_bindings b = {};
        b.vertex_buffers[0] = g.vb_col;
        sg_apply_pipeline(g.pip_col);
        sg_apply_bindings(&b);
        sg_apply_uniforms(0, &uni);
        sg_draw(0, (int)g.colVerts.size(), 1);
    }

    // Sprites (un draw par quad, texture différente à chaque fois).
    if (!g.texDraws.empty())
    {
        sg_apply_pipeline(g.pip_tex);
        sg_apply_uniforms(0, &uni);
        for (const App::TexDraw& td : g.texDraws)
        {
            sg_bindings b = {};
            b.vertex_buffers[0] = g.vb_tex;
            b.vertex_buffer_offsets[0] = td.offset;
            b.views[0] = td.view;
            b.samplers[0] = g.sampler;
            sg_apply_bindings(&b);
            sg_draw(0, 6, 1);
        }
    }

    sg_end_pass();
    sg_commit();
}

static void event_cb(const sapp_event* e)
{
    switch (e->type)
    {
    case SAPP_EVENTTYPE_MOUSE_SCROLL:
        g.scrollY -= e->scroll_y * 60.0f;
        break;
    case SAPP_EVENTTYPE_KEY_DOWN:
        if (e->key_code == SAPP_KEYCODE_ESCAPE) sapp_request_quit();
        else if (e->key_code == SAPP_KEYCODE_DOWN) g.scrollY += 80.0f;
        else if (e->key_code == SAPP_KEYCODE_UP)   g.scrollY -= 80.0f;
        break;
    default:
        break;
    }
}

static void cleanup_cb(void)
{
    if (g.pack) dtrs_free_pack(g.pack);
    sg_shutdown();
}

sapp_desc sokol_main(int argc, char* argv[])
{
    g.path = (argc > 1) ? argv[1] : "demo.dtrs";

    const dtrs_result r = dtrs_load(g.path.c_str(), &g.pack);
    if (r != DTRS_OK)
    {
        std::fprintf(stderr, "dtrs_load(\"%s\") failed: %d\n", g.path.c_str(), (int)r);
        std::exit(1);
    }

    sapp_desc d = {};
    d.init_cb = init_cb;
    d.frame_cb = frame_cb;
    d.event_cb = event_cb;
    d.cleanup_cb = cleanup_cb;
    d.width = WIN_W;
    d.height = WIN_H;
    d.window_title = "dtrs viewer";
    d.high_dpi = false;
    d.swap_interval = 1;
    d.logger.func = slog_func;
    return d;
}
