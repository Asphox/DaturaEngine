// test_dtrs.cpp - unit tests for the .dtrs sprite pack format (dtrs/dtrs.c).
//
// Coverage, observed through a full save -> load round-trip:
//   1. pack container      : several sprites, named + unnamed, count / find / name;
//   2. the three axes       : M animations (named, variable frame_count AND variable
//                             angle_count) whose grids decode back at (frame, angle),
//                             matching the lossy RGBA8862 round-trip the format keeps;
//   3. metadata round-trip  : pivot, fps, flags (mirror / loop);
//   4. API error handling   : bad args, out-of-range queries, corrupt / missing file.

#include "doctest.h"

#include <cstdint>
#include <cstring>
#include <cstdio>
#include <vector>

#include "dtrs/dtrs.h"   // C API (wrapped in extern "C" for C++ consumers)

namespace {

// Deterministic texel from a seed so different seeds yield byte-different pixels
// (and equal seeds byte-identical ones). Kept fully OPAQUE: v2 stores 2-bit alpha
// and treats alpha 0 as a hole, so tests use opaque texels and compare against the
// quantized (RGBA8862 round-trip) value the format actually preserves.
DTR_ColorRGBA8888 mkpix(uint32_t seed)
{
    DTR_ColorRGBA8888 c;
    c.r = (uint8_t)(seed * 2654435761u >> 24);
    c.g = (uint8_t)(seed * 40503u >> 8);
    c.b = (uint8_t)(seed ^ 0x5Au);
    c.a = 255u;
    return c;
}

// What the lossy RGBA8862 storage keeps of an opaque texel (blue -> 6 bits, a -> 255).
DTR_ColorRGBA8888 quant(const DTR_ColorRGBA8888& c)
{
    const uint8_t b6 = (uint8_t)(c.b >> 2);
    DTR_ColorRGBA8888 q;
    q.r = c.r; q.g = c.g;
    q.b = (uint8_t)((b6 << 2) | (b6 >> 4));
    q.a = (c.a >> 6) ? 255u : 0u;
    return q;
}

bool pixeq(const DTR_ColorRGBA8888& a, const DTR_ColorRGBA8888& b)
{
    return a.rgba == b.rgba;
}

// Builds the full frame x angle grid block for one animation, filling every texel
// from a per-(frame,angle,u,v) seed derived from `salt` (so distinct anims differ).
std::vector<DTR_ColorRGBA8888> gen_grids(uint32_t salt, uint16_t W, uint16_t H,
                                         uint16_t frames, uint16_t angles)
{
    std::vector<DTR_ColorRGBA8888> g((size_t)frames * angles * W * H);
    for (uint16_t f = 0; f < frames; f++)
        for (uint16_t a = 0; a < angles; a++)
        {
            DTR_ColorRGBA8888* grid = &g[((size_t)f * angles + a) * W * H];
            for (uint16_t v = 0; v < H; v++)
                for (uint16_t u = 0; u < W; u++)
                    grid[(size_t)v * W + u] =
                        mkpix(salt * 131u + ((uint32_t)f * 977u + a) * 31u + (uint32_t)v * W + u);
        }
    return g;
}

// Save the builder to a temp file and load it straight back. The temp file is
// removed before returning. Returns DTRS_OK only if both stages succeeded.
dtrs_result save_and_load(const dtrs_builder* b, dtrs_pack** out_pack)
{
    const char* path = "voxtrot_dtrs_selftest.dtrs";
    dtrs_result r = dtrs_save(b, path);
    if (r != DTRS_OK)
        return r;
    r = dtrs_load(path, out_pack);
    std::remove(path);
    return r;
}

} // namespace

// ---------------------------------------------------------------------------
// Pack container: several sprites, named + unnamed
// ---------------------------------------------------------------------------

