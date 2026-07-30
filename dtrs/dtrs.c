// dtrs.c - .dtrs sprite pack file format implementation. See dtrs.h.

#include "dtrs.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include <zstd.h>

// Payload compression tuning (save side), same rationale as dtrt: the grid pool
// is dominated by long transparent runs and repeated texels, so long-distance
// matching with a large window pays off. windowLog 27 == the default decoder
// window limit, so streams decode without raising ZSTD_d_windowLogMax on load.
#define DTRS_ZSTD_LEVEL       19
#define DTRS_ZSTD_WINDOW_LOG  27

// On-disk record sizes (keep save writers and load validation in sync).
#define DTRS_HEADER_BYTES   20u   // K, total_anims, total_columns, pool_voxels, strblob_len (5 u32)
#define DTRS_SPRITE_BYTES   16u   // name_off, W, H, pivot, reserved, anim_count, first_anim
#define DTRS_ANIM_BYTES     20u   // name_off, frame_count, angle_count, fps, flags, first_column

#define DTRS_NO_NAME 0xFFFFFFFFu  // sentinel name offset for "unnamed"

// A voxel = 4 bytes: RGBA8862 color (3B) + run height (1B), same as a .dtrt voxel.
#define DTRS_VOXEL_BYTES 4u

// 4-byte column descriptor (a u32), packed like .dtrt keeps shape apart from
// altitude: 19-bit voxel-pool offset | 7-bit voxel count | 6-bit height_offset.
#define DTRS_COL_OFF_BITS 19u
#define DTRS_COL_CNT_BITS 7u
#define DTRS_COL_HO_BITS  6u
#define DTRS_COL_MAX_OFF  ((1u << DTRS_COL_OFF_BITS) - 1u)   // 524287 voxels in the pool
#define DTRS_COL_MAX_CNT  ((1u << DTRS_COL_CNT_BITS) - 1u)   // 127 voxels per column
#define DTRS_COL_MAKE(off, cnt, ho) \
    ((uint32_t)((off) & DTRS_COL_MAX_OFF) | \
     ((uint32_t)((cnt) & DTRS_COL_MAX_CNT) << DTRS_COL_OFF_BITS) | \
     ((uint32_t)((ho)  & ((1u << DTRS_COL_HO_BITS) - 1u)) << (DTRS_COL_OFF_BITS + DTRS_COL_CNT_BITS)))
#define DTRS_COL_OFF(d) ((d) & DTRS_COL_MAX_OFF)
#define DTRS_COL_CNT(d) (((d) >> DTRS_COL_OFF_BITS) & DTRS_COL_MAX_CNT)
#define DTRS_COL_HO(d)  (((d) >> (DTRS_COL_OFF_BITS + DTRS_COL_CNT_BITS)) & ((1u << DTRS_COL_HO_BITS) - 1u))

typedef char dtrs_static_assert_texel_size[(sizeof(DTR_ColorRGBA8888) == 4) ? 1 : -1];

// The write path (builder + dtrs_save + the zstd compressor it pulls in) is
// gated out of the runtime engine build: Voxtrot-VS.exe defines
// DTR_DECOMPRESS_ONLY and only ever *loads* .dtrs sprite packs. The dtrs
// tooling / DLL and the test project keep the full read+write API.
#ifndef DTR_DECOMPRESS_ONLY

// ---------------------------------------------------------------------------
// Growable byte buffer (identical shape to dtrt's dtrt_buf).
// ---------------------------------------------------------------------------

typedef struct
{
    uint8_t*    data;
    size_t      size;
    size_t      cap;
    int         oom;
} dtrs_buf;

static void buf_init(dtrs_buf* b) { b->data = NULL; b->size = 0; b->cap = 0; b->oom = 0; }
static void buf_free(dtrs_buf* b) { free(b->data); buf_init(b); }

static void buf_reserve(dtrs_buf* b, size_t extra)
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

static void buf_append(dtrs_buf* b, const void* src, size_t n)
{
    buf_reserve(b, n);
    if (b->oom)
        return;
    memcpy(b->data + b->size, src, n);
    b->size += n;
}

static void buf_u8(dtrs_buf* b, uint8_t v)  { buf_append(b, &v, 1); }
static void buf_u16(dtrs_buf* b, uint16_t v){ uint8_t t[2] = { (uint8_t)v, (uint8_t)(v >> 8) }; buf_append(b, t, 2); }
static void buf_u32(dtrs_buf* b, uint32_t v){ uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; buf_append(b, t, 4); }
static void buf_f32(dtrs_buf* b, float v)   { uint32_t u; memcpy(&u, &v, 4); buf_u32(b, u); }

#endif // DTR_DECOMPRESS_ONLY (write-side byte buffer)

static uint32_t rd_u32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t rd_u16(const uint8_t* p) { return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8)); }
static float    rd_f32(const uint8_t* p) { uint32_t u = rd_u32(p); float v; memcpy(&v, &u, 4); return v; }

