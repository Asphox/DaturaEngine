// gen_demo_terrain.c - a tiny 128x128 test map for the sprite demo.
//
// Flat ground (surface at z = 4) with a checkerboard tint so motion/scale reads,
// plus one central box obstacle (16x16 columns, ~48 tall, red cap) so sprites can
// be occluded behind it. Saved to demo_terrain.dtrt (loaded by main.cpp).
//
// Build (from the repo root, VS x64 dev prompt):
//   cl /nologo /O2 /I . /I ThirdParties\zstd\lib gen_demo_terrain.exe ^
//      tools\gen_demo_terrain.c dtrt\dtrt.c ThirdParties\zstd\zstd_unity.c

#include <stdint.h>
#include <stdio.h>

#include "dtrt/dtrt.h"
#include "dtr_color.h"

// Build an RGBA8862 color directly (b -> 6 bits, a = opaque) to avoid depending on
// the inline converters from a standalone TU.
static DTR_ColorRGBA8862 col(int r, int g, int b)
{
    DTR_ColorRGBA8862 c;
    c.r = (uint8_t)r;
    c.g = (uint8_t)g;
    c.b = (uint8_t)(b >> 2);
    c.a = 3;                    // 2-bit alpha, fully opaque
    return c;
}

int main(void)
{
    const uint32_t W = 128, H = 128;
    dtrt_terrain* t = dtrt_new_terrain(W, H);
    if (!t) { fprintf(stderr, "dtrt_new_terrain failed\n"); return 1; }

    const DTR_ColorRGBA8862 green  = col(70, 150, 70);
    const DTR_ColorRGBA8862 green2 = col(58, 128, 64);   // checker tint
    const DTR_ColorRGBA8862 grey   = col(140, 140, 150); // obstacle body
    const DTR_ColorRGBA8862 redcap = col(200, 70, 60);   // obstacle top

    for (uint32_t i = 0; i < W; i++)
        for (uint32_t j = 0; j < H; j++)
        {
            const int obstacle = (i >= 56 && i < 72 && j >= 56 && j < 72);
            if (obstacle)
            {
                DTR_TerrainVoxel v[2];
                v[0].color = grey;   v[0].height = 44;
                v[1].color = redcap; v[1].height = 4;    // red cap on top of the box
                dtrt_push_voxel_column(t, v, 2, 0, i, j);
            }
            else
            {
                DTR_TerrainVoxel v;
                v.color = (((i >> 3) + (j >> 3)) & 1) ? green : green2;  // 8x8 checker
                v.height = 4;                                           // flat, surface z = 4
                dtrt_push_voxel_column(t, &v, 1, 0, i, j);
            }
        }

    const dtrt_result r = dtrt_save(t, "demo_terrain.dtrt");
    dtrt_free_terrain(t);
    if (r != DTRT_OK) { fprintf(stderr, "dtrt_save failed: %d\n", (int)r); return 1; }
    printf("wrote demo_terrain.dtrt (128x128, flat ground + central obstacle)\n");
    return 0;
}
