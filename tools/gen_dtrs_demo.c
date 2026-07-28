// gen_dtrs_demo.c - generates a demo .dtrs sprite pack with 3 sprites that
// exercise the three axes of the format (see dtrs/dtrs.h):
//
//   [0] "sphere" : a single shaded image  (1 animation, 1 frame, 1 angle)
//   [1] "knight" : directional, no anim    (1 animation, 1 frame, 16 angles)
//   [2] "runner" : directional + animated  (1 animation, 6 frames, 8 angles)
//
// The pixels are drawn procedurally (no external art). Sprites are BILLBOARDS seen
// FROM THE FRONT: a character is a front-elevation humanoid (head / torso / legs,
// feet at the bottom = PIVOT_FEET). The "angle" turns the character about its
// vertical axis as the viewer sees it -- angle 0 faces the camera (eyes visible),
// a quarter turn is a profile (one eye + a nose), a half turn is the back (no face,
// hair). The runner also swings its arms/legs across frames.
//
// Build (from the repo root, in a VS x64 dev prompt):
//   cl /nologo /O2 /I . /I ThirdParties\zstd\lib gen_dtrs_demo.exe ^
//      tools\gen_dtrs_demo.c dtrs\dtrs.c ThirdParties\zstd\zstd_unity.c
// Run from the repo root; it writes demo.dtrs next to the .dtrt files.

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dtrs/dtrs.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static DTR_ColorRGBA8888 rgba(int r, int g, int b, int a)
{
    DTR_ColorRGBA8888 c;
    c.r = (uint8_t)r; c.g = (uint8_t)g; c.b = (uint8_t)b; c.a = (uint8_t)a;
    return c;
}

// Solid disc (opaque) into a W x H RGBA8888 grid (v = 0 = top row).
static void fill_disc(DTR_ColorRGBA8888* g, int W, int H, float cx, float cy, float r, DTR_ColorRGBA8888 c)
{
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            const float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
            if (dx * dx + dy * dy <= r * r)
                g[y * W + x] = c;
        }
}

// Solid axis-aligned rectangle [x0,x1) x [y0,y1).
static void fill_rect(DTR_ColorRGBA8888* g, int W, int H, float x0, float y0, float x1, float y1, DTR_ColorRGBA8888 c)
{
    int ix0 = (int)floorf(x0), ix1 = (int)ceilf(x1);
    int iy0 = (int)floorf(y0), iy1 = (int)ceilf(y1);
    if (ix0 < 0) ix0 = 0; if (iy0 < 0) iy0 = 0;
    if (ix1 > W) ix1 = W; if (iy1 > H) iy1 = H;
    for (int y = iy0; y < iy1; y++)
        for (int x = ix0; x < ix1; x++)
            g[y * W + x] = c;
}

// Fat line = a run of discs (rounded thick stroke), for limbs.
static void thick_line(DTR_ColorRGBA8888* g, int W, int H,
                       float x0, float y0, float x1, float y1, float rad, DTR_ColorRGBA8888 c)
{
    const int steps = (int)(fabsf(x1 - x0) + fabsf(y1 - y0)) + 1;
    for (int i = 0; i <= steps; i++)
    {
        const float t = (float)i / (float)steps;
        fill_disc(g, W, H, x0 + (x1 - x0) * t, y0 + (y1 - y0) * t, rad, c);
    }
}

// A lit sphere on transparent background.
static void gen_sphere(DTR_ColorRGBA8888* g, int W, int H)
{
    memset(g, 0, (size_t)W * H * sizeof(*g));
    const float cx = W * 0.5f, cy = H * 0.5f, r = W * 0.46f;
    const float Lx = -0.40f, Ly = -0.50f, Lz = 0.768f;       // upper-left, toward viewer
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            const float nx = (x + 0.5f - cx) / r, ny = (y + 0.5f - cy) / r;
            const float d2 = nx * nx + ny * ny;
            if (d2 > 1.0f)
                continue;
            const float nz = sqrtf(1.0f - d2);
            float l = nx * Lx + ny * Ly + nz * Lz;
            if (l < 0.0f) l = 0.0f;
            float sh = 0.18f + 0.82f * l;
            if (sh > 1.0f) sh = 1.0f;
            g[y * W + x] = rgba((int)(70 * sh), (int)(150 * sh), (int)(230 * sh), 255);
        }
}