TEST_CASE("DTRS: a pack holds several sprites, named lookup works")
{
    dtrs_builder* b = dtrs_new_builder();
    REQUIRE(b != nullptr);

    const int s_hero    = dtrs_add_sprite(b, "hero",  16, 24, DTRS_PIVOT_FEET);
    const int s_anon    = dtrs_add_sprite(b, nullptr,  8,  8, DTRS_PIVOT_CENTER);
    const int s_monster = dtrs_add_sprite(b, "monster", 32, 32, DTRS_PIVOT_FEET);
    REQUIRE(s_hero == 0);
    REQUIRE(s_anon == 1);
    REQUIRE(s_monster == 2);

    // one trivial anim per sprite so they serialize.
    for (int s : { s_hero, s_anon, s_monster })
        REQUIRE(dtrs_add_animation(b, s, "idle", 1, 1, 10.0f, 0u, nullptr) == 0);

    dtrs_pack* pack = nullptr;
    REQUIRE(save_and_load(b, &pack) == DTRS_OK);
    dtrs_free_builder(b);

    CHECK(dtrs_pack_sprite_count(pack) == 3);
    CHECK(dtrs_pack_find_sprite(pack, "hero") == 0);
    CHECK(dtrs_pack_find_sprite(pack, "monster") == 2);
    CHECK(dtrs_pack_find_sprite(pack, "nope") == -1);

    CHECK(std::strcmp(dtrs_pack_sprite_name(pack, 0), "hero") == 0);
    CHECK(dtrs_pack_sprite_name(pack, 1) == nullptr);            // unnamed
    CHECK(std::strcmp(dtrs_pack_sprite_name(pack, 2), "monster") == 0);

    uint16_t w = 0, h = 0, na = 0; dtrs_pivot piv = DTRS_PIVOT_CENTER;
    REQUIRE(dtrs_sprite_get_info(pack, 0, &w, &h, &na, &piv) == DTRS_OK);
    CHECK(w == 16); CHECK(h == 24); CHECK(na == 1); CHECK(piv == DTRS_PIVOT_FEET);

    dtrs_free_pack(pack);
}

// ---------------------------------------------------------------------------
// Three axes: animations (named), variable frame AND angle counts, pixel-exact
// ---------------------------------------------------------------------------

