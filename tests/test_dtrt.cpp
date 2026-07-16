// test_dtrt.cpp - unit tests for the .dtrt terrain format (dtrt/dtrt.c).
//
// Focus of this suite: the compression stages of dtrt_save() as observed through
// a full save -> load round-trip:
//   1. exact column deduplication  (identical column sequences share one slice
//      of the shared voxel pool, incl. same-shape columns at different
//      height_offset);
//   2. sub-column reuse            (a column that is a contiguous sub-portion of
//      a longer column reuses that longer column's slice instead of appending
//      its own copy);
//   3. chunk deduplication (v4)    (identical DTRT_CHUNK_DIM^2 regions collapse to
//      one shared chunk; same shape at a different elevation shares the chunk and
//      differs only by the per-cell i8 base).
//
// The loaded map exposes a chunked layout (chunk_pool + per-level chunk tables),
// so columns are read back through dtr_terrain_column_at(). Column offsets into the
// shared voxel pool still prove stages 1-2:
//   - dedup  => two columns resolve to the SAME offset;
//   - reuse  => the short column's [offset, offset+nb) range lies INSIDE the
//               long column's range, and the pooled bytes match.
//
// Isolation trick for the exact-offset assertions: a 2x1 map has height 1, so
// build_mip_levels() generates no mip levels (height>>1 == 0). The shared pool
// then contains ONLY the two level-0 columns, making offsets fully predictable.

#include "doctest.h"

#include <cstdint>
#include <cstring>
#include <cstdio>

#include "dtrt/dtrt.h"   // C API (wrapped in extern "C" for C++ consumers)

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

namespace {

// Morton z-order index, identical to dtrt.c's dtrt_zorder / the terrain renderer
// convention. Used to translate (cx, cy) into the loaded chunk table.
uint32_t zorder(uint32_t x, uint32_t y)
{
    x &= 0x0000ffffu;
    x = (x | (x << 8)) & 0x00FF00FFu;
    x = (x | (x << 4)) & 0x0F0F0F0Fu;
    x = (x | (x << 2)) & 0x33333333u;
    x = (x | (x << 1)) & 0x55555555u;

    y &= 0x0000ffffu;
    y = (y | (y << 8)) & 0x00FF00FFu;
    y = (y | (y << 4)) & 0x0F0F0F0Fu;
    y = (y | (y << 2)) & 0x33333333u;
    y = (y | (y << 1)) & 0x55555555u;

    return (y << 1) | x;
}

// Resolves a loaded column at (x, y) of level L through the chunked accessor,
// returning the descriptor by value with its ABSOLUTE height_offset (the chunk
// base folded back in) so the round-trip assertions read like the source data.
DTR_TerrainVoxelColumn col_at(const DTR_TerrainMapVoxel& m, uint8_t L, uint32_t x, uint32_t y)
{
    int32_t base = 0;
    const DTR_TerrainVoxelColumn* c = dtr_terrain_column_at(&m, L, x, y, &base);
    DTR_TerrainVoxelColumn r = *c;
    r.height_offset = (int16_t)(base + (int32_t)c->height_offset);
    return r;
}

// Builds a distinctive voxel from an integer tag so different tags yield
// byte-different voxels (and equal tags byte-identical ones). A voxel is
// exactly 4 bytes; we zero it first so no padding bit is left indeterminate.
DTR_TerrainVoxel mkvox(int tag, uint8_t height)
{
    DTR_TerrainVoxel v;
    std::memset(&v, 0, sizeof v);
    v.color.r = (uint8_t)tag;
    v.color.g = (uint8_t)(tag * 3 + 1);
    v.color.b = (uint8_t)(tag & 0x3F);   // 6-bit field
    v.color.a = (uint8_t)(tag & 0x03);   // 2-bit field
    v.height  = height;
    return v;
}

bool voxeq(const DTR_TerrainVoxel& a, const DTR_TerrainVoxel& b)
{
    return std::memcmp(&a, &b, sizeof(DTR_TerrainVoxel)) == 0;
}

// Save the terrain to a temp file and load it straight back. The temp file is
// removed before returning. Returns DTRT_OK only if both stages succeeded.
dtrt_result save_and_load(const dtrt_terrain* t, DTR_TerrainMapVoxel* out_map)
{
    const char* path = "voxtrot_dtrt_selftest.dtrt";
    dtrt_result r = dtrt_save(t, path);
    if (r != DTRT_OK)
        return r;
    r = dtrt_load(path, out_map);
    std::remove(path);
    return r;
}

// Deterministic per-(x, y) column used by the round-trip integrity test. Writes
// the voxels to `out` (capacity >= 5), the base elevation to `*ho`, returns the
// voxel count.
uint32_t gen_column(uint32_t x, uint32_t y, DTR_TerrainVoxel* out, int16_t* ho)
{
    const uint32_t nb = 1u + ((x * 7u + y * 3u) % 5u);
    *ho = (int16_t)(x + y);
    for (uint32_t v = 0; v < nb; v++)
        out[v] = mkvox((int)(x * 31u + y * 17u + v), (uint8_t)(1u + (v % 3u)));
    return nb;
}

} // namespace