// A front-viewed humanoid billboard. `facing` (radians): 0 = facing the camera
// (we see the face), pi = facing away (the back), +/-pi/2 = profiles. `variant`
// picks a palette (0 = knight w/ helmet plume, 1 = runner). When `running`, the
// arms/legs swing with the frame phase.
static void gen_char(DTR_ColorRGBA8888* g, int W, int H, float facing,
                     int frame, int frames, int running, int variant)
{
    memset(g, 0, (size_t)W * H * sizeof(*g));

    const float s = sinf(facing);     // +right / -left as the viewer sees the turn
    const float c = cosf(facing);     // +toward viewer / -away

    // Palette.
    DTR_ColorRGBA8888 skin, shirt, pants, hair, plume;
    const DTR_ColorRGBA8888 eye = rgba(28, 28, 38, 255);
    if (variant == 0)                 // knight: steel + red plume
    {
        skin  = rgba(222, 184, 145, 255);
        shirt = rgba(120, 132, 150, 255);
        pants = rgba(78, 86, 104, 255);
        hair  = rgba(150, 160, 176, 255);   // helmet
        plume = rgba(210, 60, 55, 255);
    }
    else                              // runner: green shirt, tan legs, brown hair
    {
        skin  = rgba(222, 184, 145, 255);
        shirt = rgba(70, 170, 95, 255);
        pants = rgba(178, 150, 92, 255);
        hair  = rgba(96, 64, 42, 255);
        plume = rgba(0, 0, 0, 0);
    }
    // Slightly darken the shirt when we see the back, brighten a chest patch on the front.
    DTR_ColorRGBA8888 torso = shirt;
    if (c < -0.15f) { torso = rgba(shirt.r * 3 / 4, shirt.g * 3 / 4, shirt.b * 3 / 4, 255); }

    const float cx = W * 0.5f;
    const float headR    = W * 0.18f;
    const float headCy   = H * 0.18f;
    const float shoulderY= H * 0.31f;
    const float hipY     = H * 0.58f;
    const float footY    = H * 0.90f;
    const float halfW    = W * 0.17f;

    // --- legs (run cycle) ---
    const float swing  = running ? sinf(2.0f * (float)M_PI * frame / frames) : 0.0f;
    const float stride = halfW * 1.0f;
    const float lift   = H * 0.06f;
    const float legRad = W * 0.06f;
    {
        const float lfx = cx - halfW * 0.5f + swing * stride;
        const float lfy = footY - (swing > 0.0f ? swing : 0.0f) * lift;
        const float rfx = cx + halfW * 0.5f - swing * stride;
        const float rfy = footY - (swing < 0.0f ? -swing : 0.0f) * lift;
        thick_line(g, W, H, cx - halfW * 0.4f, hipY, lfx, lfy, legRad, pants);
        thick_line(g, W, H, cx + halfW * 0.4f, hipY, rfx, rfy, legRad, pants);
    }

    // --- torso ---
    fill_rect(g, W, H, cx - halfW, shoulderY, cx + halfW, hipY + 1.0f, torso);
    // rounded shoulders / hips
    fill_disc(g, W, H, cx - halfW, shoulderY + 1.0f, halfW * 0.5f, torso);
    fill_disc(g, W, H, cx + halfW, shoulderY + 1.0f, halfW * 0.5f, torso);
    // front chest emblem (only when the chest faces us)
    if (c > 0.2f)
    {
        const float ex = cx + s * halfW * 0.4f;   // shifts toward the turn
        fill_rect(g, W, H, ex - halfW * 0.28f, (shoulderY + hipY) * 0.5f - halfW * 0.28f,
                  ex + halfW * 0.28f, (shoulderY + hipY) * 0.5f + halfW * 0.28f,
                  rgba(235, 225, 120, 255));
    }

    // --- arms (swing opposite the legs when running) ---
    const float armSwing = running ? -swing : 0.0f;
    const float armRad = W * 0.05f;
    thick_line(g, W, H, cx - halfW, shoulderY + 2.0f,
               cx - halfW - halfW * 0.2f + armSwing * stride * 0.8f, hipY - 1.0f, armRad, shirt);
    thick_line(g, W, H, cx + halfW, shoulderY + 2.0f,
               cx + halfW + halfW * 0.2f - armSwing * stride * 0.8f, hipY - 1.0f, armRad, shirt);

    // --- neck ---
    fill_rect(g, W, H, cx - headR * 0.35f, headCy + headR * 0.7f, cx + headR * 0.35f, shoulderY + 1.0f, skin);

    // --- head ---
    fill_disc(g, W, H, cx, headCy, headR, skin);
    // hair / helmet cap on top
    fill_disc(g, W, H, cx, headCy - headR * 0.35f, headR * 0.98f, hair);
    if (variant == 0)   // knight helmet wraps the sides too
    {
        fill_disc(g, W, H, cx - headR * 0.75f, headCy, headR * 0.45f, hair);
        fill_disc(g, W, H, cx + headR * 0.75f, headCy, headR * 0.45f, hair);
    }

    if (c < -0.15f)
    {
        // facing away: back of head = hair, no face.
        fill_disc(g, W, H, cx, headCy + headR * 0.1f, headR * 0.85f, hair);
    }
    else
    {
        // face visible: eyes shift toward the turn; separation shrinks into profile.
        const float eyeY = headCy + headR * 0.12f;
        const float eyeShift = s * headR * 0.5f;
        const float eyeSep = headR * 0.42f * (0.22f + 0.78f * (c > 0.0f ? c : 0.0f));
        fill_disc(g, W, H, cx + eyeShift + eyeSep, eyeY, headR * 0.15f, eye);
        fill_disc(g, W, H, cx + eyeShift - eyeSep, eyeY, headR * 0.15f, eye);
        // nose pokes out sideways in profile
        if (fabsf(s) > 0.4f)
            fill_disc(g, W, H, cx + (s > 0.0f ? 1.0f : -1.0f) * headR * 0.95f,
                      eyeY + headR * 0.2f, headR * 0.14f, skin);
    }

    // knight plume on top of the helmet, leaning toward the turn direction.
    if (variant == 0)
        thick_line(g, W, H, cx, headCy - headR * 0.9f,
                   cx + s * headR * 0.8f, headCy - headR * 1.9f, W * 0.045f, plume);
}