TEST_CASE("DTRS: animations with variable frame/angle counts round-trip pixel-exact")
{
    const uint16_t W = 5, H = 3;
    dtrs_builder* b = dtrs_new_builder();
    REQUIRE(b != nullptr);
    const int s = dtrs_add_sprite(b, "guy", W, H, DTRS_PIVOT_CENTER);
    REQUIRE(s == 0);

    // walk: 4 frames x 8 angles ; death: 6 frames x 1 angle (same from every side).
    auto walk  = gen_grids(1u, W, H, 4, 8);
    auto death = gen_grids(2u, W, H, 6, 1);
    REQUIRE(dtrs_add_animation(b, s, "walk",  4, 8, 12.0f, DTRS_ANIM_FLAG_LOOP, walk.data())  == 0);
    REQUIRE(dtrs_add_animation(b, s, "death", 6, 1,  8.0f, 0u,                   death.data()) == 1);

    dtrs_pack* pack = nullptr;
    REQUIRE(save_and_load(b, &pack) == DTRS_OK);
    dtrs_free_builder(b);

    CHECK(dtrs_pack_sprite_count(pack) == 1);
    uint16_t na = 0;
    REQUIRE(dtrs_sprite_get_info(pack, 0, nullptr, nullptr, &na, nullptr) == DTRS_OK);
    CHECK(na == 2);

    const int a_walk  = dtrs_sprite_find_animation(pack, 0, "walk");
    const int a_death = dtrs_sprite_find_animation(pack, 0, "death");
    CHECK(a_walk == 0);
    CHECK(a_death == 1);
    CHECK(dtrs_sprite_find_animation(pack, 0, "fly") == -1);

    uint16_t fc = 0, ac = 0; float fps = 0; uint32_t flags = 0;
    REQUIRE(dtrs_animation_get_info(pack, 0, (uint16_t)a_walk, &fc, &ac, &fps, &flags) == DTRS_OK);
    CHECK(fc == 4); CHECK(ac == 8); CHECK(fps == doctest::Approx(12.0f)); CHECK(flags == DTRS_ANIM_FLAG_LOOP);
    REQUIRE(dtrs_animation_get_info(pack, 0, (uint16_t)a_death, &fc, &ac, &fps, &flags) == DTRS_OK);
    CHECK(fc == 6); CHECK(ac == 1); CHECK(fps == doctest::Approx(8.0f)); CHECK(flags == 0u);

    // Quantized readback of every grid of both animations (decoded into a buffer).
    std::vector<DTR_ColorRGBA8888> got((size_t)W * H);
    auto check_anim = [&](int anim, const std::vector<DTR_ColorRGBA8888>& src,
                          uint16_t frames, uint16_t angles)
    {
        for (uint16_t f = 0; f < frames; f++)
            for (uint16_t a = 0; a < angles; a++)
            {
                REQUIRE(dtrs_animation_decode_grid(pack, 0, (uint16_t)anim, f, a, got.data()) == DTRS_OK);
                const DTR_ColorRGBA8888* exp = &src[((size_t)f * angles + a) * W * H];
                for (size_t i = 0; i < (size_t)W * H; i++)
                    REQUIRE(pixeq(got[i], quant(exp[i])));
            }
    };
    check_anim(a_walk, walk, 4, 8);
    check_anim(a_death, death, 6, 1);

    // out-of-range grid queries fail.
    CHECK(dtrs_animation_decode_grid(pack, 0, (uint16_t)a_walk, 4, 0, got.data()) != DTRS_OK); // frame past end
    CHECK(dtrs_animation_decode_grid(pack, 0, (uint16_t)a_walk, 0, 8, got.data()) != DTRS_OK); // angle past end
    CHECK(dtrs_animation_decode_grid(pack, 0, 2, 0, 0, got.data()) != DTRS_OK);                // anim past end

    dtrs_free_pack(pack);
}

// ---------------------------------------------------------------------------
// Metadata round-trip + unnamed animation
// ---------------------------------------------------------------------------

TEST_CASE("DTRS: pivot / fps / flags and unnamed animation round-trip")
{
    dtrs_builder* b = dtrs_new_builder();
    REQUIRE(b != nullptr);
    const int s = dtrs_add_sprite(b, "fx", 4, 4, DTRS_PIVOT_CENTER);
    REQUIRE(s == 0);

    // named, mirrored + looping
    REQUIRE(dtrs_add_animation(b, s, "spin", 2, 4, 24.0f,
                               DTRS_ANIM_FLAG_MIRROR | DTRS_ANIM_FLAG_LOOP, nullptr) == 0);
    // unnamed one-shot
    REQUIRE(dtrs_add_animation(b, s, nullptr, 3, 1, 15.0f, 0u, nullptr) == 1);

    dtrs_pack* pack = nullptr;
    REQUIRE(save_and_load(b, &pack) == DTRS_OK);
    dtrs_free_builder(b);

    uint32_t flags = 0; float fps = 0;
    REQUIRE(dtrs_animation_get_info(pack, 0, 0, nullptr, nullptr, &fps, &flags) == DTRS_OK);
    CHECK((flags & DTRS_ANIM_FLAG_MIRROR) != 0u);
    CHECK((flags & DTRS_ANIM_FLAG_LOOP) != 0u);
    CHECK(fps == doctest::Approx(24.0f));
    CHECK(std::strcmp(dtrs_animation_name(pack, 0, 0), "spin") == 0);

    // second anim is unnamed -> name NULL, not findable by name.
    CHECK(dtrs_animation_name(pack, 0, 1) == nullptr);
    CHECK(dtrs_sprite_find_animation(pack, 0, "") == -1);

    dtrs_pivot piv = DTRS_PIVOT_FEET;
    REQUIRE(dtrs_sprite_get_info(pack, 0, nullptr, nullptr, nullptr, &piv) == DTRS_OK);
    CHECK(piv == DTRS_PIVOT_CENTER);

    dtrs_free_pack(pack);
}