// ---------------------------------------------------------------------------
// Builder
// ---------------------------------------------------------------------------
#ifndef DTR_DECOMPRESS_ONLY

typedef struct
{
    char*               name;           // strdup'd or NULL
    uint16_t            frame_count;
    uint16_t            angle_count;
    float               fps;
    uint32_t            flags;
    DTR_ColorRGBA8888*  grids;          // frame*angle*W*H texels (owned), NULL == fully transparent
} dtrs_b_anim;

typedef struct
{
    char*           name;               // strdup'd or NULL
    uint16_t        width;
    uint16_t        height;
    uint8_t         pivot;
    dtrs_b_anim*    anims;
    uint16_t        anim_count;
    uint16_t        anim_cap;
} dtrs_b_sprite;

struct dtrs_builder
{
    dtrs_b_sprite*  sprites;
    uint16_t        count;
    uint16_t        cap;
};

static char* dtrs_strdup_opt(const char* s)
{
    if (!s)
        return NULL;
    size_t n = strlen(s) + 1u;
    char* c = (char*)malloc(n);
    if (c)
        memcpy(c, s, n);
    return c;
}

dtrs_builder* dtrs_new_builder(void)
{
    return (dtrs_builder*)calloc(1, sizeof(dtrs_builder));
}

void dtrs_free_builder(dtrs_builder* b)
{
    if (!b)
        return;
    for (uint16_t s = 0; s < b->count; s++)
    {
        dtrs_b_sprite* sp = &b->sprites[s];
        for (uint16_t a = 0; a < sp->anim_count; a++)
        {
            free(sp->anims[a].name);
            free(sp->anims[a].grids);
        }
        free(sp->anims);
        free(sp->name);
    }
    free(b->sprites);
    free(b);
}

int dtrs_add_sprite(dtrs_builder* b, const char* name,
                    uint16_t width, uint16_t height, dtrs_pivot pivot)
{
    if (!b || width == 0u || height == 0u || width > DTRS_MAX_DIM || height > DTRS_MAX_HEIGHT)
        return -1;
    if (b->count == 0xFFFFu)
        return -1;

    if (b->count >= b->cap)
    {
        uint16_t ncap = b->cap ? (uint16_t)(b->cap * 2u) : (uint16_t)4u;
        if (ncap <= b->cap) ncap = 0xFFFFu;         // saturate near the u16 ceiling
        dtrs_b_sprite* p = (dtrs_b_sprite*)realloc(b->sprites, (size_t)ncap * sizeof(dtrs_b_sprite));
        if (!p)
            return -1;
        b->sprites = p;
        b->cap = ncap;
    }

    dtrs_b_sprite* sp = &b->sprites[b->count];
    memset(sp, 0, sizeof(*sp));
    sp->width = width;
    sp->height = height;
    sp->pivot = (uint8_t)pivot;
    if (name)
    {
        sp->name = dtrs_strdup_opt(name);
        if (!sp->name)
            return -1;
    }
    return (int)(b->count++);
}

int dtrs_add_animation(dtrs_builder* b, int sprite, const char* name,
                       uint16_t frame_count, uint16_t angle_count,
                       float fps, uint32_t flags,
                       const DTR_ColorRGBA8888* grids)
{
    if (!b || sprite < 0 || (uint32_t)sprite >= b->count)
        return -1;
    if (frame_count == 0u || angle_count == 0u)
        return -1;

    dtrs_b_sprite* sp = &b->sprites[sprite];
    if (sp->anim_count == 0xFFFFu)
        return -1;

    if (sp->anim_count >= sp->anim_cap)
    {
        uint16_t ncap = sp->anim_cap ? (uint16_t)(sp->anim_cap * 2u) : (uint16_t)4u;
        if (ncap <= sp->anim_cap) ncap = 0xFFFFu;
        dtrs_b_anim* p = (dtrs_b_anim*)realloc(sp->anims, (size_t)ncap * sizeof(dtrs_b_anim));
        if (!p)
            return -1;
        sp->anims = p;
        sp->anim_cap = ncap;
    }

    const size_t texels = (size_t)frame_count * angle_count * sp->width * sp->height;
    DTR_ColorRGBA8888* copy = (DTR_ColorRGBA8888*)malloc(texels * sizeof(DTR_ColorRGBA8888));
    if (!copy)
        return -1;
    if (grids)
        memcpy(copy, grids, texels * sizeof(DTR_ColorRGBA8888));
    else
        memset(copy, 0, texels * sizeof(DTR_ColorRGBA8888));    // fully transparent

    char* nm = NULL;
    if (name)
    {
        nm = dtrs_strdup_opt(name);
        if (!nm) { free(copy); return -1; }
    }

    dtrs_b_anim* an = &sp->anims[sp->anim_count];
    an->name = nm;
    an->frame_count = frame_count;
    an->angle_count = angle_count;
    an->fps = fps;
    an->flags = flags;
    an->grids = copy;
    return (int)(sp->anim_count++);
}