// ---------------------------------------------------------------------------
// Exact deduplication
// ---------------------------------------------------------------------------

TEST_CASE("DTR: identical columns are deduplicated (share one pool slice)")
{
    // Two byte-identical columns placed on an isolated 2x1 map (no mip levels).
    DTR_TerrainVoxel col[3] = { mkvox(1, 4), mkvox(2, 7), mkvox(3, 2) };

    dtrt_terrain* t = dtrt_new_terrain(2, 1);
    REQUIRE(t != nullptr);
    REQUIRE(dtrt_push_voxel_column(t, col, 3, 0, 0, 0) == DTRT_OK);
    REQUIRE(dtrt_push_voxel_column(t, col, 3, 0, 1, 0) == DTRT_OK);

    DTR_TerrainMapVoxel map;
    REQUIRE(save_and_load(t, &map) == DTRT_OK);
    dtrt_free_terrain(t);

    const DTR_TerrainVoxelColumn c0 = col_at(map, 0, 0, 0);
    const DTR_TerrainVoxelColumn c1 = col_at(map, 0, 1, 0);

    CHECK(c0.nb_voxels == 3);
    CHECK(c1.nb_voxels == 3);
    // The essence of dedup: both columns resolve to the SAME pool offset.
    CHECK_MESSAGE(c0.index_start_voxel == c1.index_start_voxel,
                  "identical columns must share the same voxel-pool slice");
    // ...and the shared slice really is the pushed sequence.
    for (uint32_t i = 0; i < 3; i++)
        CHECK(voxeq(map.voxel_pool[c0.index_start_voxel + i], col[i]));

    dtrt_free_loaded_map(&map);
}

TEST_CASE("DTR: a whole 8x8 map of identical columns collapses to one slice")
{
    DTR_TerrainVoxel col[4] = { mkvox(9, 1), mkvox(8, 5), mkvox(7, 3), mkvox(6, 6) };

    dtrt_terrain* t = dtrt_new_terrain(8, 8);
    REQUIRE(t != nullptr);
    for (uint32_t y = 0; y < 8; y++)
        for (uint32_t x = 0; x < 8; x++)
            REQUIRE(dtrt_push_voxel_column(t, col, 4, 0, x, y) == DTRT_OK);

    DTR_TerrainMapVoxel map;
    REQUIRE(save_and_load(t, &map) == DTRT_OK);
    dtrt_free_terrain(t);

    const uint32_t shared = col_at(map, 0, 0, 0).index_start_voxel;
    for (uint32_t y = 0; y < 8; y++)
    {
        for (uint32_t x = 0; x < 8; x++)
        {
            const DTR_TerrainVoxelColumn c = col_at(map, 0, x, y);
            CHECK(c.nb_voxels == 4);
            CHECK(c.index_start_voxel == shared);   // all 64 columns dedup to one slice
        }
    }
    for (uint32_t i = 0; i < 4; i++)
        CHECK(voxeq(map.voxel_pool[shared + i], col[i]));

    dtrt_free_loaded_map(&map);
}

TEST_CASE("DTR: same shape at different height_offset shares voxel data")
{
    // The voxel *sequence* is identical; only the base elevation differs. dtrt
    // stores height_offset separately, so the voxels must still be deduplicated.
    DTR_TerrainVoxel col[4] = { mkvox(5, 2), mkvox(6, 2), mkvox(7, 2), mkvox(8, 2) };

    dtrt_terrain* t = dtrt_new_terrain(2, 1);
    REQUIRE(t != nullptr);
    REQUIRE(dtrt_push_voxel_column(t, col, 4, 10, 0, 0) == DTRT_OK);
    REQUIRE(dtrt_push_voxel_column(t, col, 4, 50, 1, 0) == DTRT_OK);

    DTR_TerrainMapVoxel map;
    REQUIRE(save_and_load(t, &map) == DTRT_OK);
    dtrt_free_terrain(t);

    const DTR_TerrainVoxelColumn c0 = col_at(map, 0, 0, 0);
    const DTR_TerrainVoxelColumn c1 = col_at(map, 0, 1, 0);

    CHECK(c0.index_start_voxel == c1.index_start_voxel);   // shared voxels
    CHECK(c0.height_offset == 10);                          // distinct elevations (absolute)
    CHECK(c1.height_offset == 50);
    CHECK(c0.nb_voxels == 4);
    CHECK(c1.nb_voxels == 4);

    dtrt_free_loaded_map(&map);
}