// ---------------------------------------------------------------------------
// A larger pack: two named sprites, several anims each, all pixels verified
// ---------------------------------------------------------------------------

TEST_CASE("DTRS: multi-sprite multi-anim pack reconstructs every grid")
{
    struct AnimSpec { const char* name; uint16_t frames; uint16_t angles; };
    const uint16_t W = 6, H = 6;

    dtrs_builder* b = dtrs_new_builder();
    REQUIRE(b != nullptr);
    const int s0 = dtrs_add_sprite(b, "orc",  W, H, DTRS_PIVOT_FEET);
    const int s1 = dtrs_add_sprite(b, "bird", W, H, DTRS_PIVOT_CENTER);
    REQUIRE(s0 == 0);
    REQUIRE(s1 == 1);

    const AnimSpec specs0[] = { {"idle",1,4}, {"walk",6,8}, {"attack",4,8} };
    const AnimSpec specs1[] = { {"glide",2,4}, {"flap",3,4} };

    std::vector<std::vector<DTR_ColorRGBA8888>> keep;   // keep source data alive for compare
    auto add_all = [&](int s, const AnimSpec* specs, int n, uint32_t salt_base)
    {
        for (int i = 0; i < n; i++)
        {
            auto g = gen_grids(salt_base + (uint32_t)i, W, H, specs[i].frames, specs[i].angles);
            REQUIRE(dtrs_add_animation(b, s, specs[i].name, specs[i].frames, specs[i].angles,
                                       10.0f + i, 0u, g.data()) == i);
            keep.push_back(std::move(g));
        }
    };
    add_all(s0, specs0, 3, 100u);
    add_all(s1, specs1, 2, 200u);

    dtrs_pack* pack = nullptr;
    REQUIRE(save_and_load(b, &pack) == DTRS_OK);
    dtrs_free_builder(b);

    REQUIRE(dtrs_pack_sprite_count(pack) == 2);

    size_t keep_i = 0;
    auto verify = [&](int s, const AnimSpec* specs, int n)
    {
        uint16_t na = 0;
        REQUIRE(dtrs_sprite_get_info(pack, (uint16_t)s, nullptr, nullptr, &na, nullptr) == DTRS_OK);
        REQUIRE(na == n);
        for (int i = 0; i < n; i++)
        {
            CHECK(dtrs_sprite_find_animation(pack, (uint16_t)s, specs[i].name) == i);
            const std::vector<DTR_ColorRGBA8888>& src = keep[keep_i++];
            std::vector<DTR_ColorRGBA8888> got((size_t)W * H);
            for (uint16_t f = 0; f < specs[i].frames; f++)
                for (uint16_t a = 0; a < specs[i].angles; a++)
                {
                    REQUIRE(dtrs_animation_decode_grid(pack, (uint16_t)s, (uint16_t)i, f, a, got.data()) == DTRS_OK);
                    const DTR_ColorRGBA8888* exp = &src[((size_t)f * specs[i].angles + a) * W * H];
                    for (size_t k = 0; k < (size_t)W * H; k++)
                        REQUIRE(pixeq(got[k], quant(exp[k])));
                }
        }
    };
    verify(s0, specs0, 3);
    verify(s1, specs1, 2);

    dtrs_free_pack(pack);
}

// ---------------------------------------------------------------------------
// API error handling
// ---------------------------------------------------------------------------