// ---------------------------------------------------------------------------
// Save
// ---------------------------------------------------------------------------

// Appends `name` (with its NUL) to the string blob and returns its offset, or
// DTRS_NO_NAME when name == NULL. Offset 0 is a valid name offset.
static uint32_t add_name(dtrs_buf* strblob, const char* name)
{
    if (!name)
        return DTRS_NO_NAME;
    uint32_t off = (uint32_t)strblob->size;
    buf_append(strblob, name, strlen(name) + 1u);
    return off;
}

// --- column extraction + shared voxel pool (the .dtrt trick, applied per column) ---

// Growable u32 voxel scratch/pool. A voxel u32 is [r | g<<8 | (b6|a2<<6)<<16 | h<<24].
typedef struct { uint32_t* d; size_t n, cap; } dtrs_vpool;

static int vpool_push(dtrs_vpool* p, uint32_t x)
{
    if (p->n == p->cap)
    {
        size_t c = p->cap ? p->cap * 2u : 1024u;
        uint32_t* q = (uint32_t*)realloc(p->d, c * sizeof(uint32_t));
        if (!q) return 0;
        p->d = q; p->cap = c;
    }
    p->d[p->n++] = x;
    return 1;
}

// First contiguous position of [seq,len] inside the pool, or -1 (len 0 -> 0).
static long vpool_find(const dtrs_vpool* p, const uint32_t* seq, int len)
{
    if (len == 0) return 0;
    if ((size_t)len > p->n) return -1;
    const size_t last = p->n - (size_t)len;
    for (size_t i = 0; i <= last; i++)
    {
        int j = 0;
        for (; j < len; j++) if (p->d[i + j] != seq[j]) break;
        if (j == len) return (long)i;
    }
    return -1;
}

// Run-length encode grid column x (v=0 top) into `out` (<= H voxels). Leading/
// trailing transparent texels are dropped (recorded in *out_ho); internal gaps
// become transparent voxels (color 0). Color is quantized RGBA8888 -> RGBA8862;
// a texel with alpha < 64 (top 2 bits zero) is a hole.
static void encode_column(const DTR_ColorRGBA8888* grid, int W, int H, int x,
                          uint32_t* out, int* out_n, int* out_ho)
{
    int vmin = -1, vmax = -1;
    for (int y = 0; y < H; y++)
        if ((grid[(size_t)y * W + x].a >> 6) != 0) { if (vmin < 0) vmin = y; vmax = y; }
    if (vmin < 0) { *out_n = 0; *out_ho = 0; return; }
    *out_ho = vmin;

    int n = 0; uint32_t cur = 0; int curlen = 0;
    for (int y = vmin; y <= vmax; y++)
    {
        const DTR_ColorRGBA8888 t = grid[(size_t)y * W + x];
        uint32_t vc;
        if ((t.a >> 6) == 0)
            vc = 0;                                  // transparent gap voxel
        else
        {
            const uint8_t byte2 = (uint8_t)((t.b >> 2) | ((t.a >> 6) << 6));  // b6 | a2<<6
            vc = (uint32_t)t.r | ((uint32_t)t.g << 8) | ((uint32_t)byte2 << 16);
        }
        if (curlen == 0) { cur = vc; curlen = 1; }
        else if (vc == cur && curlen < 255) curlen++;
        else { out[n++] = cur | ((uint32_t)curlen << 24); cur = vc; curlen = 1; }
    }
    if (curlen) out[n++] = cur | ((uint32_t)curlen << 24);
    *out_n = n;
}