TEST_CASE("DTR: distinct columns are NOT merged")
{
    // Different content, same length, both shorter than the sub-window (4), so
    // neither can be a sub-portion of the other: they must get distinct slices.
    DTR_TerrainVoxel a[3] = { mkvox(1, 1), mkvox(2, 1), mkvox(3, 1) };
    DTR_TerrainVoxel b[3] = { mkvox(100, 1), mkvox(101, 1), mkvox(102, 1) };

    dtrt_terrain* t = dtrt_new_terrain(2, 1);
    REQUIRE(t != nullptr);
    REQUIRE(dtrt_push_voxel_column(t, a, 3, 0, 0, 0) == DTRT_OK);
    REQUIRE(dtrt_push_voxel_column(t, b, 3, 0, 1, 0) == DTRT_OK);

    DTR_TerrainMapVoxel map;
    REQUIRE(save_and_load(t, &map) == DTRT_OK);
    dtrt_free_terrain(t);

    const DTR_TerrainVoxelColumn c0 = col_at(map, 0, 0, 0);
    const DTR_TerrainVoxelColumn c1 = col_at(map, 0, 1, 0);

    CHECK(c0.index_start_voxel != c1.index_start_voxel);
    for (uint32_t i = 0; i < 3; i++)
    {
        CHECK(voxeq(map.voxel_pool[c0.index_start_voxel + i], a[i]));
        CHECK(voxeq(map.voxel_pool[c1.index_start_voxel + i], b[i]));
    }

    dtrt_free_loaded_map(&map);
}

// ---------------------------------------------------------------------------
// Sub-column reuse
// ---------------------------------------------------------------------------

TEST_CASE("DTR: a sub-column reuses a slice of the longer column")
{
    // long = 8 voxels; short = its contiguous slice [2, 7). short must NOT be
    // appended: it reuses the long column's pool slice at long.offset + 2.
    // (short length 5 >= DTRT_SUBWIN(4), the minimum for sub-portion matching.)
    DTR_TerrainVoxel lng[8];
    for (int i = 0; i < 8; i++)
        lng[i] = mkvox(10 + i, (uint8_t)(1 + i));

    DTR_TerrainVoxel shrt[5];
    for (int i = 0; i < 5; i++)
        shrt[i] = lng[2 + i];   // byte-identical slice of `lng`

    dtrt_terrain* t = dtrt_new_terrain(2, 1);
    REQUIRE(t != nullptr);
    REQUIRE(dtrt_push_voxel_column(t, lng, 8, 0, 0, 0) == DTRT_OK);
    REQUIRE(dtrt_push_voxel_column(t, shrt, 5, 0, 1, 0) == DTRT_OK);

    DTR_TerrainMapVoxel map;
    REQUIRE(save_and_load(t, &map) == DTRT_OK);
    dtrt_free_terrain(t);

    const DTR_TerrainVoxelColumn cl = col_at(map, 0, 0, 0);   // long
    const DTR_TerrainVoxelColumn cs = col_at(map, 0, 1, 0);   // short

    REQUIRE(cl.nb_voxels == 8);
    REQUIRE(cs.nb_voxels == 5);

    // Longest sequence is appended first (build_pool sorts longest-first).
    CHECK(cl.index_start_voxel == 0);
    // Reuse: the short column starts 2 voxels into the long column's slice.
    CHECK_MESSAGE(cs.index_start_voxel == cl.index_start_voxel + 2,
                  "sub-column must reuse the longer column's shared slice");

    // Containment: short's range lies fully inside long's range.
    CHECK(cs.index_start_voxel >= cl.index_start_voxel);
    CHECK(cs.index_start_voxel + cs.nb_voxels <= cl.index_start_voxel + cl.nb_voxels);

    // Pooled bytes are correct for both columns.
    for (uint32_t i = 0; i < 8; i++)
        CHECK(voxeq(map.voxel_pool[cl.index_start_voxel + i], lng[i]));
    for (uint32_t i = 0; i < 5; i++)
        CHECK(voxeq(map.voxel_pool[cs.index_start_voxel + i], shrt[i]));

    dtrt_free_loaded_map(&map);
}

// ---------------------------------------------------------------------------
// Chunk deduplication (v4)
// ---------------------------------------------------------------------------

