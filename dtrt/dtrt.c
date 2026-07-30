// dtrt.c - .dtrt terrain file format implementation. See dtrt.h.

#include "dtrt.h"
#include "dtr_terrain_renderer.h"   // full DTR_TerrainVoxel / DTR_TerrainVoxelColumn / DTR_TerrainMapVoxel definitions

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <assert.h>

#include <zstd.h>

// Payload compression tuning (save side). The payload is dominated by long,
// low-entropy runs that repeat across the whole map, so long-distance matching
// with a large window is what actually pays off here.
//   - level 19 is the strongest setting below zstd's --ultra tier (good ratio,
//     reasonable encoder memory). Bump toward ZSTD_maxCLevel() (22) for a bit
//     more if save time / RAM are not a concern.
//   - windowLog 27 (128 MiB) is the default decoder window limit, so streams
//     decode without raising ZSTD_d_windowLogMax on load.
#define DTRT_ZSTD_LEVEL       19
#define DTRT_ZSTD_WINDOW_LOG  27

// Mip pyramid floor: stop generating mip levels once a level would be smaller than
// this on either axis. A chunk holds DTRT_CHUNK_DIM^2 columns, so a level below
// that fits in a single (under-filled) chunk and carries little LOD value; capping
// here keeps every generated level a full chunk grid (no padding) and drops the
// ultra-coarse levels that the renderer rarely selects. Default = DTRT_CHUNK_DIM.
#ifndef DTRT_MIP_MIN_DIM
#define DTRT_MIP_MIN_DIM DTRT_CHUNK_DIM
#endif

// A voxel is exactly 4 bytes (color RGBA8862 = 3 bytes + height = 1 byte). The
// whole format relies on this: voxels are hashed / compared as raw uint32.
typedef char dtrt_static_assert_voxel_size[(sizeof(DTR_TerrainVoxel) == 4) ? 1 : -1];

// ---------------------------------------------------------------------------
// Terrain builder
// ---------------------------------------------------------------------------

struct dtrt_terrain
{
    uint32_t            width;
    uint32_t            height;
    uint32_t            num_columns;        // width * height

    DTR_TerrainVoxel**  col_voxels;         // [num_columns] owned voxel arrays (NULL if unset)
    uint32_t*           col_nb;             // [num_columns] voxel count per column
    int16_t*            col_height_offset;  // [num_columns] base elevation per column
};

static int dtrt_is_pow2(uint32_t v)
{
    return v != 0u && (v & (v - 1u)) == 0u;
}

// Morton z-order column index (same convention as get_voxel_column_at / the
// terrain renderer). Defined here so the file does not depend on the BMI2
// fast path that requires /arch:AVX2.
static uint32_t dtrt_zorder(uint32_t x, uint32_t y)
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

dtrt_terrain* dtrt_new_terrain(uint32_t width, uint32_t height)
{
    if (!dtrt_is_pow2(width) || !dtrt_is_pow2(height) || width > 8192u || height > 8192u)
        return NULL;

    dtrt_terrain* t = (dtrt_terrain*)calloc(1, sizeof(dtrt_terrain));
    if (!t)
        return NULL;

    t->width = width;
    t->height = height;
    t->num_columns = width * height;

    t->col_voxels        = (DTR_TerrainVoxel**)calloc(t->num_columns, sizeof(DTR_TerrainVoxel*));
    t->col_nb            = (uint32_t*)calloc(t->num_columns, sizeof(uint32_t));
    t->col_height_offset = (int16_t*)calloc(t->num_columns, sizeof(int16_t));

    if (!t->col_voxels || !t->col_nb || !t->col_height_offset)
    {
        dtrt_free_terrain(t);
        return NULL;
    }
    return t;
}

void dtrt_free_terrain(dtrt_terrain* t)
{
    if (!t)
        return;
    if (t->col_voxels)
    {
        for (uint32_t i = 0; i < t->num_columns; i++)
            free(t->col_voxels[i]);
        free(t->col_voxels);
    }
    free(t->col_nb);
    free(t->col_height_offset);
    free(t);
}

dtrt_result dtrt_push_voxel_column(dtrt_terrain* t,
                                   const DTR_TerrainVoxel* voxels,
                                   uint32_t nb_voxels,
                                   int16_t height_offset,
                                   uint32_t x, uint32_t y)
{
    if (!t || !voxels || nb_voxels == 0u)
        return DTRT_ERR_INVALID_ARG;
    if (x >= t->width || y >= t->height)
        return DTRT_ERR_INVALID_ARG;

    const uint32_t idx = dtrt_zorder(x, y);

    DTR_TerrainVoxel* copy = (DTR_TerrainVoxel*)malloc((size_t)nb_voxels * sizeof(DTR_TerrainVoxel));
    if (!copy)
        return DTRT_ERR_OOM;
    memcpy(copy, voxels, (size_t)nb_voxels * sizeof(DTR_TerrainVoxel));

    free(t->col_voxels[idx]);               // replace any previous column at (x, y)
    t->col_voxels[idx] = copy;
    t->col_nb[idx] = nb_voxels;
    t->col_height_offset[idx] = height_offset;
    return DTRT_OK;
}

// ---------------------------------------------------------------------------
// Save (serialize + zstd-compress). Gated out of the runtime engine build:
// Voxtrot-VS.exe defines DTR_DECOMPRESS_ONLY and only ever *loads* .dtrt, so the
// entire write path (dedup / mip / chunk machinery + dtrt_save + the zstd
// compressor it pulls in) is not compiled. The dtrt.dll keeps it.
// ---------------------------------------------------------------------------
#ifndef DTR_DECOMPRESS_ONLY

// ---------------------------------------------------------------------------
// Growable byte buffer
// ---------------------------------------------------------------------------

typedef struct
{
    uint8_t*    data;
    size_t      size;
    size_t      cap;
    int         oom;
} dtrt_buf;

static void buf_init(dtrt_buf* b) { b->data = NULL; b->size = 0; b->cap = 0; b->oom = 0; }
static void buf_free(dtrt_buf* b) { free(b->data); buf_init(b); }

static void buf_reserve(dtrt_buf* b, size_t extra)
{
    if (b->oom)
        return;
    if (b->size + extra <= b->cap)
        return;
    size_t cap = b->cap ? b->cap : 1024;
    while (cap < b->size + extra)
        cap *= 2;
    uint8_t* p = (uint8_t*)realloc(b->data, cap);
    if (!p) { b->oom = 1; return; }
    b->data = p;
    b->cap = cap;
}

static void buf_append(dtrt_buf* b, const void* src, size_t n)
{
    buf_reserve(b, n);
    if (b->oom)
        return;
    memcpy(b->data + b->size, src, n);
    b->size += n;
}

static void buf_u8(dtrt_buf* b, uint8_t v)  { buf_append(b, &v, 1); }
static void buf_u16(dtrt_buf* b, uint16_t v){ uint8_t t[2] = { (uint8_t)v, (uint8_t)(v >> 8) }; buf_append(b, t, 2); }
static void buf_u32(dtrt_buf* b, uint32_t v){ uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; buf_append(b, t, 4); }

// ---------------------------------------------------------------------------
// Hash helper for the column sub-portion index (build_pool, below).
//
// The bulk payload is compressed by zstd (see dtrt_save / dtrt_load), not by a
// hand-rolled codec. zstd's large window + long-distance matching + entropy
// coding crush the highly repetitive SoA/delta streams far better than the
// previous built-in 64 KB LZSS could (it had no entropy stage and could not
// reference repeats beyond 64 KB, which is most of them on a large terrain).
// ---------------------------------------------------------------------------

// Window (in voxels) hashed as the sub-portion index key. Hashing several
// leading voxels rather than just the first is essential now that surface-
// voxelized columns overwhelmingly share the same bottom voxel (the "solid
// floor" fill): a single-voxel key funnelled almost every pool position into one
// bucket, so MAX_CANDIDATES was hit immediately and most sub-portion matches
// were missed. A 4-voxel FNV window fills the whole 2^20 head table and keeps
// candidate chains short.
#define DTRT_SUBWIN 4

static uint32_t subwin_hash(const uint32_t* keys)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < DTRT_SUBWIN; i++)
    {
        h ^= keys[i];
        h *= 16777619u;
    }
    return h;
}

// ---------------------------------------------------------------------------
// Column merging
//
// Goal: build a minimal shared voxel pool such that every column's voxel
// sequence appears as a contiguous run in it. Strategy:
//   - exact dedup: identical sequences map to the same pool offset (this also
//     covers same-shape columns sitting at different height_offset, since the
//     offset is stored separately per column);
//   - sub-portion reuse: a sequence that is already a contiguous substring of
//     the pool reuses that slice instead of being appended.
// Distinct sequences are processed longest-first so shorter ones can be found
// inside the larger ones.
// ---------------------------------------------------------------------------

typedef struct
{
    const DTR_TerrainVoxel* voxels;
    uint32_t                nb;
    uint32_t                offset;     // resolved pool offset (filled while building)
} dtrt_distinct;