dtrs_result dtrs_save(const dtrs_builder* b, const char* path)
{
    if (!b || !path)
        return DTRS_ERR_INVALID_ARG;

    // Count anims and columns (one column per grid texel-column, canonical order).
    uint32_t total_anims = 0;
    uint64_t total_columns64 = 0;
    for (uint16_t s = 0; s < b->count; s++)
    {
        const dtrs_b_sprite* sp = &b->sprites[s];
        total_anims += sp->anim_count;
        for (uint16_t a = 0; a < sp->anim_count; a++)
            total_columns64 += (uint64_t)sp->anims[a].frame_count * sp->anims[a].angle_count * sp->width;
    }
    if (total_columns64 > 0xFFFFFFFFu)
        return DTRS_ERR_INVALID_ARG;
    const uint32_t total_columns = (uint32_t)total_columns64;

    dtrs_result result = DTRS_OK;

    uint32_t* sp_name_off   = (uint32_t*)malloc((b->count ? b->count : 1u) * sizeof(uint32_t));
    uint32_t* sp_first_anim = (uint32_t*)malloc((b->count ? b->count : 1u) * sizeof(uint32_t));
    uint32_t* an_name_off   = (uint32_t*)malloc((total_anims ? total_anims : 1u) * sizeof(uint32_t));
    uint32_t* an_first_col  = (uint32_t*)malloc((total_anims ? total_anims : 1u) * sizeof(uint32_t));
    // per-column length / height_offset / scratch-offset / packed pool offset.
    uint16_t* col_n    = (uint16_t*)malloc((total_columns ? total_columns : 1u) * sizeof(uint16_t));
    uint8_t*  col_ho   = (uint8_t*) malloc((total_columns ? total_columns : 1u) * sizeof(uint8_t));
    uint32_t* col_voff = (uint32_t*)malloc((total_columns ? total_columns : 1u) * sizeof(uint32_t));
    uint32_t* col_off  = (uint32_t*)malloc((total_columns ? total_columns : 1u) * sizeof(uint32_t));
    uint32_t* order    = (uint32_t*)malloc((total_columns ? total_columns : 1u) * sizeof(uint32_t));

    dtrs_vpool allvox = { 0 }, pool = { 0 };
    dtrs_buf strblob; buf_init(&strblob);
    dtrs_buf payload; buf_init(&payload);

    if (!sp_name_off || !sp_first_anim || !an_name_off || !an_first_col ||
        !col_n || !col_ho || !col_voff || !col_off || !order)
    { result = DTRS_ERR_OOM; goto done; }

    // --- extract every grid column into a voxel run (canonical order) ---
    {
        uint32_t tmp[DTRS_MAX_HEIGHT];
        uint32_t running_anim = 0, running_col = 0;
        for (uint16_t s = 0; s < b->count; s++)
        {
            const dtrs_b_sprite* sp = &b->sprites[s];
            sp_name_off[s]   = add_name(&strblob, sp->name);
            sp_first_anim[s] = running_anim;
            for (uint16_t a = 0; a < sp->anim_count; a++)
            {
                const dtrs_b_anim* an = &sp->anims[a];
                an_name_off[running_anim]  = add_name(&strblob, an->name);
                an_first_col[running_anim] = running_col;
                const int W = sp->width, H = sp->height;
                for (uint16_t f = 0; f < an->frame_count; f++)
                for (uint16_t k = 0; k < an->angle_count; k++)
                {
                    const DTR_ColorRGBA8888* grid = an->grids
                        + ((size_t)f * an->angle_count + k) * (size_t)W * (size_t)H;
                    for (int x = 0; x < W; x++)
                    {
                        int n = 0, ho = 0;
                        encode_column(grid, W, H, x, tmp, &n, &ho);
                        if ((uint32_t)n > DTRS_COL_MAX_CNT) { result = DTRS_ERR_CORRUPT; goto done; }
                        col_n[running_col]    = (uint16_t)n;
                        col_ho[running_col]   = (uint8_t)ho;
                        col_voff[running_col] = (uint32_t)allvox.n;
                        for (int j = 0; j < n; j++)
                            if (!vpool_push(&allvox, tmp[j])) { result = DTRS_ERR_OOM; goto done; }
                        running_col++;
                    }
                }
                running_anim++;
            }
        }
    }
    if (strblob.oom) { result = DTRS_ERR_OOM; goto done; }

    // --- pack columns into the shared pool: exact dedup + substring reuse,
    //     longest column first so shorter runs nest inside longer ones ---
    {
        int maxlen = 0;
        for (uint32_t i = 0; i < total_columns; i++) if (col_n[i] > maxlen) maxlen = col_n[i];
        uint32_t no = 0;
        for (int L = maxlen; L >= 1; L--)
            for (uint32_t i = 0; i < total_columns; i++)
                if ((int)col_n[i] == L) order[no++] = i;
        for (uint32_t i = 0; i < total_columns; i++) col_off[i] = 0;        // empty columns
        for (uint32_t oi = 0; oi < no; oi++)
        {
            const uint32_t i = order[oi];
            const uint32_t* seq = allvox.d + col_voff[i];
            long off = vpool_find(&pool, seq, col_n[i]);
            if (off < 0)
            {
                off = (long)pool.n;
                for (int j = 0; j < (int)col_n[i]; j++)
                    if (!vpool_push(&pool, seq[j])) { result = DTRS_ERR_OOM; goto done; }
            }
            col_off[i] = (uint32_t)off;
        }
    }
    if (pool.n > DTRS_COL_MAX_OFF) { result = DTRS_ERR_CORRUPT; goto done; }  // pool too big for 19-bit offset

    // --- assemble the payload: header, sprite table, anim table, string blob,
    //     column descriptors, voxel pool ---
    buf_u32(&payload, b->count);
    buf_u32(&payload, total_anims);
    buf_u32(&payload, total_columns);
    buf_u32(&payload, (uint32_t)pool.n);
    buf_u32(&payload, (uint32_t)strblob.size);

    for (uint16_t s = 0; s < b->count; s++)
    {
        const dtrs_b_sprite* sp = &b->sprites[s];
        buf_u32(&payload, sp_name_off[s]);
        buf_u16(&payload, sp->width);
        buf_u16(&payload, sp->height);
        buf_u8 (&payload, sp->pivot);
        buf_u8 (&payload, 0u);                 // reserved
        buf_u16(&payload, sp->anim_count);
        buf_u32(&payload, sp_first_anim[s]);
    }
    {
        uint32_t running_anim = 0;
        for (uint16_t s = 0; s < b->count; s++)
        {
            const dtrs_b_sprite* sp = &b->sprites[s];
            for (uint16_t a = 0; a < sp->anim_count; a++)
            {
                const dtrs_b_anim* an = &sp->anims[a];
                buf_u32(&payload, an_name_off[running_anim]);
                buf_u16(&payload, an->frame_count);
                buf_u16(&payload, an->angle_count);
                buf_f32(&payload, an->fps);
                buf_u32(&payload, an->flags);
                buf_u32(&payload, an_first_col[running_anim]);
                running_anim++;
            }
        }
    }
    buf_append(&payload, strblob.data, strblob.size);
    for (uint32_t i = 0; i < total_columns; i++)
        buf_u32(&payload, DTRS_COL_MAKE(col_off[i], col_n[i], col_ho[i]));
    for (size_t i = 0; i < pool.n; i++)
        buf_u32(&payload, pool.d[i]);

    if (payload.oom) { result = DTRS_ERR_OOM; goto done; }

done:
    buf_free(&strblob);
    free(sp_name_off); free(sp_first_anim); free(an_name_off); free(an_first_col);
    free(col_n); free(col_ho); free(col_voff); free(col_off); free(order);
    free(allvox.d); free(pool.d);
    if (result != DTRS_OK)
    {
        buf_free(&payload);
        return result;
    }

    // Compress the payload with zstd (long-distance matching + large window).
    const size_t uncompressed_size = payload.size;
    const size_t comp_bound = ZSTD_compressBound(payload.size);
    uint8_t* comp = (uint8_t*)malloc(comp_bound ? comp_bound : 1u);
    ZSTD_CCtx* cctx = ZSTD_createCCtx();
    if (!comp || !cctx)
    {
        free(comp); ZSTD_freeCCtx(cctx); buf_free(&payload);
        return DTRS_ERR_OOM;
    }
    ZSTD_CCtx_setParameter(cctx, ZSTD_c_compressionLevel, DTRS_ZSTD_LEVEL);
    ZSTD_CCtx_setParameter(cctx, ZSTD_c_enableLongDistanceMatching, 1);
    ZSTD_CCtx_setParameter(cctx, ZSTD_c_windowLog, DTRS_ZSTD_WINDOW_LOG);
    const size_t comp_len = ZSTD_compress2(cctx, comp, comp_bound, payload.data, payload.size);
    ZSTD_freeCCtx(cctx);
    buf_free(&payload);
    if (ZSTD_isError(comp_len))
    {
        free(comp);
        return DTRS_ERR_OOM;
    }

    // Write the file.
    result = DTRS_OK;
    FILE* f = fopen(path, "wb");
    if (!f)
    {
        free(comp);
        return DTRS_ERR_IO;
    }

    dtrs_buf header; buf_init(&header);
    const uint8_t magic[4] = { 'D', 'T', 'R', 'S' };
    buf_append(&header, magic, 4);
    buf_u32(&header, DTRS_VERSION);
    buf_u32(&header, (uint32_t)uncompressed_size);
    buf_u32(&header, (uint32_t)comp_len);

    if (header.oom ||
        fwrite(header.data, 1, header.size, f) != header.size ||
        fwrite(comp, 1, comp_len, f) != comp_len)
    {
        result = header.oom ? DTRS_ERR_OOM : DTRS_ERR_IO;
    }

    buf_free(&header);
    free(comp);
    fclose(f);
    return result;
}