TEST_CASE("DTR: identical 16x16 regions collapse to one shared chunk")
{
    // 32x32 -> level 0 is a 2x2 grid of DTRT_CHUNK_DIM(16) chunks. Fill chunk cell
    // (0,0) and chunk cell (1,1) with the SAME per-local-position geometry; the two
    // deduplicate to one chunk, so their chunk-table indices must match.
    REQUIRE((uint32_t)DTRT_CHUNK_DIM == 16u);

    dtrt_terrain* t = dtrt_new_terrain(32, 32);
    REQUIRE(t != nullptr);
    for (uint32_t ly = 0; ly < 16; ly++)
        for (uint32_t lx = 0; lx < 16; lx++)
        {
            DTR_TerrainVoxel v[2] = { mkvox((int)(lx * 5u + ly), (uint8_t)(2 + (lx & 3u))),
                                      mkvox((int)(ly * 7u + lx), (uint8_t)(1 + (ly & 3u))) };
            const int16_t ho = (int16_t)lx;
            REQUIRE(dtrt_push_voxel_column(t, v, 2, ho, lx,        ly)        == DTRT_OK);
            REQUIRE(dtrt_push_voxel_column(t, v, 2, ho, 16u + lx,  16u + ly)  == DTRT_OK);
        }

    DTR_TerrainMapVoxel map;
    REQUIRE(save_and_load(t, &map) == DTRT_OK);
    dtrt_free_terrain(t);

    const DTR_TerrainChunkRef r00 = map.mip_chunk_table[0][zorder(0, 0)];
    const DTR_TerrainChunkRef r11 = map.mip_chunk_table[0][zorder(1, 1)];
    CHECK_MESSAGE(DTR_CHUNKREF_INDEX(r00) == DTR_CHUNKREF_INDEX(r11),
                  "identical regions must share one chunk in the pool");
    CHECK(DTR_CHUNKREF_BASE(r00) == DTR_CHUNKREF_BASE(r11));   // same elevation -> same base

    // A couple of columns still reconstruct correctly through both cells.
    CHECK(voxeq(map.voxel_pool[col_at(map, 0, 3, 4).index_start_voxel],
                map.voxel_pool[col_at(map, 0, 19, 20).index_start_voxel]));

    dtrt_free_loaded_map(&map);
}

TEST_CASE("DTR: same region shifted in elevation shares the chunk, differs by base")
{
    // Two 16x16 regions with identical geometry but one raised by +20: the chunk
    // is normalized against its i8 base, so both dedup to ONE chunk and differ only
    // by the per-cell base.
    dtrt_terrain* t = dtrt_new_terrain(32, 32);
    REQUIRE(t != nullptr);
    for (uint32_t ly = 0; ly < 16; ly++)
        for (uint32_t lx = 0; lx < 16; lx++)
        {
            DTR_TerrainVoxel v[3] = { mkvox((int)(lx + ly), (uint8_t)3),
                                      mkvox((int)(lx * 2u + ly), (uint8_t)2),
                                      mkvox((int)(ly * 2u + lx), (uint8_t)4) };
            const int16_t ho = (int16_t)(lx & 7u);
            REQUIRE(dtrt_push_voxel_column(t, v, 3, ho,               lx,       ly)       == DTRT_OK);
            REQUIRE(dtrt_push_voxel_column(t, v, 3, (int16_t)(ho + 20), 16u + lx, 16u + ly) == DTRT_OK);
        }

    DTR_TerrainMapVoxel map;
    REQUIRE(save_and_load(t, &map) == DTRT_OK);
    dtrt_free_terrain(t);

    const DTR_TerrainChunkRef r00 = map.mip_chunk_table[0][zorder(0, 0)];
    const DTR_TerrainChunkRef r11 = map.mip_chunk_table[0][zorder(1, 1)];
    CHECK_MESSAGE(DTR_CHUNKREF_INDEX(r00) == DTR_CHUNKREF_INDEX(r11),
                  "vertically-shifted identical regions must share one chunk");
    CHECK(DTR_CHUNKREF_BASE(r11) - DTR_CHUNKREF_BASE(r00) == 20);

    // Absolute elevations differ by exactly 20 at matching local positions.
    CHECK(col_at(map, 0, 5, 6).height_offset + 20 == col_at(map, 0, 21, 22).height_offset);

    dtrt_free_loaded_map(&map);
}

// ---------------------------------------------------------------------------
// Round-trip integrity (with mipmaps enabled)
// ---------------------------------------------------------------------------