int main(void)
{
    dtrs_builder* b = dtrs_new_builder();
    if (!b) { fprintf(stderr, "OOM\n"); return 1; }

    int ok = 1;

    // [0] sphere: one image (1 anim, 1 frame, 1 angle).
    {
        const int W = 64, H = 64;
        const int s = dtrs_add_sprite(b, "sphere", (uint16_t)W, (uint16_t)H, DTRS_PIVOT_CENTER);
        DTR_ColorRGBA8888* g = (DTR_ColorRGBA8888*)malloc((size_t)W * H * sizeof(*g));
        ok = ok && (s >= 0) && g;
        if (ok) { gen_sphere(g, W, H); ok = dtrs_add_animation(b, s, "static", 1, 1, 0.0f, 0u, g) >= 0; }
        free(g);
    }

    // [1] knight: 16 angles, no animation (1 anim, 1 frame, 16 angles).
    {
        const int W = 40, H = 56, A = 16;
        const int s = dtrs_add_sprite(b, "knight", (uint16_t)W, (uint16_t)H, DTRS_PIVOT_FEET);
        DTR_ColorRGBA8888* g = (DTR_ColorRGBA8888*)malloc((size_t)A * W * H * sizeof(*g));
        ok = ok && (s >= 0) && g;
        if (ok)
        {
            for (int a = 0; a < A; a++)
                gen_char(g + (size_t)a * W * H, W, H, (float)a / A * 2.0f * (float)M_PI, 0, 1, 0, 0);
            ok = dtrs_add_animation(b, s, "idle", 1, (uint16_t)A, 0.0f, 0u, g) >= 0;
        }
        free(g);
    }

    // [2] runner: 8 angles x 6 frames, directional + animated.
    {
        const int W = 40, H = 56, A = 8, F = 6;
        const int s = dtrs_add_sprite(b, "runner", (uint16_t)W, (uint16_t)H, DTRS_PIVOT_FEET);
        DTR_ColorRGBA8888* g = (DTR_ColorRGBA8888*)malloc((size_t)F * A * W * H * sizeof(*g));
        ok = ok && (s >= 0) && g;
        if (ok)
        {
            for (int f = 0; f < F; f++)
                for (int a = 0; a < A; a++)
                    gen_char(g + ((size_t)f * A + a) * W * H, W, H,
                             (float)a / A * 2.0f * (float)M_PI, f, F, 1, 1);
            ok = dtrs_add_animation(b, s, "run", (uint16_t)F, (uint16_t)A, 12.0f, DTRS_ANIM_FLAG_LOOP, g) >= 0;
        }
        free(g);
    }

    if (!ok) { fprintf(stderr, "build failed (OOM or bad arg)\n"); dtrs_free_builder(b); return 1; }

    const char* path = "demo.dtrs";
    const dtrs_result rs = dtrs_save(b, path);
    dtrs_free_builder(b);
    if (rs != DTRS_OK) { fprintf(stderr, "dtrs_save failed: %d\n", (int)rs); return 1; }

    // Verify: load it back and print the structure.
    dtrs_pack* p = NULL;
    const dtrs_result rl = dtrs_load(path, &p);
    if (rl != DTRS_OK) { fprintf(stderr, "dtrs_load failed: %d\n", (int)rl); return 1; }

    printf("wrote %s : %u sprites\n", path, (unsigned)dtrs_pack_sprite_count(p));
    for (uint16_t s = 0; s < dtrs_pack_sprite_count(p); s++)
    {
        uint16_t W = 0, H = 0, na = 0; dtrs_pivot piv = DTRS_PIVOT_CENTER;
        dtrs_sprite_get_info(p, s, &W, &H, &na, &piv);
        const char* nm = dtrs_pack_sprite_name(p, s);
        printf("  [%u] %-7s %ux%u pivot=%s anims=%u\n",
               (unsigned)s, nm ? nm : "(unnamed)", W, H,
               piv == DTRS_PIVOT_FEET ? "feet" : "center", (unsigned)na);
        for (uint16_t a = 0; a < na; a++)
        {
            uint16_t fc = 0, ac = 0; float fps = 0; uint32_t fl = 0;
            dtrs_animation_get_info(p, s, a, &fc, &ac, &fps, &fl);
            const char* an = dtrs_animation_name(p, s, a);
            printf("        anim '%s' frames=%u angles=%u fps=%.1f flags=0x%X\n",
                   an ? an : "(unnamed)", fc, ac, fps, fl);
        }
    }
    dtrs_free_pack(p);
    return 0;
}