#endif // DTR_DECOMPRESS_ONLY (builder + dtrs_save)

// ---------------------------------------------------------------------------
// Load
// ---------------------------------------------------------------------------

typedef struct
{
    uint32_t    name_off;       // into strblob, or DTRS_NO_NAME
    uint16_t    width;
    uint16_t    height;
    uint8_t     pivot;
    uint16_t    anim_count;
    uint32_t    first_anim;     // into the global anim array
} dtrs_p_sprite;

typedef struct
{
    uint32_t    name_off;
    uint16_t    frame_count;
    uint16_t    angle_count;
    float       fps;
    uint32_t    flags;
    uint32_t    first_column;   // index into the descriptor array of grid (0,0)'s column 0
    uint16_t    width;          // owning sprite's dims (cached for grid math)
    uint16_t    height;
} dtrs_p_anim;

struct dtrs_pack
{
    uint8_t*        payload;        // owned decompressed payload (holds strblob + descriptors + pool)
    const char*     strblob;        // -> payload
    uint32_t        strblob_len;
    const uint8_t*  descriptors;    // -> payload, total_columns x 4-byte packed descriptors
    uint32_t        total_columns;
    const uint8_t*  voxel_pool;     // -> payload, pool_voxels x 4-byte voxels (RGBA8862 + height)
    uint32_t        pool_voxels;
    dtrs_p_sprite*  sprites;
    uint16_t        sprite_count;
    dtrs_p_anim*    anims;
    uint32_t        anim_count;
};