TEST_CASE("DTR: 64x64 round-trip reconstructs every level-0 column exactly")
{
    // 64x64 so the mip pyramid keeps several levels under the DTRT_MIP_MIN_DIM(16)
    // floor: 64 -> 32 -> 16 => 3 levels (8/4/2/1 are dropped, below one chunk).
    const uint32_t N = 64;
    dtrt_terrain* t = dtrt_new_terrain(N, N);
    REQUIRE(t != nullptr);

    DTR_TerrainVoxel buf[5];
    int16_t ho;
    for (uint32_t y = 0; y < N; y++)
        for (uint32_t x = 0; x < N; x++)
        {
            const uint32_t nb = gen_column(x, y, buf, &ho);
            REQUIRE(dtrt_push_voxel_column(t, buf, nb, ho, x, y) == DTRT_OK);
        }

    DTR_TerrainMapVoxel map;
    REQUIRE(save_and_load(t, &map) == DTRT_OK);
    dtrt_free_terrain(t);

    CHECK((uint32_t)map.width == N);
    CHECK((uint32_t)map.height == N);
    CHECK(map.mip_level_count == 3);   // 64, 32, 16 (floor at DTRT_MIP_MIN_DIM)
    CHECK((uint32_t)map.chunk_dim == (uint32_t)DTRT_CHUNK_DIM);
    CHECK(map.chunk_pool != nullptr);
    CHECK(map.chunk_count > 0u);
    for (uint8_t L = 0; L < map.mip_level_count; L++)
        CHECK(map.mip_chunk_table[L] != nullptr);

    for (uint32_t y = 0; y < N; y++)
    {
        for (uint32_t x = 0; x < N; x++)
        {
            DTR_TerrainVoxel exp[5];
            int16_t exp_ho;
            const uint32_t exp_nb = gen_column(x, y, exp, &exp_ho);

            const DTR_TerrainVoxelColumn c = col_at(map, 0, x, y);
            CHECK(c.nb_voxels == exp_nb);
            CHECK(c.height_offset == exp_ho);
            for (uint32_t v = 0; v < exp_nb; v++)
                CHECK(voxeq(map.voxel_pool[c.index_start_voxel + v], exp[v]));
        }
    }

    dtrt_free_loaded_map(&map);
}

// ---------------------------------------------------------------------------
// API error handling
// ---------------------------------------------------------------------------

TEST_CASE("DTR: API rejects invalid arguments")
{
    // Non power-of-2 / oversized dimensions -> NULL.
    CHECK(dtrt_new_terrain(3, 4) == nullptr);
    CHECK(dtrt_new_terrain(0, 8) == nullptr);
    CHECK(dtrt_new_terrain(8, 16384) == nullptr);

    dtrt_terrain* t = dtrt_new_terrain(4, 4);
    REQUIRE(t != nullptr);

    DTR_TerrainVoxel v = mkvox(1, 1);
    CHECK(dtrt_push_voxel_column(t, &v, 1, 0, 4, 0) == DTRT_ERR_INVALID_ARG);  // x out of range
    CHECK(dtrt_push_voxel_column(t, &v, 1, 0, 0, 4) == DTRT_ERR_INVALID_ARG);  // y out of range
    CHECK(dtrt_push_voxel_column(t, nullptr, 1, 0, 0, 0) == DTRT_ERR_INVALID_ARG); // null voxels
    CHECK(dtrt_push_voxel_column(t, &v, 0, 0, 0, 0) == DTRT_ERR_INVALID_ARG);  // empty column

    CHECK(dtrt_save(nullptr, "x.dtrt") == DTRT_ERR_INVALID_ARG);
    CHECK(dtrt_save(t, nullptr) == DTRT_ERR_INVALID_ARG);

    dtrt_free_terrain(t);
}

TEST_CASE("DTR: load rejects a corrupt / missing file")
{
    DTR_TerrainMapVoxel map;

    CHECK(dtrt_load(nullptr, &map) == DTRT_ERR_INVALID_ARG);
    CHECK(dtrt_load("this_file_does_not_exist.dtrt", &map) == DTRT_ERR_IO);

    // A file that is long enough to read the 16-byte header but has bad magic.
    const char* path = "voxtrot_dtrt_badmagic.dtrt";
    FILE* f = std::fopen(path, "wb");
    REQUIRE(f != nullptr);
    const unsigned char bogus[16] = { 'N', 'O', 'P', 'E' };   // rest zero-filled
    std::fwrite(bogus, 1, sizeof bogus, f);
    std::fclose(f);

    CHECK(dtrt_load(path, &map) == DTRT_ERR_BAD_MAGIC);
    std::remove(path);
}