// FNV-1a over the raw voxel bytes.
static uint32_t seq_hash(const DTR_TerrainVoxel* v, uint32_t nb)
{
    const uint8_t* p = (const uint8_t*)v;
    size_t n = (size_t)nb * 4u;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++)
    {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static int seq_equal(const dtrt_distinct* a, const DTR_TerrainVoxel* v, uint32_t nb)
{
    return a->nb == nb && memcmp(a->voxels, v, (size_t)nb * 4u) == 0;
}

// Open-addressing dedup table: slot -> distinct index (-1 empty).
typedef struct
{
    int32_t*        slots;
    uint32_t        mask;
    dtrt_distinct*  distinct;       // array
    uint32_t        distinct_count;
} dtrt_dedup;

static int dedup_init(dtrt_dedup* d, uint32_t expected)
{
    uint32_t cap = 16;
    while (cap < expected * 2u)
        cap *= 2;
    d->slots = (int32_t*)malloc(cap * sizeof(int32_t));
    d->distinct = (dtrt_distinct*)malloc((expected ? expected : 1u) * sizeof(dtrt_distinct));
    if (!d->slots || !d->distinct)
    {
        free(d->slots); free(d->distinct);
        d->slots = NULL; d->distinct = NULL;
        return -1;
    }
    for (uint32_t i = 0; i < cap; i++)
        d->slots[i] = -1;
    d->mask = cap - 1u;
    d->distinct_count = 0;
    return 0;
}

static void dedup_free(dtrt_dedup* d)
{
    free(d->slots);
    free(d->distinct);
    d->slots = NULL;
    d->distinct = NULL;
}

// Returns the distinct index for the given sequence, inserting it if new.
static uint32_t dedup_intern(dtrt_dedup* d, const DTR_TerrainVoxel* v, uint32_t nb)
{
    uint32_t h = seq_hash(v, nb);
    uint32_t s = h & d->mask;
    while (d->slots[s] != -1)
    {
        uint32_t id = (uint32_t)d->slots[s];
        if (seq_equal(&d->distinct[id], v, nb))
            return id;
        s = (s + 1u) & d->mask;
    }
    uint32_t id = d->distinct_count++;
    d->distinct[id].voxels = v;
    d->distinct[id].nb = nb;
    d->distinct[id].offset = 0;
    d->slots[s] = (int32_t)id;
    return id;
}

// qsort comparator: longest sequence first.
static int distinct_cmp_len_desc(const void* pa, const void* pb)
{
    uint32_t a = (*(dtrt_distinct* const*)pa)->nb;
    uint32_t b = (*(dtrt_distinct* const*)pb)->nb;
    return (a < b) - (a > b);
}

// Substring index over the growing pool: maps the first voxel of a sequence to
// candidate start positions. head[hash] -> position; next[pos] -> prev position.
typedef struct
{
    int32_t*    head;
    uint32_t    head_mask;
    int32_t*    next;       // grows with the pool
    uint32_t    next_cap;
} dtrt_subindex;

static int subindex_init(dtrt_subindex* s, uint32_t pool_cap_hint)
{
    uint32_t hb = 1u << 20;     // 1M buckets
    s->head = (int32_t*)malloc(hb * sizeof(int32_t));
    if (!s->head)
        return -1;
    for (uint32_t i = 0; i < hb; i++)
        s->head[i] = -1;
    s->head_mask = hb - 1u;

    s->next_cap = pool_cap_hint ? pool_cap_hint : 1024u;
    s->next = (int32_t*)malloc(s->next_cap * sizeof(int32_t));
    if (!s->next)
    {
        free(s->head);
        s->head = NULL;
        return -1;
    }
    return 0;
}

static void subindex_free(dtrt_subindex* s)
{
    free(s->head);
    free(s->next);
    s->head = NULL;
    s->next = NULL;
}

static int subindex_grow_next(dtrt_subindex* s, uint32_t needed)
{
    if (needed <= s->next_cap)
        return 0;
    uint32_t cap = s->next_cap;
    while (cap < needed)
        cap *= 2;
    int32_t* p = (int32_t*)realloc(s->next, cap * sizeof(int32_t));
    if (!p)
        return -1;
    s->next = p;
    s->next_cap = cap;
    return 0;
}

// Builds the merged pool and resolves each distinct sequence's offset.
// Returns 0 on success, -1 on OOM. On success *out_pool / *out_count own the
// merged voxel pool (caller frees *out_pool).
static int build_pool(dtrt_dedup* d,
                      DTR_TerrainVoxel** out_pool, uint32_t* out_count)
{
    // Order distinct sequences longest-first.
    dtrt_distinct** order = (dtrt_distinct**)malloc((d->distinct_count ? d->distinct_count : 1u) * sizeof(dtrt_distinct*));
    if (!order)
        return -1;
    for (uint32_t i = 0; i < d->distinct_count; i++)
        order[i] = &d->distinct[i];
    qsort(order, d->distinct_count, sizeof(dtrt_distinct*), distinct_cmp_len_desc);

    dtrt_subindex idx;
    if (subindex_init(&idx, 1u << 16) != 0)
    {
        free(order);
        return -1;
    }

    dtrt_buf pool;      // raw voxel bytes
    buf_init(&pool);

    const uint32_t MAX_CANDIDATES = 64;     // cap substring probing for speed

    for (uint32_t oi = 0; oi < d->distinct_count; oi++)
    {
        dtrt_distinct* seq = order[oi];
        uint32_t nb = seq->nb;
        uint32_t pool_voxels = (uint32_t)(pool.size / 4u);

        const uint32_t* seq_keys = (const uint32_t*)seq->voxels;
        const uint32_t* pool_keys = (const uint32_t*)pool.data;

        int found = -1;
        if (nb >= DTRT_SUBWIN && nb <= pool_voxels)
        {
            uint32_t h = subwin_hash(seq_keys) & idx.head_mask;
            int32_t pos = idx.head[h];
            uint32_t tries = 0;
            while (pos >= 0 && tries < MAX_CANDIDATES)
            {
                uint32_t p = (uint32_t)pos;
                if (p + nb <= pool_voxels &&
                    memcmp(pool_keys + p, seq_keys, (size_t)nb * 4u) == 0)
                {
                    found = (int)p;
                    break;
                }
                pos = idx.next[p];
                tries++;
            }
        }

        if (found >= 0)
        {
            seq->offset = (uint32_t)found;
            continue;
        }

        // Append the sequence to the pool and index its voxel positions.
        seq->offset = pool_voxels;
        buf_append(&pool, seq->voxels, (size_t)nb * 4u);
        if (pool.oom) { buf_free(&pool); subindex_free(&idx); free(order); return -1; }

        uint32_t new_count = pool_voxels + nb;
        if (subindex_grow_next(&idx, new_count) != 0)
        {
            buf_free(&pool); subindex_free(&idx); free(order);
            return -1;
        }
        const uint32_t* keys = (const uint32_t*)pool.data;
        // Index every position whose DTRT_SUBWIN-voxel window is fully in-pool.
        // (Positions in the last DTRT_SUBWIN-1 of the pool are left unindexed;
        // missing them only costs a little reuse, never correctness.)
        for (uint32_t p = pool_voxels; p + DTRT_SUBWIN <= new_count; p++)
        {
            uint32_t h = subwin_hash(keys + p) & idx.head_mask;
            idx.next[p] = idx.head[h];
            idx.head[h] = (int32_t)p;
        }
    }

    subindex_free(&idx);
    free(order);

    *out_pool = (DTR_TerrainVoxel*)pool.data;       // ownership transferred
    *out_count = (uint32_t)(pool.size / 4u);
    return 0;
}

// ---------------------------------------------------------------------------
// Mipmap generation
//
// Each level L is the 2x2 merge of level L-1: column (x, y) of level L combines
// columns (2x,2y), (2x+1,2y), (2x,2y+1), (2x+1,2y+1) of level L-1. World Z is NOT
// rescaled, so a level-L column describes the same world silhouette as the 4^L
// fine columns it covers (the renderer's projection stays correct).
//
// Merge strategy = per-Z majority vote: every source column is reconstructed into
// an absolute-Z opaque profile, then for each unit of Z the merged column is
// opaque iff >= 2 of the 4 sources are, with color = average of the contributors.
// ---------------------------------------------------------------------------

// One mip level's raw (un-deduplicated) columns. Level 0 aliases the builder's
// own arrays (owned == 0); generated levels own their arrays (owned == 1).
typedef struct
{
    uint32_t            width;
    uint32_t            height;
    uint32_t            num_columns;        // width * height
    DTR_TerrainVoxel**  col_voxels;         // [num_columns], NULL if empty
    uint32_t*           col_nb;             // [num_columns]
    int16_t*            col_height_offset;  // [num_columns]
    int                 owned;
} dtrt_level;

// Color saturation (max channel - min channel) at/above which a source voxel is
// considered "salient" (a vivid landmark, e.g. the red/blue markers). A salient
// source forces the merged column opaque even when it is a minority, and its color
// is weighted heavily, so high-contrast thin features survive the 2x2 downsample
// instead of being averaged/voted away. Tune up to keep fewer features.
#define DTRT_MERGE_SALIENT_SAT 96u

// Per-level color-merge base tolerance (Linf over R/G/B, 0..255). Coarser mip
// levels fuse adjacent opaque voxels whose colors are merely CLOSE (not just
// identical after quantization), collapsing tall multi-band columns into fewer
// voxels -> fewer draw commands for distant views. The tolerance doubles per
// level (base << (level-1)) and saturates at 255, so very coarse levels merge a
// whole opaque run into a single voxel. Set to 0 to disable (exact-match only).
#ifndef DTRT_MIP_COLOR_MERGE_BASE
#define DTRT_MIP_COLOR_MERGE_BASE 4
#endif

// Reusable per-call scratch for the merge: Z-indexed accumulators plus a growable
// voxel buffer, so the per-column merge does not malloc/free on every call.
// Colors are accumulated SATURATION-WEIGHTED (weight = 1 + saturation) so vivid
// colors dominate dull ones instead of being diluted by a plain mean.
typedef struct
{
    int32_t     cap;        // capacity of the per-Z arrays (in Z units)
    uint8_t*    cnt;        // [cap] number of present (a != 0) sources at this Z
    uint8_t*    sal;        // [cap] number of present *salient* sources at this Z
    uint32_t*   wsum;       // [cap] sum of weights over ALL present sources
    uint32_t*   wr;         // [cap] sum of weight*red   (all present)
    uint32_t*   wg;         // [cap] sum of weight*green (all present)
    uint32_t*   wb;         // [cap] sum of weight*blue  (all present)
    uint32_t*   swsum;      // [cap] sum of weights over SALIENT present sources only
    uint32_t*   swr;        // [cap] sum of weight*red   (salient only)
    uint32_t*   swg;        // [cap] sum of weight*green (salient only)
    uint32_t*   swb;        // [cap] sum of weight*blue  (salient only)
    dtrt_buf    vox;        // accumulates the merged column's voxels
} dtrt_merge_scratch;

static void merge_scratch_init(dtrt_merge_scratch* s)
{
    s->cap = 0; s->cnt = NULL; s->sal = NULL;
    s->wsum = NULL; s->wr = NULL; s->wg = NULL; s->wb = NULL;
    s->swsum = NULL; s->swr = NULL; s->swg = NULL; s->swb = NULL;
    buf_init(&s->vox);
}

static void merge_scratch_free(dtrt_merge_scratch* s)
{
    free(s->cnt); free(s->sal);
    free(s->wsum); free(s->wr); free(s->wg); free(s->wb);
    free(s->swsum); free(s->swr); free(s->swg); free(s->swb);
    buf_free(&s->vox);
    merge_scratch_init(s);
}

static int merge_scratch_ensure(dtrt_merge_scratch* s, int32_t need)
{
    if (need <= s->cap)
        return 0;
    int32_t cap = s->cap ? s->cap : 256;
    while (cap < need)
        cap *= 2;
    uint8_t*  cnt   = (uint8_t*) realloc(s->cnt,   (size_t)cap);
    uint8_t*  sal   = (uint8_t*) realloc(s->sal,   (size_t)cap);
    uint32_t* wsum  = (uint32_t*)realloc(s->wsum,  (size_t)cap * sizeof(uint32_t));
    uint32_t* wr    = (uint32_t*)realloc(s->wr,    (size_t)cap * sizeof(uint32_t));
    uint32_t* wg    = (uint32_t*)realloc(s->wg,    (size_t)cap * sizeof(uint32_t));
    uint32_t* wb    = (uint32_t*)realloc(s->wb,    (size_t)cap * sizeof(uint32_t));
    uint32_t* swsum = (uint32_t*)realloc(s->swsum, (size_t)cap * sizeof(uint32_t));
    uint32_t* swr   = (uint32_t*)realloc(s->swr,   (size_t)cap * sizeof(uint32_t));
    uint32_t* swg   = (uint32_t*)realloc(s->swg,   (size_t)cap * sizeof(uint32_t));
    uint32_t* swb   = (uint32_t*)realloc(s->swb,   (size_t)cap * sizeof(uint32_t));
    if (cnt)   s->cnt   = cnt;
    if (sal)   s->sal   = sal;
    if (wsum)  s->wsum  = wsum;
    if (wr)    s->wr    = wr;
    if (wg)    s->wg    = wg;
    if (wb)    s->wb    = wb;
    if (swsum) s->swsum = swsum;
    if (swr)   s->swr   = swr;
    if (swg)   s->swg   = swg;
    if (swb)   s->swb   = swb;
    if (!cnt || !sal || !wsum || !wr || !wg || !wb || !swsum || !swr || !swg || !swb)
        return -1;
    s->cap = cap;
    return 0;
}

// Appends a run of `len` voxels of the given color (split into <=255 chunks since
// the height field is a uint8).
static void merge_emit_run(dtrt_buf* out, DTR_ColorRGBA8862 color, int32_t len)
{
    while (len > 0)
    {
        int32_t chunk = len > 255 ? 255 : len;
        DTR_TerrainVoxel v;
        v.color = color;
        v.height = (uint8_t)chunk;
        buf_append(out, &v, sizeof(DTR_TerrainVoxel));
        len -= chunk;
    }
}

// Coverage-weighted average colour at a single Z of the merge accumulators,
// quantized to the on-disk RGBA8862. Salient sources win outright if any (their
// colour is averaged among salient-only), else plain weighted mean. This is the
// per-Z building block used to RLE opaque runs by colour (see merge_4_columns).
static DTR_ColorRGBA8862 mip_color_at(const dtrt_merge_scratch* s, int32_t k)
{
    const uint32_t den = s->swsum[k] ? s->swsum[k] : (s->wsum[k] ? s->wsum[k] : 1u);
    const uint32_t cr = s->swsum[k] ? s->swr[k] : s->wr[k];
    const uint32_t cg = s->swsum[k] ? s->swg[k] : s->wg[k];
    const uint32_t cb = s->swsum[k] ? s->swb[k] : s->wb[k];
    DTR_ColorRGBA8888 avg;
    avg.r = (uint8_t)(cr / den);
    avg.g = (uint8_t)(cg / den);
    avg.b = (uint8_t)(cb / den);
    avg.a = 255;
    return dtr_color_rgba8888_to_rgba8862(avg);
}

// Merges up to nsrc source columns into one. On success writes the merged column
// (malloc'd, ownership transferred) to *out_vox / *out_nb / *out_ho; an empty
// result yields *out_vox = NULL, *out_nb = 0. Returns 0 on success, -1 on OOM.
static int merge_4_columns(const DTR_TerrainVoxel* const* src_vox,
                           const uint32_t* src_nb,
                           const int16_t* src_ho,
                           int nsrc,
                           int mip_level,           // level being produced (1 = finest mip)
                           dtrt_merge_scratch* s,
                           DTR_TerrainVoxel** out_vox,
                           uint32_t* out_nb,
                           int16_t* out_ho)
{
    *out_vox = NULL;
    *out_nb = 0;
    *out_ho = 0;

    // 1. Combined absolute-Z range over the present (non-empty) sources.
    int32_t zmin = 0x7fffffff, zmax = -0x7fffffff;
    int any = 0;
    for (int i = 0; i < nsrc; i++)
    {
        if (src_nb[i] == 0u || src_vox[i] == NULL)
            continue;
        int32_t top = (int32_t)src_ho[i];
        for (uint32_t v = 0; v < src_nb[i]; v++)
            top += src_vox[i][v].height;
        int32_t bottom = (int32_t)src_ho[i];
        if (bottom < zmin) zmin = bottom;
        if (top > zmax)    zmax = top;
        any = 1;
    }
    if (!any || zmax <= zmin)
        return 0;                       // fully empty merged column

    const int32_t range = zmax - zmin;
    if (merge_scratch_ensure(s, range) != 0)
        return -1;
    memset(s->cnt,   0, (size_t)range);
    memset(s->sal,   0, (size_t)range);
    memset(s->wsum,  0, (size_t)range * sizeof(uint32_t));
    memset(s->wr,    0, (size_t)range * sizeof(uint32_t));
    memset(s->wg,    0, (size_t)range * sizeof(uint32_t));
    memset(s->wb,    0, (size_t)range * sizeof(uint32_t));
    memset(s->swsum, 0, (size_t)range * sizeof(uint32_t));
    memset(s->swr,   0, (size_t)range * sizeof(uint32_t));
    memset(s->swg,   0, (size_t)range * sizeof(uint32_t));
    memset(s->swb,   0, (size_t)range * sizeof(uint32_t));

    // 2. Accumulate each present source's opaque (a != 0) voxels per Z unit,
    //    saturation-weighted so vivid colors dominate dull ones.
    for (int i = 0; i < nsrc; i++)
    {
        if (src_nb[i] == 0u || src_vox[i] == NULL)
            continue;
        int32_t z = (int32_t)src_ho[i];
        for (uint32_t v = 0; v < src_nb[i]; v++)
        {
            const DTR_TerrainVoxel* vx = &src_vox[i][v];
            const int32_t h = (int32_t)vx->height;
            if (vx->color.a != 0)
            {
                const DTR_ColorRGBA8888 c = dtr_color_rgba8862_to_rgba8888(vx->color);
                const uint8_t mx = c.r > c.g ? (c.r > c.b ? c.r : c.b) : (c.g > c.b ? c.g : c.b);
                const uint8_t mn = c.r < c.g ? (c.r < c.b ? c.r : c.b) : (c.g < c.b ? c.g : c.b);
                const uint32_t sat = (uint32_t)(mx - mn);
                const uint32_t w = 1u + sat;                    // saturation weight
                const int is_salient = sat >= DTRT_MERGE_SALIENT_SAT;
                for (int32_t zz = z; zz < z + h; zz++)
                {
                    const int32_t k = zz - zmin;
                    s->cnt[k]++;
                    s->wsum[k] += w;
                    s->wr[k]   += w * c.r;
                    s->wg[k]   += w * c.g;
                    s->wb[k]   += w * c.b;
                    if (is_salient)
                    {
                        s->sal[k]++;
                        s->swsum[k] += w;
                        s->swr[k]   += w * c.r;
                        s->swg[k]   += w * c.g;
                        s->swb[k]   += w * c.b;
                    }
                }
            }
            z += h;
        }
    }

    // A Z is opaque if ANY source covers it (occupancy union), not a majority vote.
    // Majority voting erodes thin/minority-coverage features: a diagonal wall crosses
    // only 1-2 of the 4 cells of a 2x2 block, and if its colour is not salient (grey
    // concrete walls) it falls below both the majority (>=2) and the saliency net and
    // gets voted to AIR -> see-through black holes in the merged column. Worse, the
    // merge is recursive, so the erosion compounds at higher mip levels. Union is the
    // physically correct downsample of occupancy ("is there matter in this coarse
    // cell?") and is monotonic up the pyramid, so walls survive every level; the cost
    // is that a distant thin feature reads ~1 screen column wide (which is correct for
    // a LOD) and air gaps present in only some sub-cells get filled. sal/swsum are
    // still used for the colour choice in mip_color_at.
    #define DTRT_MERGE_OPAQUE(k) (s->cnt[(k)] != 0)

    // 3. First / last opaque Z.
    int32_t first = -1, last = -1;
    for (int32_t k = 0; k < range; k++)
    {
        if (DTRT_MERGE_OPAQUE(k))
        {
            if (first < 0) first = k;
            last = k;
        }
    }
    if (first < 0)
        return 0;                       // nothing opaque -> empty merged column

    // 4. RLE the [first, last] profile into voxels. Air runs split on opacity; each
    //    OPAQUE region is sub-RLE'd by its per-Z quantized (RGBA8862) color, so
    //    vertical color bands (e.g. textured walls from the surface voxelizer)
    //    survive the 2x2 downsample instead of being averaged into one flat color.
    //    Quantizing to the on-disk 8862 bounds fragmentation: adjacent Z whose
    //    averaged colors quantize identically still merge into one voxel.
    s->vox.size = 0;                    // reset (keep capacity)
    const DTR_ColorRGBA8888 air8888 = { 0 };
    const DTR_ColorRGBA8862 air = dtr_color_rgba8888_to_rgba8862(air8888);  // a == 0

    // Color-merge tolerance for this level (see DTRT_MIP_COLOR_MERGE_BASE): doubles
    // per level, saturates at 255. Runs are anchored on their first color, so a run
    // extends while each color stays within `tol` of the FIRST -> per-voxel error is
    // bounded by tol (no unbounded drift along a gradient).
    int tol = 0;
    if (DTRT_MIP_COLOR_MERGE_BASE > 0 && mip_level > 0)
    {
        const int shift = mip_level - 1;
        tol = (shift >= 8) ? 255 : (DTRT_MIP_COLOR_MERGE_BASE << shift);
        if (tol > 255) tol = 255;
    }

    int32_t k = first;
    while (k <= last)
    {
        if (!DTRT_MERGE_OPAQUE(k))
        {
            const int32_t run_start = k;
            while (k <= last && !DTRT_MERGE_OPAQUE(k))
                k++;
            merge_emit_run(&s->vox, air, k - run_start);
            continue;
        }

        // opaque region: one voxel per maximal run of near-equal color (within tol
        // of the run's first color; tol == 0 => exact quantized match).
        const DTR_ColorRGBA8862 run_color = mip_color_at(s, k);
        const DTR_ColorRGBA8888 run8888 = dtr_color_rgba8862_to_rgba8888(run_color);
        const int32_t run_start = k;
        k++;
        while (k <= last && DTRT_MERGE_OPAQUE(k))
        {
            const DTR_ColorRGBA8862 c = mip_color_at(s, k);
            if (tol == 0)
            {
                if (c.rgba[0] != run_color.rgba[0] ||
                    c.rgba[1] != run_color.rgba[1] ||
                    c.rgba[2] != run_color.rgba[2])
                    break;
            }
            else
            {
                const DTR_ColorRGBA8888 c8 = dtr_color_rgba8862_to_rgba8888(c);
                int dr = (int)c8.r - (int)run8888.r; if (dr < 0) dr = -dr;
                int dg = (int)c8.g - (int)run8888.g; if (dg < 0) dg = -dg;
                int db = (int)c8.b - (int)run8888.b; if (db < 0) db = -db;
                const int dmax = dr > dg ? (dr > db ? dr : db) : (dg > db ? dg : db);
                if (dmax > tol)
                    break;
            }
            k++;
        }
        merge_emit_run(&s->vox, run_color, k - run_start);
    }

    #undef DTRT_MERGE_OPAQUE

    // Floor of 2 voxels per merged column: never let the reduction collapse a column
    // to a single span. Split the lone (opaque) voxel into two stacked halves of the
    // same color (visually identical; the renderer re-merges same-color neighbours at
    // draw time, so this costs no extra draw command). Skipped only if the voxel is
    // height 1 and thus cannot split into two positive-height voxels.
    if (s->vox.size == sizeof(DTR_TerrainVoxel))
    {
        DTR_TerrainVoxel* v0 = (DTR_TerrainVoxel*)s->vox.data;
        if (v0->height >= 2)
        {
            DTR_TerrainVoxel top = *v0;
            const uint8_t h_top = (uint8_t)(v0->height / 2);
            v0->height = (uint8_t)(v0->height - h_top);     // bottom keeps the remainder
            top.height = h_top;                             // top half, same color
            buf_append(&s->vox, &top, sizeof(top));
            if (s->vox.oom)
                return -1;
        }
    }

    if (s->vox.oom)
        return -1;

    const uint32_t nb = (uint32_t)(s->vox.size / sizeof(DTR_TerrainVoxel));
    DTR_TerrainVoxel* copy = (DTR_TerrainVoxel*)malloc((size_t)nb * sizeof(DTR_TerrainVoxel));
    if (!copy)
        return -1;
    memcpy(copy, s->vox.data, (size_t)nb * sizeof(DTR_TerrainVoxel));

    *out_vox = copy;
    *out_nb = nb;
    *out_ho = (int16_t)(zmin + first);
    return 0;
}

static void free_levels(dtrt_level* levels, uint8_t count)
{
    for (uint8_t L = 0; L < count; L++)
    {
        if (!levels[L].owned)
            continue;
        if (levels[L].col_voxels)
        {
            for (uint32_t c = 0; c < levels[L].num_columns; c++)
                free(levels[L].col_voxels[c]);
            free(levels[L].col_voxels);
        }
        free(levels[L].col_nb);
        free(levels[L].col_height_offset);
    }
}

// Builds the full mip pyramid. levels[0] aliases the builder; levels[1..] are
// generated and owned. Writes the level count to *out_count. Returns 0 on
// success, -1 on OOM (already-built levels are freed by the caller).
static int build_mip_levels(const dtrt_terrain* t, dtrt_level* levels, uint8_t* out_count)
{
    memset(levels, 0, sizeof(dtrt_level) * DTR_TERRAIN_MAP_MAX_MIP_LEVELS);

    levels[0].width = t->width;
    levels[0].height = t->height;
    levels[0].num_columns = t->num_columns;
    levels[0].col_voxels = t->col_voxels;
    levels[0].col_nb = t->col_nb;
    levels[0].col_height_offset = t->col_height_offset;
    levels[0].owned = 0;

    dtrt_merge_scratch scratch;
    merge_scratch_init(&scratch);

    uint8_t count = 1;
    // Floor at DTRT_MIP_MIN_DIM: only add a level if it stays a full chunk grid
    // (>= DTRT_CHUNK_DIM on both axes). Coarser levels would be single under-filled
    // chunks with little LOD value.
    while (count < DTR_TERRAIN_MAP_MAX_MIP_LEVELS &&
           (levels[count - 1].width >> 1) >= (uint32_t)DTRT_MIP_MIN_DIM &&
           (levels[count - 1].height >> 1) >= (uint32_t)DTRT_MIP_MIN_DIM)
    {
        const dtrt_level* prev = &levels[count - 1];
        dtrt_level* cur = &levels[count];
        cur->width = prev->width >> 1;
        cur->height = prev->height >> 1;
        cur->num_columns = cur->width * cur->height;
        cur->owned = 1;
        cur->col_voxels        = (DTR_TerrainVoxel**)calloc(cur->num_columns, sizeof(DTR_TerrainVoxel*));
        cur->col_nb            = (uint32_t*)calloc(cur->num_columns, sizeof(uint32_t));
        cur->col_height_offset = (int16_t*)calloc(cur->num_columns, sizeof(int16_t));
        if (!cur->col_voxels || !cur->col_nb || !cur->col_height_offset)
        {
            count++;                    // include the partial level so the caller frees it
            merge_scratch_free(&scratch);
            *out_count = count;
            return -1;
        }

        for (uint32_t yy = 0; yy < cur->height; yy++)
        {
            for (uint32_t xx = 0; xx < cur->width; xx++)
            {
                const uint32_t i00 = dtrt_zorder(2u * xx,      2u * yy);
                const uint32_t i10 = dtrt_zorder(2u * xx + 1u, 2u * yy);
                const uint32_t i01 = dtrt_zorder(2u * xx,      2u * yy + 1u);
                const uint32_t i11 = dtrt_zorder(2u * xx + 1u, 2u * yy + 1u);
                const DTR_TerrainVoxel* src_vox[4] = {
                    prev->col_voxels[i00], prev->col_voxels[i10],
                    prev->col_voxels[i01], prev->col_voxels[i11] };
                const uint32_t src_nb[4] = {
                    prev->col_nb[i00], prev->col_nb[i10], prev->col_nb[i01], prev->col_nb[i11] };
                const int16_t src_ho[4] = {
                    prev->col_height_offset[i00], prev->col_height_offset[i10],
                    prev->col_height_offset[i01], prev->col_height_offset[i11] };

                const uint32_t dst = dtrt_zorder(xx, yy);
                DTR_TerrainVoxel* mvox = NULL;
                uint32_t mnb = 0;
                int16_t mho = 0;
                if (merge_4_columns(src_vox, src_nb, src_ho, 4, (int)count, &scratch, &mvox, &mnb, &mho) != 0)
                {
                    count++;
                    merge_scratch_free(&scratch);
                    *out_count = count;
                    return -1;
                }
                cur->col_voxels[dst] = mvox;
                cur->col_nb[dst] = mnb;
                cur->col_height_offset[dst] = mho;
            }
        }
        count++;
    }

    merge_scratch_free(&scratch);
    *out_count = count;
    return 0;
}

// ---------------------------------------------------------------------------
// Chunk dedup (v4)
//
// After the voxel pool is built, every (level, cell) column has a resolved
// descriptor {off, nb, ho}. We group those into DTRT_CHUNK_DIM^2 chunks (local
// z-order), normalize ho against a per-chunk i8 base (min ho, clamped), and dedup
// identical chunks into a shared chunk pool. Two regions with the same geometry
// (even at a different elevation, within the i8 band) collapse to one chunk.
// ---------------------------------------------------------------------------

// One column descriptor as stored/hashed inside a chunk. Must be exactly 8 bytes
// (no padding) so chunks can be hashed / compared as raw bytes, and so it matches
// the resident DTR_TerrainVoxelColumn layout the loader fills.
typedef struct { uint32_t off; uint16_t nb; int16_t ho; } dtrt_coldesc;
typedef char dtrt_static_assert_coldesc_size[(sizeof(dtrt_coldesc) == 8) ? 1 : -1];

typedef struct
{
    int32_t*        slots;      // hash slot -> chunk id (-1 empty)
    uint32_t        slot_mask;
    dtrt_coldesc*   chunks;     // [count * DTRT_CHUNK_AREA] normalized descriptors
    uint32_t        count;
    uint32_t        cap;        // capacity in chunks
} dtrt_chunkdedup;

static int chunkdedup_init(dtrt_chunkdedup* d)
{
    const uint32_t slot_cap = 1u << 14;     // 16384 slots, grown as needed
    d->slots = (int32_t*)malloc(slot_cap * sizeof(int32_t));
    d->cap = 1u << 12;                       // 4096 chunks initial
    d->chunks = (dtrt_coldesc*)malloc((size_t)d->cap * DTRT_CHUNK_AREA * sizeof(dtrt_coldesc));
    if (!d->slots || !d->chunks)
    {
        free(d->slots); free(d->chunks);
        d->slots = NULL; d->chunks = NULL;
        return -1;
    }
    for (uint32_t i = 0; i < slot_cap; i++)
        d->slots[i] = -1;
    d->slot_mask = slot_cap - 1u;
    d->count = 0;
    return 0;
}

static void chunkdedup_free(dtrt_chunkdedup* d)
{
    free(d->slots);
    free(d->chunks);
    d->slots = NULL;
    d->chunks = NULL;
}

static uint32_t chunk_hash(const dtrt_coldesc* c)
{
    const uint8_t* p = (const uint8_t*)c;
    const size_t n = (size_t)DTRT_CHUNK_AREA * sizeof(dtrt_coldesc);
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

static int chunkdedup_rehash(dtrt_chunkdedup* d)
{
    uint32_t new_cap = (d->slot_mask + 1u) << 1;
    int32_t* slots = (int32_t*)malloc(new_cap * sizeof(int32_t));
    if (!slots)
        return -1;
    for (uint32_t i = 0; i < new_cap; i++)
        slots[i] = -1;
    const uint32_t mask = new_cap - 1u;
    for (uint32_t id = 0; id < d->count; id++)
    {
        uint32_t s = chunk_hash(&d->chunks[(size_t)id * DTRT_CHUNK_AREA]) & mask;
        while (slots[s] != -1)
            s = (s + 1u) & mask;
        slots[s] = (int32_t)id;
    }
    free(d->slots);
    d->slots = slots;
    d->slot_mask = mask;
    return 0;
}

// Returns the chunk id for the given normalized chunk (DTRT_CHUNK_AREA descriptors
// in local z-order), inserting it if new. Returns UINT32_MAX on OOM.
static uint32_t chunkdedup_intern(dtrt_chunkdedup* d, const dtrt_coldesc* chunk)
{
    const size_t bytes = (size_t)DTRT_CHUNK_AREA * sizeof(dtrt_coldesc);
    uint32_t h = chunk_hash(chunk);
    uint32_t s = h & d->slot_mask;
    while (d->slots[s] != -1)
    {
        uint32_t id = (uint32_t)d->slots[s];
        if (memcmp(&d->chunks[(size_t)id * DTRT_CHUNK_AREA], chunk, bytes) == 0)
            return id;
        s = (s + 1u) & d->slot_mask;
    }
    // New chunk: grow storage if needed.
    if (d->count >= d->cap)
    {
        uint32_t new_cap = d->cap << 1;
        dtrt_coldesc* p = (dtrt_coldesc*)realloc(d->chunks, (size_t)new_cap * DTRT_CHUNK_AREA * sizeof(dtrt_coldesc));
        if (!p)
            return UINT32_MAX;
        d->chunks = p;
        d->cap = new_cap;
    }
    uint32_t id = d->count++;
    memcpy(&d->chunks[(size_t)id * DTRT_CHUNK_AREA], chunk, bytes);
    d->slots[s] = (int32_t)id;
    // Keep load factor < 0.7.
    if ((d->count * 10u) >= ((d->slot_mask + 1u) * 7u))
    {
        if (chunkdedup_rehash(d) != 0)
            return UINT32_MAX;
    }
    return id;
}

// ---------------------------------------------------------------------------
// Save
// ---------------------------------------------------------------------------

dtrt_result dtrt_save(const dtrt_terrain* t, const char* path)
{
    if (!t || !path)
        return DTRT_ERR_INVALID_ARG;

    dtrt_result result = DTRT_OK;
    const uint32_t NO_SEQ = 0xFFFFFFFFu;

    // 0. Build the full mip pyramid (level 0 aliases the builder).
    dtrt_level levels[DTR_TERRAIN_MAP_MAX_MIP_LEVELS];
    uint8_t mip_level_count = 0;
    if (build_mip_levels(t, levels, &mip_level_count) != 0)
    {
        free_levels(levels, mip_level_count);
        return DTRT_ERR_OOM;
    }

    uint32_t total_columns = 0;
    for (uint8_t L = 0; L < mip_level_count; L++)
        total_columns += levels[L].num_columns;

    // 1. Intern distinct column sequences across ALL levels (exact dedup), so the
    //    voxel pool is shared and index_start_voxel is a global offset.
    dtrt_dedup dedup;
    if (dedup_init(&dedup, total_columns) != 0)
    {
        free_levels(levels, mip_level_count);
        return DTRT_ERR_OOM;
    }

    uint32_t* col_distinct = (uint32_t*)malloc((size_t)total_columns * sizeof(uint32_t));
    if (!col_distinct)
    {
        dedup_free(&dedup);
        free_levels(levels, mip_level_count);
        return DTRT_ERR_OOM;
    }
    uint32_t base = 0;                      // running base into col_distinct per level
    for (uint8_t L = 0; L < mip_level_count; L++)
    {
        const dtrt_level* lv = &levels[L];
        for (uint32_t c = 0; c < lv->num_columns; c++)
        {
            if (lv->col_nb[c] == 0u || lv->col_voxels[c] == NULL)
                col_distinct[base + c] = NO_SEQ;
            else
                col_distinct[base + c] = dedup_intern(&dedup, lv->col_voxels[c], lv->col_nb[c]);
        }
        base += lv->num_columns;
    }

    // 2. Merge into a shared pool (exact + sub-portion reuse).
    DTR_TerrainVoxel* pool = NULL;
    uint32_t pool_count = 0;
    if (build_pool(&dedup, &pool, &pool_count) != 0)
    {
        free(col_distinct);
        dedup_free(&dedup);
        free_levels(levels, mip_level_count);
        return DTRT_ERR_OOM;
    }

    // 3. Chunk + dedup the resolved column descriptors (v4). Every level is
    //    chunked; a coarse level (dim < DTRT_CHUNK_DIM) is a single under-filled
    //    chunk. Per-column height_offset is normalized against a per-chunk i8 base.
    dtrt_chunkdedup cd;
    if (chunkdedup_init(&cd) != 0)
    {
        free(pool); free(col_distinct); dedup_free(&dedup);
        free_levels(levels, mip_level_count);
        return DTRT_ERR_OOM;
    }
    DTR_TerrainChunkRef* level_refs[DTR_TERRAIN_MAP_MAX_MIP_LEVELS] = { 0 };
    uint32_t level_ncell[DTR_TERRAIN_MAP_MAX_MIP_LEVELS] = { 0 };
    dtrt_coldesc* scratch = (dtrt_coldesc*)malloc((size_t)DTRT_CHUNK_AREA * sizeof(dtrt_coldesc));
    int chunk_oom = (scratch == NULL);

    base = 0;
    for (uint8_t L = 0; L < mip_level_count && !chunk_oom; L++)
    {
        const dtrt_level* lv = &levels[L];
        const uint32_t w = lv->width, h = lv->height;
        const uint32_t cgw = (w >= DTRT_CHUNK_DIM) ? (w / DTRT_CHUNK_DIM) : 1u;
        const uint32_t cgh = (h >= DTRT_CHUNK_DIM) ? (h / DTRT_CHUNK_DIM) : 1u;
        const uint32_t ncell = cgw * cgh;
        level_ncell[L] = ncell;
        level_refs[L] = (DTR_TerrainChunkRef*)malloc((size_t)ncell * sizeof(DTR_TerrainChunkRef));
        if (!level_refs[L]) { chunk_oom = 1; break; }

        for (uint32_t cy = 0; cy < cgh && !chunk_oom; cy++)
        for (uint32_t cx = 0; cx < cgw && !chunk_oom; cx++)
        {
            // chunk base = min ho over real, non-empty columns; i8-clamped.
            int32_t cbase = 0x7fffffff;
            int any = 0;
            for (uint32_t ly = 0; ly < DTRT_CHUNK_DIM; ly++)
            for (uint32_t lx = 0; lx < DTRT_CHUNK_DIM; lx++)
            {
                const uint32_t gx = cx * DTRT_CHUNK_DIM + lx;
                const uint32_t gy = cy * DTRT_CHUNK_DIM + ly;
                if (gx >= w || gy >= h) continue;
                const uint32_t ci = dtrt_zorder(gx, gy);
                if (lv->col_nb[ci] == 0u) continue;
                if (lv->col_height_offset[ci] < cbase) cbase = lv->col_height_offset[ci];
                any = 1;
            }
            if (!any) cbase = 0;
            if (cbase < -128) cbase = -128; else if (cbase > 127) cbase = 127;

            // Fill the chunk in LOCAL z-order (padding / empty -> canonical {0,0,0}).
            for (uint32_t ly = 0; ly < DTRT_CHUNK_DIM; ly++)
            for (uint32_t lx = 0; lx < DTRT_CHUNK_DIM; lx++)
            {
                const uint32_t s = dtrt_zorder(lx, ly);
                dtrt_coldesc d = { 0u, 0u, 0 };
                const uint32_t gx = cx * DTRT_CHUNK_DIM + lx;
                const uint32_t gy = cy * DTRT_CHUNK_DIM + ly;
                if (gx < w && gy < h)
                {
                    const uint32_t ci = dtrt_zorder(gx, gy);
                    const uint32_t nb = lv->col_nb[ci];
                    if (nb != 0u)
                    {
                        const uint32_t id = col_distinct[base + ci];   // != NO_SEQ since nb > 0
                        d.off = dedup.distinct[id].offset;
                        d.nb  = (uint16_t)nb;
                        d.ho  = (int16_t)((int32_t)lv->col_height_offset[ci] - cbase);
                    }
                }
                scratch[s] = d;
            }

            const uint32_t chunk_id = chunkdedup_intern(&cd, scratch);
            if (chunk_id == UINT32_MAX) { chunk_oom = 1; break; }
            level_refs[L][dtrt_zorder(cx, cy)] = DTR_CHUNKREF_MAKE(chunk_id, cbase);
        }
        base += lv->num_columns;
    }

    if (chunk_oom)
    {
        for (uint8_t L = 0; L < mip_level_count; L++) free(level_refs[L]);
        free(scratch);
        chunkdedup_free(&cd);
        free(pool); free(col_distinct); dedup_free(&dedup);
        free_levels(levels, mip_level_count);
        return DTRT_ERR_OOM;
    }

    const uint32_t chunk_count = cd.count;
    const uint32_t total_chunk_cols = chunk_count * (uint32_t)DTRT_CHUNK_AREA;

    // 4. Build the SoA payload (delta-coded where it helps).
    dtrt_buf payload;
    buf_init(&payload);
    buf_u32(&payload, t->width);
    buf_u32(&payload, t->height);
    buf_u32(&payload, pool_count);
    buf_u32(&payload, chunk_count);
    buf_u8(&payload, mip_level_count);
    buf_u8(&payload, (uint8_t)DTRT_CHUNK_DIM);

    // Per level: chunk_index (u32 delta, reset per level) then chunk_base (i8).
    // Runs of identical indices (dedup) -> runs of 0 after delta -> zstd crushes them.
    for (uint8_t L = 0; L < mip_level_count; L++)
    {
        const uint32_t ncell = level_ncell[L];
        uint32_t prev = 0;
        for (uint32_t i = 0; i < ncell; i++)
        {
            const uint32_t idx = DTR_CHUNKREF_INDEX(level_refs[L][i]);
            buf_u32(&payload, idx - prev);
            prev = idx;
        }
        for (uint32_t i = 0; i < ncell; i++)
            buf_u8(&payload, (uint8_t)(int8_t)DTR_CHUNKREF_BASE(level_refs[L][i]));
    }

    // Chunk pool (SoA over all chunk columns, local z-order within each chunk).
    // index_start_voxel: global delta; empty columns emit 0 and do NOT advance prev.
    {
        uint32_t prev_off = 0;
        for (uint32_t k = 0; k < total_chunk_cols; k++)
        {
            const dtrt_coldesc* d = &cd.chunks[k];
            if (d->nb == 0u)
                buf_u32(&payload, 0u);
            else { buf_u32(&payload, d->off - prev_off); prev_off = d->off; }
        }
        for (uint32_t k = 0; k < total_chunk_cols; k++)
            buf_u16(&payload, cd.chunks[k].nb);
        for (uint32_t k = 0; k < total_chunk_cols; k++)
            buf_u16(&payload, (uint16_t)cd.chunks[k].ho);
    }

    // voxel pool (shared). Kept as AoS [r g ba h] per voxel: the pool compresses
    // via LZ matches on repeated 4-byte voxel runs (reused column shapes), so
    // splitting into byte planes destroys those matches and balloons the file
    // (measured +240..270% on dust2). Do NOT deinterleave.
    buf_append(&payload, pool, (size_t)pool_count * 4u);

    for (uint8_t L = 0; L < mip_level_count; L++) free(level_refs[L]);
    free(scratch);
    chunkdedup_free(&cd);
    free(pool);
    free(col_distinct);
    dedup_free(&dedup);
    free_levels(levels, mip_level_count);

    if (payload.oom)
    {
        buf_free(&payload);
        return DTRT_ERR_OOM;
    }

    // 4. Compress the payload with zstd (long-distance matching + large window).
    const size_t uncompressed_size = payload.size;
    const size_t comp_bound = ZSTD_compressBound(payload.size);
    uint8_t* comp = (uint8_t*)malloc(comp_bound ? comp_bound : 1u);
    ZSTD_CCtx* cctx = ZSTD_createCCtx();
    if (!comp || !cctx)
    {
        free(comp);
        ZSTD_freeCCtx(cctx);
        buf_free(&payload);
        return DTRT_ERR_OOM;
    }
    ZSTD_CCtx_setParameter(cctx, ZSTD_c_compressionLevel, DTRT_ZSTD_LEVEL);
    ZSTD_CCtx_setParameter(cctx, ZSTD_c_enableLongDistanceMatching, 1);
    ZSTD_CCtx_setParameter(cctx, ZSTD_c_windowLog, DTRT_ZSTD_WINDOW_LOG);
    const size_t comp_len = ZSTD_compress2(cctx, comp, comp_bound, payload.data, payload.size);
    ZSTD_freeCCtx(cctx);
    buf_free(&payload);
    if (ZSTD_isError(comp_len))
    {
        free(comp);
        return DTRT_ERR_OOM;
    }

    // 5. Write the file.
    FILE* f = fopen(path, "wb");
    if (!f)
    {
        free(comp);
        return DTRT_ERR_IO;
    }

    dtrt_buf header;
    buf_init(&header);
    const uint8_t magic[4] = { 'D', 'T', 'R', 'T' };
    buf_append(&header, magic, 4);
    buf_u32(&header, DTRT_VERSION);
    buf_u32(&header, (uint32_t)uncompressed_size);
    buf_u32(&header, (uint32_t)comp_len);

    if (header.oom ||
        fwrite(header.data, 1, header.size, f) != header.size ||
        fwrite(comp, 1, comp_len, f) != comp_len)
    {
        result = header.oom ? DTRT_ERR_OOM : DTRT_ERR_IO;
    }

    buf_free(&header);
    free(comp);
    fclose(f);
    return result;
}

#endif // DTR_DECOMPRESS_ONLY

// ---------------------------------------------------------------------------
// Load
// ---------------------------------------------------------------------------

static uint32_t rd_u32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t rd_u16(const uint8_t* p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

dtrt_result dtrt_load(const char* path, DTR_TerrainMapVoxel* out_map)
{
    if (!path || !out_map)
        return DTRT_ERR_INVALID_ARG;

    FILE* f = fopen(path, "rb");
    if (!f)
        return DTRT_ERR_IO;

    uint8_t file_header[16];
    if (fread(file_header, 1, 16, f) != 16)
    {
        fclose(f);
        return DTRT_ERR_CORRUPT;
    }
    if (memcmp(file_header, "DTRT", 4) != 0)
    {
        fclose(f);
        return DTRT_ERR_BAD_MAGIC;
    }
    uint32_t version = rd_u32(file_header + 4);
    if (version != DTRT_VERSION)
    {
        fclose(f);
        return DTRT_ERR_BAD_VERSION;
    }
    uint32_t uncompressed_size = rd_u32(file_header + 8);
    uint32_t compressed_size   = rd_u32(file_header + 12);

    // Untrusted input: reject implausible header sizes BEFORE allocating. compressed_size
    // must fit in the bytes actually left in the file, and the declared uncompressed payload
    // is capped so a 16-byte file cannot request a multi-gigabyte malloc (DoS).
    {
        const uint64_t max_payload = (uint64_t)2u << 30;   // 2 GiB cap on the declared payload
        const long header_end = ftell(f);
        if (header_end < 0 || fseek(f, 0, SEEK_END) != 0) { fclose(f); return DTRT_ERR_IO; }
        const long file_end = ftell(f);
        if (file_end < 0 || fseek(f, header_end, SEEK_SET) != 0) { fclose(f); return DTRT_ERR_IO; }
        const uint64_t avail = (file_end >= header_end) ? (uint64_t)(file_end - header_end) : 0u;
        if (compressed_size == 0u || (uint64_t)compressed_size > avail ||
            (uint64_t)uncompressed_size > max_payload)
        {
            fclose(f);
            return DTRT_ERR_CORRUPT;
        }
    }

    uint8_t* comp = (uint8_t*)malloc(compressed_size ? compressed_size : 1u);
    uint8_t* payload = (uint8_t*)malloc(uncompressed_size ? uncompressed_size : 1u);
    if (!comp || !payload)
    {
        free(comp); free(payload); fclose(f);
        return DTRT_ERR_OOM;
    }
    if (fread(comp, 1, compressed_size, f) != compressed_size)
    {
        free(comp); free(payload); fclose(f);
        return DTRT_ERR_CORRUPT;
    }
    fclose(f);

    // zstd was encoded with windowLog == DTRT_ZSTD_WINDOW_LOG (27), which is the
    // default decoder window limit, so no ZSTD_d_windowLogMax bump is needed.
    const size_t dec = ZSTD_decompress(payload, uncompressed_size, comp, compressed_size);
    if (ZSTD_isError(dec) || dec != uncompressed_size)
    {
        free(comp); free(payload);
        return DTRT_ERR_CORRUPT;
    }
    free(comp);

    // Parse the SoA payload (v4: header, per-level chunk tables, shared chunk pool,
    // shared voxel pool).
    if (uncompressed_size < 18u)
    {
        free(payload);
        return DTRT_ERR_CORRUPT;
    }
    const uint8_t* p = payload;
    uint32_t width           = rd_u32(p +  0);
    uint32_t height          = rd_u32(p +  4);
    uint32_t pool_count      = rd_u32(p +  8);
    uint32_t chunk_count     = rd_u32(p + 12);
    uint8_t  mip_level_count = p[16];
    uint8_t  file_chunk_dim  = p[17];

    // The renderer uses the compile-time DTRT_CHUNK_DIM, so a file built with a
    // different chunk size is rejected as an incompatible version.
    if (file_chunk_dim != (uint8_t)DTRT_CHUNK_DIM)
    {
        free(payload);
        return DTRT_ERR_BAD_VERSION;
    }

    // Validate the header and reconstruct the expected payload size. width/height must be
    // powers of two AND within the dimension enum bound (8192) the renderer relies on
    // everywhere; a forged 16384+ would be a value outside DTR_ETerrainMapDimension.
    if (!dtrt_is_pow2(width) || !dtrt_is_pow2(height) || width > 8192u || height > 8192u ||
        chunk_count == 0u ||
        mip_level_count < 1u || mip_level_count > DTR_TERRAIN_MAP_MAX_MIP_LEVELS ||
        (width >> (mip_level_count - 1u)) == 0u || (height >> (mip_level_count - 1u)) == 0u)
    {
        free(payload);
        return DTRT_ERR_CORRUPT;
    }

    uint64_t need = 18ull;
    for (uint8_t L = 0; L < mip_level_count; L++)
    {
        const uint32_t w = width >> L, h = height >> L;
        const uint32_t cgw = (w >= DTRT_CHUNK_DIM) ? (w / DTRT_CHUNK_DIM) : 1u;
        const uint32_t cgh = (h >= DTRT_CHUNK_DIM) ? (h / DTRT_CHUNK_DIM) : 1u;
        need += (uint64_t)cgw * cgh * 5ull;                     // 4 (index delta) + 1 (base)
    }
    need += (uint64_t)chunk_count * DTRT_CHUNK_AREA * 8ull;     // 4 + 2 + 2 per chunk column
    need += (uint64_t)pool_count * 4ull;
    if (need != (uint64_t)uncompressed_size)
    {
        free(payload);
        return DTRT_ERR_CORRUPT;
    }

    DTR_TerrainVoxel* pool =
        (DTR_TerrainVoxel*)malloc((size_t)(pool_count ? pool_count : 1u) * sizeof(DTR_TerrainVoxel));
    DTR_TerrainVoxelColumn* chunk_pool =
        (DTR_TerrainVoxelColumn*)malloc((size_t)chunk_count * DTRT_CHUNK_AREA * sizeof(DTR_TerrainVoxelColumn));
    if (!pool || !chunk_pool)
    {
        free(pool); free(chunk_pool); free(payload);
        return DTRT_ERR_OOM;
    }

    // Zero the output so a mid-parse failure can be cleaned up via dtrt_free_loaded_map.
    memset(out_map, 0, sizeof(*out_map));
    out_map->width = (DTR_ETerrainMapDimension)width;
    out_map->height = (DTR_ETerrainMapDimension)height;
    out_map->mip_level_count = mip_level_count;
    out_map->chunk_dim = (uint8_t)DTRT_CHUNK_DIM;
    out_map->voxel_pool = pool;
    out_map->chunk_pool = chunk_pool;
    out_map->chunk_count = chunk_count;

    // Per-level chunk tables (index delta-coded per level, base raw i8).
    const uint8_t* cur = payload + 18;
    for (uint8_t L = 0; L < mip_level_count; L++)
    {
        const uint32_t w = width >> L, h = height >> L;
        const uint32_t cgw = (w >= DTRT_CHUNK_DIM) ? (w / DTRT_CHUNK_DIM) : 1u;
        const uint32_t cgh = (h >= DTRT_CHUNK_DIM) ? (h / DTRT_CHUNK_DIM) : 1u;
        const uint32_t ncell = cgw * cgh;

        DTR_TerrainChunkRef* table =
            (DTR_TerrainChunkRef*)malloc((size_t)ncell * sizeof(DTR_TerrainChunkRef));
        if (!table)
        {
            free(payload);
            dtrt_free_loaded_map(out_map);
            return DTRT_ERR_OOM;
        }
        out_map->mip_chunk_table[L] = table;

        const uint8_t* p_idx  = cur;
        const uint8_t* p_base = p_idx + (size_t)ncell * 4u;

        uint32_t idx = 0;
        for (uint32_t i = 0; i < ncell; i++)
        {
            idx += rd_u32(p_idx + (size_t)i * 4u);      // un-delta (per level, u32 wrap)
            if (idx >= chunk_count)                     // ref must point into the pool
            {
                free(payload);
                dtrt_free_loaded_map(out_map);
                return DTRT_ERR_CORRUPT;
            }
            table[i] = DTR_CHUNKREF_MAKE(idx, (int8_t)p_base[i]);
        }
        cur = p_base + (size_t)ncell;
    }

    // Shared chunk pool (SoA over all chunk columns). index_start_voxel un-delta'd
    // globally; empty columns (nb == 0) keep prev unchanged, as on save.
    {
        const uint32_t total = chunk_count * (uint32_t)DTRT_CHUNK_AREA;
        const uint8_t* p_off = cur;
        const uint8_t* p_nb  = p_off + (size_t)total * 4u;
        const uint8_t* p_ho  = p_nb  + (size_t)total * 2u;

        uint32_t off = 0;
        for (uint32_t k = 0; k < total; k++)
        {
            off += rd_u32(p_off + (size_t)k * 4u);
            uint16_t nb = rd_u16(p_nb + (size_t)k * 2u);
            int16_t  ho = (int16_t)rd_u16(p_ho + (size_t)k * 2u);

            if (nb != 0u && (uint64_t)off + nb > pool_count)    // slice must be in range
            {
                free(payload);
                dtrt_free_loaded_map(out_map);
                return DTRT_ERR_CORRUPT;
            }
            chunk_pool[k].index_start_voxel = off;
            chunk_pool[k].nb_voxels = nb;
            chunk_pool[k].height_offset = ho;
        }
        cur = p_ho + (size_t)total * 2u;
    }

    // Shared voxel pool follows (AoS, see save).
    memcpy(pool, cur, (size_t)pool_count * 4u);
    free(payload);

    return DTRT_OK;
}

void dtrt_free_loaded_map(DTR_TerrainMapVoxel* map)
{
    if (!map)
        return;
    for (uint8_t L = 0; L < map->mip_level_count; L++)
    {
        free(map->mip_chunk_table[L]);
        map->mip_chunk_table[L] = NULL;
    }
    free(map->chunk_pool);
    map->chunk_pool = NULL;
    map->chunk_count = 0;
    free(map->voxel_pool);
    map->voxel_pool = NULL;
    map->mip_level_count = 0;
}

dtrt_result dtrt_read_info(const char* path,
                           uint32_t* out_width, uint32_t* out_height,
                           uint32_t* out_voxel_pool_count, uint32_t* out_chunk_count,
                           uint8_t* out_mip_level_count, uint8_t* out_chunk_dim)
{
    if (!path)
        return DTRT_ERR_INVALID_ARG;

    FILE* f = fopen(path, "rb");
    if (!f)
        return DTRT_ERR_IO;

    uint8_t fh[16];
    if (fread(fh, 1, 16, f) != 16) { fclose(f); return DTRT_ERR_CORRUPT; }
    if (memcmp(fh, "DTRT", 4) != 0) { fclose(f); return DTRT_ERR_BAD_MAGIC; }
    if (rd_u32(fh + 4) != DTRT_VERSION) { fclose(f); return DTRT_ERR_BAD_VERSION; }
    const uint32_t usize = rd_u32(fh + 8);
    const uint32_t csize = rd_u32(fh + 12);
    if (usize < 18u) { fclose(f); return DTRT_ERR_CORRUPT; }

    // Untrusted input: bound csize by the bytes left in the file before allocating (DoS).
    {
        const long header_end = ftell(f);
        if (header_end < 0 || fseek(f, 0, SEEK_END) != 0) { fclose(f); return DTRT_ERR_IO; }
        const long file_end = ftell(f);
        if (file_end < 0 || fseek(f, header_end, SEEK_SET) != 0) { fclose(f); return DTRT_ERR_IO; }
        const uint64_t avail = (file_end >= header_end) ? (uint64_t)(file_end - header_end) : 0u;
        if (csize == 0u || (uint64_t)csize > avail) { fclose(f); return DTRT_ERR_CORRUPT; }
    }

    uint8_t* comp = (uint8_t*)malloc(csize ? csize : 1u);
    if (!comp) { fclose(f); return DTRT_ERR_OOM; }
    if (fread(comp, 1, csize, f) != csize) { free(comp); fclose(f); return DTRT_ERR_CORRUPT; }
    fclose(f);

    // Streaming-decompress only the 18-byte payload header (cheap on big files).
    uint8_t hdr[18];
    ZSTD_DStream* ds = ZSTD_createDStream();
    if (!ds) { free(comp); return DTRT_ERR_OOM; }
    ZSTD_inBuffer in = { comp, csize, 0 };
    ZSTD_outBuffer out = { hdr, sizeof(hdr), 0 };
    dtrt_result result;
    size_t r;
    do {
        r = ZSTD_decompressStream(ds, &out, &in);
        if (ZSTD_isError(r)) { ZSTD_freeDStream(ds); free(comp); return DTRT_ERR_CORRUPT; }
    } while (out.pos < sizeof(hdr) && r != 0 && in.pos < in.size);
    result = (out.pos >= sizeof(hdr)) ? DTRT_OK : DTRT_ERR_CORRUPT;
    ZSTD_freeDStream(ds);
    free(comp);
    if (result != DTRT_OK)
        return result;

    if (out_width)            *out_width            = rd_u32(hdr + 0);
    if (out_height)           *out_height           = rd_u32(hdr + 4);
    if (out_voxel_pool_count) *out_voxel_pool_count = rd_u32(hdr + 8);
    if (out_chunk_count)      *out_chunk_count      = rd_u32(hdr + 12);
    if (out_mip_level_count)  *out_mip_level_count  = hdr[16];
    if (out_chunk_dim)        *out_chunk_dim        = hdr[17];
    return DTRT_OK;
}

dtrt_result dtrt_read_chunk_stats(const char* path,
                                  uint32_t* out_mip_levels,
                                  uint32_t* out_total_cells,
                                  uint32_t* out_unique_chunks,
                                  uint32_t* out_empty_chunks,
                                  uint32_t* out_empty_cells)
{
    if (!path)
        return DTRT_ERR_INVALID_ARG;

    DTR_TerrainMapVoxel m;
    dtrt_result r = dtrt_load(path, &m);
    if (r != DTRT_OK)
        return r;

    const uint32_t W = (uint32_t)m.width, H = (uint32_t)m.height;

    // Flag chunks whose columns are all empty (nb_voxels == 0).
    uint8_t* is_empty = (uint8_t*)malloc(m.chunk_count ? m.chunk_count : 1u);
    if (!is_empty) { dtrt_free_loaded_map(&m); return DTRT_ERR_OOM; }
    uint32_t empty_chunks = 0;
    for (uint32_t ci = 0; ci < m.chunk_count; ci++)
    {
        const DTR_TerrainVoxelColumn* cols = m.chunk_pool + (size_t)ci * DTRT_CHUNK_AREA;
        uint8_t e = 1;
        for (uint32_t k = 0; k < (uint32_t)DTRT_CHUNK_AREA; k++)
            if (cols[k].nb_voxels != 0u) { e = 0; break; }
        is_empty[ci] = e;
        empty_chunks += e;
    }

    // Walk every level's chunk table: total references + those hitting empty chunks.
    uint32_t total_cells = 0, empty_cells = 0;
    for (uint8_t L = 0; L < m.mip_level_count; L++)
    {
        const uint32_t w = W >> L, h = H >> L;
        const uint32_t cgw = (w >= DTRT_CHUNK_DIM) ? (w / DTRT_CHUNK_DIM) : 1u;
        const uint32_t cgh = (h >= DTRT_CHUNK_DIM) ? (h / DTRT_CHUNK_DIM) : 1u;
        const uint32_t ncell = cgw * cgh;
        const DTR_TerrainChunkRef* table = m.mip_chunk_table[L];
        for (uint32_t i = 0; i < ncell; i++)
        {
            total_cells++;
            if (is_empty[DTR_CHUNKREF_INDEX(table[i])])
                empty_cells++;
        }
    }

    free(is_empty);

    if (out_mip_levels)    *out_mip_levels    = m.mip_level_count;
    if (out_total_cells)   *out_total_cells   = total_cells;
    if (out_unique_chunks) *out_unique_chunks = m.chunk_count;
    if (out_empty_chunks)  *out_empty_chunks  = empty_chunks;
    if (out_empty_cells)   *out_empty_cells   = empty_cells;

    dtrt_free_loaded_map(&m);
    return DTRT_OK;
}