dtrs_result dtrs_load(const char* path, dtrs_pack** out_pack)
{
    if (!path || !out_pack)
        return DTRS_ERR_INVALID_ARG;
    *out_pack = NULL;

    FILE* f = fopen(path, "rb");
    if (!f)
        return DTRS_ERR_IO;

    uint8_t file_header[16];
    if (fread(file_header, 1, 16, f) != 16) { fclose(f); return DTRS_ERR_CORRUPT; }
    if (memcmp(file_header, "DTRS", 4) != 0) { fclose(f); return DTRS_ERR_BAD_MAGIC; }
    if (rd_u32(file_header + 4) != DTRS_VERSION) { fclose(f); return DTRS_ERR_BAD_VERSION; }

    const uint32_t uncompressed_size = rd_u32(file_header + 8);
    const uint32_t compressed_size   = rd_u32(file_header + 12);

    // Untrusted input: reject implausible header sizes BEFORE allocating (DoS). compressed_size
    // must fit in the bytes left in the file; the declared payload is capped to 2 GiB.
    {
        const uint64_t max_payload = (uint64_t)2u << 30;
        const long header_end = ftell(f);
        if (header_end < 0 || fseek(f, 0, SEEK_END) != 0) { fclose(f); return DTRS_ERR_IO; }
        const long file_end = ftell(f);
        if (file_end < 0 || fseek(f, header_end, SEEK_SET) != 0) { fclose(f); return DTRS_ERR_IO; }
        const uint64_t avail = (file_end >= header_end) ? (uint64_t)(file_end - header_end) : 0u;
        if (compressed_size == 0u || (uint64_t)compressed_size > avail ||
            (uint64_t)uncompressed_size > max_payload)
        {
            fclose(f);
            return DTRS_ERR_CORRUPT;
        }
    }

    uint8_t* comp    = (uint8_t*)malloc(compressed_size ? compressed_size : 1u);
    uint8_t* payload = (uint8_t*)malloc(uncompressed_size ? uncompressed_size : 1u);
    if (!comp || !payload) { free(comp); free(payload); fclose(f); return DTRS_ERR_OOM; }
    if (fread(comp, 1, compressed_size, f) != compressed_size)
    {
        free(comp); free(payload); fclose(f); return DTRS_ERR_CORRUPT;
    }
    fclose(f);

    const size_t dec = ZSTD_decompress(payload, uncompressed_size, comp, compressed_size);
    free(comp);
    if (ZSTD_isError(dec) || dec != uncompressed_size)
    {
        free(payload); return DTRS_ERR_CORRUPT;
    }

    if (uncompressed_size < DTRS_HEADER_BYTES)
    {
        free(payload); return DTRS_ERR_CORRUPT;
    }

    const uint8_t* p = payload;
    const uint32_t sprite_count  = rd_u32(p + 0);
    const uint32_t total_anims   = rd_u32(p + 4);
    const uint32_t total_columns = rd_u32(p + 8);
    const uint32_t pool_voxels   = rd_u32(p + 12);
    const uint32_t strblob_len   = rd_u32(p + 16);

    if (sprite_count > 0xFFFFu)
    {
        free(payload); return DTRS_ERR_CORRUPT;
    }

    // Reconstruct and check the exact payload size before touching the sections.
    const uint64_t expected = (uint64_t)DTRS_HEADER_BYTES
                            + (uint64_t)sprite_count  * DTRS_SPRITE_BYTES
                            + (uint64_t)total_anims   * DTRS_ANIM_BYTES
                            + (uint64_t)strblob_len
                            + (uint64_t)total_columns * 4u
                            + (uint64_t)pool_voxels   * DTRS_VOXEL_BYTES;
    if (expected != (uint64_t)uncompressed_size)
    {
        free(payload); return DTRS_ERR_CORRUPT;
    }
    const size_t strblob_off = (size_t)DTRS_HEADER_BYTES
                             + (size_t)sprite_count * DTRS_SPRITE_BYTES
                             + (size_t)total_anims  * DTRS_ANIM_BYTES;
    const size_t desc_off = strblob_off + strblob_len;
    const size_t pool_off = desc_off + (size_t)total_columns * 4u;
    // A non-empty string blob must be NUL-terminated so name lookups cannot run off it.
    if (strblob_len != 0u && payload[desc_off - 1u] != 0u)
    {
        free(payload); return DTRS_ERR_CORRUPT;
    }

    dtrs_pack* pack = (dtrs_pack*)calloc(1, sizeof(dtrs_pack));
    dtrs_p_sprite* sprites = (dtrs_p_sprite*)malloc((sprite_count ? sprite_count : 1u) * sizeof(dtrs_p_sprite));
    dtrs_p_anim*   anims   = (dtrs_p_anim*)malloc((total_anims ? total_anims : 1u) * sizeof(dtrs_p_anim));
    if (!pack || !sprites || !anims)
    {
        free(pack); free(sprites); free(anims); free(payload);
        return DTRS_ERR_OOM;
    }

    pack->payload       = payload;
    pack->strblob       = (const char*)(payload + strblob_off);
    pack->strblob_len   = strblob_len;
    pack->descriptors   = payload + desc_off;
    pack->total_columns = total_columns;
    pack->voxel_pool    = payload + pool_off;
    pack->pool_voxels   = pool_voxels;
    pack->sprites       = sprites;
    pack->sprite_count  = (uint16_t)sprite_count;
    pack->anims         = anims;
    pack->anim_count    = total_anims;

    // Parse the sprite table.
    const uint8_t* ps = payload + DTRS_HEADER_BYTES;
    for (uint32_t s = 0; s < sprite_count; s++)
    {
        const uint8_t* r = ps + (size_t)s * DTRS_SPRITE_BYTES;
        dtrs_p_sprite* sp = &sprites[s];
        sp->name_off   = rd_u32(r + 0);
        sp->width      = rd_u16(r + 4);
        sp->height     = rd_u16(r + 6);
        sp->pivot      = r[8];
        // r[9] reserved
        sp->anim_count = rd_u16(r + 10);
        sp->first_anim = rd_u32(r + 12);

        if (sp->width == 0u || sp->height == 0u || sp->width > DTRS_MAX_DIM || sp->height > DTRS_MAX_HEIGHT ||
            (uint64_t)sp->first_anim + sp->anim_count > total_anims ||
            (sp->name_off != DTRS_NO_NAME && sp->name_off >= strblob_len))
        {
            dtrs_free_pack(pack);
            return DTRS_ERR_CORRUPT;
        }
    }

    // Parse the anim table. Each anim inherits its owning sprite's W/H (the sprite
    // whose [first_anim, first_anim+anim_count) range contains it).
    const uint8_t* pa = ps + (size_t)sprite_count * DTRS_SPRITE_BYTES;
    for (uint32_t s = 0; s < sprite_count; s++)
    {
        const dtrs_p_sprite* sp = &sprites[s];
        for (uint16_t a = 0; a < sp->anim_count; a++)
        {
            const uint32_t gi = sp->first_anim + a;
            const uint8_t* r = pa + (size_t)gi * DTRS_ANIM_BYTES;
            dtrs_p_anim* an = &anims[gi];
            an->name_off     = rd_u32(r + 0);
            an->frame_count  = rd_u16(r + 4);
            an->angle_count  = rd_u16(r + 6);
            an->fps          = rd_f32(r + 8);
            an->flags        = rd_u32(r + 12);
            an->first_column = rd_u32(r + 16);
            an->width        = sp->width;
            an->height       = sp->height;

            const uint64_t cols = (uint64_t)an->frame_count * an->angle_count * sp->width;
            if (an->frame_count == 0u || an->angle_count == 0u ||
                (uint64_t)an->first_column + cols > total_columns ||
                (an->name_off != DTRS_NO_NAME && an->name_off >= strblob_len))
            {
                dtrs_free_pack(pack);
                return DTRS_ERR_CORRUPT;
            }
        }
    }

    *out_pack = pack;
    return DTRS_OK;
}