TEST_CASE("DTRS: builder rejects invalid arguments")
{
    dtrs_builder* b = dtrs_new_builder();
    REQUIRE(b != nullptr);

    CHECK(dtrs_add_sprite(b, "z", 0, 8, DTRS_PIVOT_CENTER) == -1);            // zero width
    CHECK(dtrs_add_sprite(b, "z", 8, 0, DTRS_PIVOT_CENTER) == -1);            // zero height
    CHECK(dtrs_add_sprite(b, "z", (uint16_t)(DTRS_MAX_DIM + 1u), 8, DTRS_PIVOT_CENTER) == -1);    // width too big
    CHECK(dtrs_add_sprite(b, "z", 8, (uint16_t)(DTRS_MAX_HEIGHT + 1u), DTRS_PIVOT_CENTER) == -1); // height too big

    const int s = dtrs_add_sprite(b, "ok", 4, 4, DTRS_PIVOT_CENTER);
    REQUIRE(s == 0);
    CHECK(dtrs_add_animation(b, s, "a", 0, 1, 1.0f, 0u, nullptr) == -1);      // zero frames
    CHECK(dtrs_add_animation(b, s, "a", 1, 0, 1.0f, 0u, nullptr) == -1);      // zero angles
    CHECK(dtrs_add_animation(b, 9, "a", 1, 1, 1.0f, 0u, nullptr) == -1);      // bad sprite index

    CHECK(dtrs_save(nullptr, "x.dtrs") == DTRS_ERR_INVALID_ARG);
    CHECK(dtrs_save(b, nullptr) == DTRS_ERR_INVALID_ARG);

    dtrs_free_builder(b);
}

TEST_CASE("DTRS: query API is null / range safe")
{
    dtrs_builder* b = dtrs_new_builder();
    REQUIRE(b != nullptr);
    REQUIRE(dtrs_add_sprite(b, "s", 2, 2, DTRS_PIVOT_CENTER) == 0);
    REQUIRE(dtrs_add_animation(b, 0, "a", 1, 1, 1.0f, 0u, nullptr) == 0);

    dtrs_pack* pack = nullptr;
    REQUIRE(save_and_load(b, &pack) == DTRS_OK);
    dtrs_free_builder(b);

    CHECK(dtrs_pack_sprite_count(nullptr) == 0);
    CHECK(dtrs_pack_find_sprite(pack, nullptr) == -1);
    CHECK(dtrs_pack_sprite_name(pack, 5) == nullptr);                         // out of range
    CHECK(dtrs_sprite_get_info(pack, 5, nullptr, nullptr, nullptr, nullptr) == DTRS_ERR_INVALID_ARG);
    CHECK(dtrs_animation_get_info(pack, 0, 5, nullptr, nullptr, nullptr, nullptr) == DTRS_ERR_INVALID_ARG);
    DTR_ColorRGBA8888 one;
    CHECK(dtrs_animation_decode_grid(pack, 5, 0, 0, 0, &one) == DTRS_ERR_INVALID_ARG);
    CHECK(dtrs_animation_decode_grid(pack, 0, 0, 0, 0, nullptr) == DTRS_ERR_INVALID_ARG);

    dtrs_free_pack(pack);
}

TEST_CASE("DTRS: load rejects a corrupt / missing file")
{
    dtrs_pack* pack = nullptr;

    CHECK(dtrs_load(nullptr, &pack) == DTRS_ERR_INVALID_ARG);
    CHECK(dtrs_load("this_dtrs_does_not_exist.dtrs", &pack) == DTRS_ERR_IO);

    // A file long enough for the 16-byte header but with bad magic.
    const char* path = "voxtrot_dtrs_badmagic.dtrs";
    FILE* f = std::fopen(path, "wb");
    REQUIRE(f != nullptr);
    const unsigned char bogus[16] = { 'N', 'O', 'P', 'E' };   // rest zero-filled
    std::fwrite(bogus, 1, sizeof bogus, f);
    std::fclose(f);

    CHECK(dtrs_load(path, &pack) == DTRS_ERR_BAD_MAGIC);
    CHECK(pack == nullptr);
    std::remove(path);
}