void dtrs_free_pack(dtrs_pack* pack)
{
    if (!pack)
        return;
    free(pack->sprites);
    free(pack->anims);
    free(pack->payload);
    free(pack);
}

// ---------------------------------------------------------------------------
// Queries
// ---------------------------------------------------------------------------

static const char* pack_name(const dtrs_pack* pack, uint32_t name_off)
{
    if (name_off == DTRS_NO_NAME || name_off >= pack->strblob_len)
        return NULL;
    return pack->strblob + name_off;
}

uint16_t dtrs_pack_sprite_count(const dtrs_pack* pack)
{
    return pack ? pack->sprite_count : 0u;
}

int dtrs_pack_find_sprite(const dtrs_pack* pack, const char* name)
{
    if (!pack || !name)
        return -1;
    for (uint16_t s = 0; s < pack->sprite_count; s++)
    {
        const char* n = pack_name(pack, pack->sprites[s].name_off);
        if (n && strcmp(n, name) == 0)
            return (int)s;
    }
    return -1;
}

const char* dtrs_pack_sprite_name(const dtrs_pack* pack, uint16_t sprite)
{
    if (!pack || sprite >= pack->sprite_count)
        return NULL;
    return pack_name(pack, pack->sprites[sprite].name_off);
}

dtrs_result dtrs_sprite_get_info(const dtrs_pack* pack, uint16_t sprite,
                                 uint16_t* out_width, uint16_t* out_height,
                                 uint16_t* out_animation_count, dtrs_pivot* out_pivot)
{
    if (!pack || sprite >= pack->sprite_count)
        return DTRS_ERR_INVALID_ARG;
    const dtrs_p_sprite* sp = &pack->sprites[sprite];
    if (out_width)           *out_width           = sp->width;
    if (out_height)          *out_height          = sp->height;
    if (out_animation_count) *out_animation_count = sp->anim_count;
    if (out_pivot)           *out_pivot           = (dtrs_pivot)sp->pivot;
    return DTRS_OK;
}

int dtrs_sprite_find_animation(const dtrs_pack* pack, uint16_t sprite, const char* name)
{
    if (!pack || sprite >= pack->sprite_count || !name)
        return -1;
    const dtrs_p_sprite* sp = &pack->sprites[sprite];
    for (uint16_t a = 0; a < sp->anim_count; a++)
    {
        const char* n = pack_name(pack, pack->anims[sp->first_anim + a].name_off);
        if (n && strcmp(n, name) == 0)
            return (int)a;
    }
    return -1;
}

const char* dtrs_animation_name(const dtrs_pack* pack, uint16_t sprite, uint16_t animation)
{
    if (!pack || sprite >= pack->sprite_count)
        return NULL;
    const dtrs_p_sprite* sp = &pack->sprites[sprite];
    if (animation >= sp->anim_count)
        return NULL;
    return pack_name(pack, pack->anims[sp->first_anim + animation].name_off);
}

dtrs_result dtrs_animation_get_info(const dtrs_pack* pack, uint16_t sprite, uint16_t animation,
                                    uint16_t* out_frame_count, uint16_t* out_angle_count,
                                    float* out_fps, uint32_t* out_flags)
{
    if (!pack || sprite >= pack->sprite_count)
        return DTRS_ERR_INVALID_ARG;
    const dtrs_p_sprite* sp = &pack->sprites[sprite];
    if (animation >= sp->anim_count)
        return DTRS_ERR_INVALID_ARG;
    const dtrs_p_anim* an = &pack->anims[sp->first_anim + animation];
    if (out_frame_count) *out_frame_count = an->frame_count;
    if (out_angle_count) *out_angle_count = an->angle_count;
    if (out_fps)         *out_fps         = an->fps;
    if (out_flags)       *out_flags       = an->flags;
    return DTRS_OK;
}

dtrs_result dtrs_animation_decode_grid(const dtrs_pack* pack,
                                       uint16_t sprite, uint16_t animation,
                                       uint16_t frame, uint16_t angle,
                                       DTR_ColorRGBA8888* out)
{
    if (!pack || !out || sprite >= pack->sprite_count)
        return DTRS_ERR_INVALID_ARG;
    const dtrs_p_sprite* sp = &pack->sprites[sprite];
    if (animation >= sp->anim_count)
        return DTRS_ERR_INVALID_ARG;
    const dtrs_p_anim* an = &pack->anims[sp->first_anim + animation];
    if (frame >= an->frame_count || angle >= an->angle_count)
        return DTRS_ERR_INVALID_ARG;

    const int W = an->width, H = an->height;
    memset(out, 0, (size_t)W * (size_t)H * sizeof(DTR_ColorRGBA8888));   // holes = transparent

    const uint32_t first_col = an->first_column
                             + ((uint32_t)frame * an->angle_count + angle) * (uint32_t)W;
    for (int x = 0; x < W; x++)
    {
        const uint32_t d = rd_u32(pack->descriptors + (size_t)(first_col + (uint32_t)x) * 4u);
        const uint32_t cnt = DTRS_COL_CNT(d);
        if (cnt == 0u)
            continue;
        const uint32_t off = DTRS_COL_OFF(d);
        int v = (int)DTRS_COL_HO(d);
        for (uint32_t j = 0; j < cnt && v < H; j++)
        {
            if (off + j >= pack->pool_voxels)
                break;
            const uint8_t* vox = pack->voxel_pool + (size_t)(off + j) * DTRS_VOXEL_BYTES;
            const int h = (int)vox[3];
            if ((vox[2] >> 6) != 0)                            // opaque run
            {
                const uint8_t b6 = (uint8_t)(vox[2] & 0x3Fu);
                DTR_ColorRGBA8888 c;
                c.r = vox[0];
                c.g = vox[1];
                c.b = (uint8_t)((b6 << 2) | (b6 >> 4));
                c.a = 255u;
                for (int hh = 0; hh < h && v + hh < H; hh++)
                    out[(size_t)(v + hh) * W + x] = c;
            }
            v += h;
        }
    }
    return DTRS_OK;
}
