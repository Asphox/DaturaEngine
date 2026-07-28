#include "dtr_terrain_renderer.h"
#include "dtr_camera.h"
#include "dtr_math.h"
#include "dtr.h"
#include "dtr_draw_command.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <emmintrin.h>
#include <immintrin.h>

#if defined(_MSC_VER)
#define DTR_THREAD_LOCAL __declspec(thread)
#else
#define DTR_THREAD_LOCAL _Thread_local
#endif

#define DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE 32
#define DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_VOXEL_DISTANCE (DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE/2)
// Max disjoint unpainted screen bands tracked per ray. Surface-voxelized maps
// (arches/tunnels/thin structures) produce many more disjoint bands than a plain
// heightfield: if this is exceeded, the "above the voxel" band is dropped and
// never repainted -> permanent black holes, biased toward the top of the screen.
#define DTR_TERRAIN_RENDERER_MAX_UNDRAWN_SECTION_BY_RAY 8

// Debug: when a ray exhausts max_draw_commands_per_ray (its column had more
// visible detail than the per-ray budget allows), repaint its last draw command
// MAGENTA and stretch it from the stopping voxel up to the top of the screen, so
// over-budget columns are obvious on screen. Compiled out entirely when undefined.
//#define DTR_DEBUG_MARK_RAY_DRAW_COMMAND_OVERFLOW

// Amortized chunked-column resolver (see docs/dtrt_v4_chunked_layout.md). A ray
// stays ~DTRT_CHUNK_DIM steps inside one chunk cell, so we cache the current cell's
// chunk base pointer + base height and only re-read the chunk table on a crossing
// (~1 step in DTRT_CHUNK_DIM). A level change or pmod wrap invalidates via the key.
typedef struct
{
    int                     lvl;
    uint32_t                cx, cy;
    DTR_TerrainVoxelColumn* cols;      // base of the current chunk inside chunk_pool
    int32_t                 base;      // chunk base height offset
} dtr_chunk_cache;

static __forceinline DTR_TerrainVoxelColumn* dtr_resolve_chunked(
    const DTR_TerrainMapVoxel* restrict m, dtr_chunk_cache* restrict c,
    int lvl, uint32_t col_x, uint32_t col_y, int32_t* restrict out_base)
{
    const uint32_t cx = col_x >> DTRT_CHUNK_SHIFT, cy = col_y >> DTRT_CHUNK_SHIFT;
    if (lvl != c->lvl || cx != c->cx || cy != c->cy)
    {
        const DTR_TerrainChunkRef ref = m->mip_chunk_table[lvl][xy_to_zorder_index(cx, cy)];
        c->cols = m->chunk_pool + (size_t)DTR_CHUNKREF_INDEX(ref) * DTRT_CHUNK_AREA;
        c->base = DTR_CHUNKREF_BASE(ref);
        c->lvl = lvl; c->cx = cx; c->cy = cy;
    }
    *out_base = c->base;
    const uint32_t lx = col_x & (DTRT_CHUNK_DIM - 1u), ly = col_y & (DTRT_CHUNK_DIM - 1u);
    return c->cols + xy_to_zorder_index(lx, ly);
}

typedef struct DTR_ColumnSection
{
    // Stored as float (they only ever hold exact integer pixel rows in [0, screen_height]):
    // the per-(voxel x section) visibility test does fmaxf/fminf against these every
    // iteration, so keeping them float removes an int->float convert from the hottest
    // inner loop. Because the values are always exact integers, the integer-space
    // comparisons in the opaque-update path below stay bit-exact.
    float height_start;
    float height_end;
}DTR_ColumnSection;

typedef struct DTR_TerrainRendererTaskContext
{
    const DTR_ParamTerrainRenderer* params;
	uint32_t draw_commands_offset;
    uint16_t index_ray_start;
    uint16_t index_ray_end;
}DTR_TerrainRendererTaskContext;

// ---------------------------------------------------------------------------
// Horizontal draw-command fusion (coalescence).
//
// Adjacent screen columns very often produce the identical vertical span (same
// bot, top and color): flat ground, sky, continuous colour bands. Each repeat
// is one extra FILLED_RECT / quad. Horizontal fusion keeps ONE command and
// widens it across those columns (right += 1) instead of emitting new ones.
//
// It runs inline during emission -- the neighbour column's commands are still
// cache-hot -- right after the existing vertical merge. A per-row index gives
// an O(1) lookup of the previous ray's span at a given bottom row; a ray-index
// stamp avoids clearing the index every ray. Correctness does NOT rely on the
// index being exact: the candidate's bot/top/color/right are re-checked before
// merging, so a stale slot can only cost a missed merge, never a wrong one.
// Each task only widens commands inside its own claimed buffer slice, so this
// is safe under the parallel renderer (no cross-task writes).
//
// Set to 0 to restore the previous (per-column) behaviour for A/B comparison.
#define DTR_TERRAIN_HFUSION 1

#if DTR_TERRAIN_HFUSION
typedef struct DTR_HFusionSlot
{
    DTR_DrawCommand*    cmd;    // last command written at this bottom row
    uint16_t            ray;    // ray index that wrote it (stamp; avoids clearing)
}DTR_HFusionSlot;

// Register command `pc` (a FILLED_RECT) as the current ray's span at its bottom
// row. Relies on `hidx` and `i_ray` being in scope (render task only). No-op if
// the index could not be allocated.
#define DTR_HFUSION_REGISTER(pc)                                               \
    do {                                                                       \
        if (hidx) {                                                            \
            const uint16_t _rb = (uint16_t)(pc)->filled_rect.bot;              \
            hidx[_rb].cmd = (pc);                                              \
            hidx[_rb].ray = i_ray;                                             \
        }                                                                      \
    } while (0)
#else
#define DTR_HFUSION_REGISTER(pc) ((void)0)
#endif

void __internal_dtr_terrain_renderer_task(DTR_TaskContext* task_context)
{
    DTR_TerrainRendererTaskContext* restrict task_context_param = (DTR_TerrainRendererTaskContext*)task_context->address;
	const DTR_Camera* restrict camera = dtr_graphical_context_get_camera(task_context_param->params->graphical_context);
	uint16_t render_width;
	uint16_t render_height;
	dtr_graphical_context_get_render_resolution(task_context_param->params->graphical_context, &render_width, &render_height);
	zbuffer16_t* restrict zbuffer = dtr_graphical_context_get_zbuffer(task_context_param->params->graphical_context);
	DTR_DrawCommand* restrict draw_command_buffer = dtr_graphical_context_get_draw_command_buffer(task_context_param->params->graphical_context);
	const DTR_ParamTerrainRenderer* restrict params = task_context_param->params;
	const uint16_t i_start_ray = task_context_param->index_ray_start;
    const uint16_t i_end_ray = task_context_param->index_ray_end;
	const uint32_t max_draw_commands_per_ray = params->max_draw_commands_per_ray;
	const uint32_t max_draw_commanbs_task = (i_end_ray - i_start_ray + 1) * max_draw_commands_per_ray;

    const DTR_TerrainMapVoxel* restrict terrain_map = params->terrain_map;

    const uint32_t u_screen_height = render_height;
    const float screen_height = (float)u_screen_height;
    const float heightmap_width = terrain_map->width;
    const float heightmap_height = terrain_map->height;
    const float max_x = heightmap_width - 1;
    const float max_y = heightmap_height - 1;
    const uint32_t heightmap_width_i = (uint32_t)heightmap_width;
    const uint32_t heightmap_height_i = (uint32_t)heightmap_height;
    const float camera_y = camera->y;
    const float camera_angle_step = camera->fov / (float)(render_width);
    const float camera_fov_half = camera->fov / 2.0f;
    
    // 1. Calculate the screen's aspect ratio
    const float aspect_ratio = camera->aspect_ratio == 0.0f ? (float)render_width / (float)render_height : camera->aspect_ratio;
    // 2. Get the tan of half your HORIZONTAL FOV
    //    (Your camera->fov is the *total* HFOV, so divide by 2)
    const float tan_hfov_half = tanf(camera->fov / 2.0f);
    // 3. Calculate the tan of half the VERTICAL FOV using the aspect ratio
    const float tan_vfov_half = tan_hfov_half / aspect_ratio;
    // 4. This is your new, correct scale factor.
    //    It's the "focal length" for the Y-axis, in pixels.
    const float scale_factor_height = (screen_height / 2.0f) / tan_vfov_half;
    const float scale_factor_height_times_camera_y = scale_factor_height * camera_y;

    // z_angle est un faux tangage : décalage vertical de l'horizon, exprimé en FRACTION
    // de render_height (donc indépendant de la résolution). z_angle == 0 place l'horizon
    // au CENTRE de l'écran (vue de niveau) ; z_angle = +/-1.5 l'amène en bas / en haut de
    // l'écran => plage haut/bas symétrique. Le gain 0.3333 = 0.5 / 1.5 (clamp).
    const float screen_height_offseted = screen_height * (0.5f - 0.3333f * camera->z_angle);
    const float camera_y_angle_cos = cosf(camera->y_angle);
    const float camera_y_angle_sin = sinf(camera->y_angle);
    const uint16_t zbuffer_16_unorm = (uint16_t)((float)UINT16_MAX / camera->render_distance);
	// Render the whole task into a private scratch buffer (worst-case sized:
	// nb_rays * per_ray), then at the end claim EXACTLY the emitted count from the
	// shared draw-command buffer and memcpy it in. Because the entire task lives in
	// one contiguous scratch, the vertical-merge / horizontal-fusion pointers stay
	// valid with zero changes, and the shared buffer ends up packed with NO holes
	// (each task consumes only what it actually used).
	//
	// The scratch is thread-local and grown on demand (never freed): a worker runs
	// tasks sequentially, so reusing it across frames/tasks avoids a malloc+free per
	// task (the worst case is ~per_ray*width = tens of MB for a single-worker task).
	// It is written before it is read, so it needs no zeroing.
	static DTR_THREAD_LOCAL DTR_DrawCommand* tls_scratch = NULL;
	static DTR_THREAD_LOCAL uint32_t          tls_scratch_cap = 0;   // capacity in commands
	if (tls_scratch_cap < max_draw_commanbs_task)
	{
		DTR_DrawCommand* grown = (DTR_DrawCommand*)realloc(tls_scratch, (size_t)max_draw_commanbs_task * sizeof(DTR_DrawCommand));
		if (grown == NULL)
			return;                     // OOM: keep the old scratch, skip this task's rays
		tls_scratch = grown;
		tls_scratch_cap = max_draw_commanbs_task;
	}
	DTR_DrawCommand* restrict draw_commands = tls_scratch;

    // Terrain mipmap LOD: precompute the distance at which each level kicks in.
    // We switch from level L to L+1 once a level-L texel (world width 2^L) projects
    // narrower than one screen column (world width ~ d * camera_angle_step):
    //   mip_switch_distance[L] = 2^(L-1) / (camera_angle_step * aggressiveness).
    // aggressiveness <= 0 disables mipmaps (always level 0); > 1 switches sooner.
    float mip_switch_distance[DTR_TERRAIN_MAP_MAX_MIP_LEVELS];
    uint8_t mip_max_level = 0;
    {
        const float agg = camera->mipmap_aggressiveness;
        const uint8_t mip_level_count = terrain_map->mip_level_count;
        if (agg > 0.0f && mip_level_count > 1)
        {
            mip_max_level = (uint8_t)(mip_level_count - 1);
            const float inv = 1.0f / (camera_angle_step * agg);
            mip_switch_distance[0] = 0.0f;
            for (uint8_t L = 1; L <= mip_max_level; L++)
                mip_switch_distance[L] = (float)(1u << (L - 1)) * inv;
        }
    }

    // x angle can't be represented as a real rotation because we render terrain in columns
    // so we calculate a Y-screen offset to apply on each column based on the x-angle
    // => we want an offset of :
    //  45�     : half the render-height to the bottom on the first column and half the render-height to the top on the last column
    //  -45�    : half the render-height to the top on the first column and half the render-height to the bottom on the last column
    // 0�       : none
    // in short => offset on the first column is -nb_lines*tan(x_angle)/2, offset on the last column is nb_lines*tan(x_angle)/2
    // and so increment for each line is (nb_lines*tan(x_angle)/2 - (-nb_lines*tan(x_angle)/2))/nb_columns => nb_lines*tan(x_angle)/nb_columns
	const float camera_x_angle_tan = tanf(camera->x_angle);
    const float x_angle_yscreen_offset_first_column = -render_height * camera_x_angle_tan / 2.0f;
    const float x_angle_yscreen_offset_increment_column = render_height * camera_x_angle_tan / render_width;

    // Ray-count LOD (always on). Beyond ray_thin_start_level, keep only 1 column in
    // ray_thin_stride and let each survivor widen its far rects to cover the columns
    // that stopped. The stride is a CONSTANT ~= the oversampling ratio
    // (mipmap_aggressiveness), NOT 2^(level-1): rays-per-texel stays roughly constant with
    // distance (both ray spacing and texel size scale with d), so a per-level doubling
    // stride throws away far more than the redundancy and shimmers hard when moving.
    const uint8_t ray_thin_start_level = 2u;
    uint32_t ray_thin_stride = 1u;
    if (mip_max_level >= ray_thin_start_level)
    {
        // Largest power of two <= mipmap_aggressiveness (capped), i.e. how many rays are
        // redundant per texel. agg <= 1 -> stride 1 -> thinning effectively off.
        while ((ray_thin_stride << 1) <= 8u && (float)(ray_thin_stride << 1) <= camera->mipmap_aggressiveness)
            ray_thin_stride <<= 1;
    }
    // undrawn sections array
    DTR_ColumnSection undrawn_sections[DTR_TERRAIN_RENDERER_MAX_UNDRAWN_SECTION_BY_RAY];

    DTR_DrawCommand* p_current_draw_command = draw_commands;

#if DTR_TERRAIN_HFUSION
    // Per-row horizontal-fusion index (see top of file). Thread-local + grown on
    // demand (never freed), same as the scratch above. It MUST be zeroed per task:
    // a stale {cmd, ray} left from a previous frame could otherwise false-match (the
    // reused scratch would make the stale pointer resolve into live memory). The
    // memset costs what the old per-task calloc paid, minus the allocation.
    // A NULL result (OOM) simply disables fusion for this task. bot is in [0, render_height].
    const uint32_t hidx_needed = (uint32_t)render_height + 1u;
    static DTR_THREAD_LOCAL DTR_HFusionSlot* tls_hidx = NULL;
    static DTR_THREAD_LOCAL uint32_t          tls_hidx_cap = 0;
    if (tls_hidx_cap < hidx_needed)
    {
        DTR_HFusionSlot* grown = (DTR_HFusionSlot*)realloc(tls_hidx, (size_t)hidx_needed * sizeof(DTR_HFusionSlot));
        if (grown != NULL) { tls_hidx = grown; tls_hidx_cap = hidx_needed; }
    }
    DTR_HFusionSlot* restrict hidx = tls_hidx;
    if (hidx)
        memset(hidx, 0, (size_t)hidx_needed * sizeof(DTR_HFusionSlot));
#endif

    for (uint16_t i_ray = i_start_ray; i_ray <= i_end_ray; i_ray++)
    {
        DTR_DrawCommand* const p_ray_end_draw_command = p_current_draw_command + max_draw_commands_per_ray;
        const uint32_t ray_start_offset_in_zbuffer = i_ray * render_height;
        const uint32_t ray_start_offset_in_zbuffer_n2 = ray_start_offset_in_zbuffer >> 1; // divided by to for filling zbuffer by 32 bits packs

        // Ray-count LOD: non-survivor columns (not a multiple of ray_thin_stride) stop
        // where the thinning band begins; survivors run full distance and widen their
        // far rects (below) to cover them. Constant stride -> ~1 ray per texel at every
        // band, so it does not shimmer the way a per-level doubling stride would.
        float current_ray_max_distance = camera->render_distance;
        if (ray_thin_stride > 1u && (i_ray & (ray_thin_stride - 1u)) != 0u)
            current_ray_max_distance = dtr_fast_fminf(current_ray_max_distance, mip_switch_distance[ray_thin_start_level]);

        uint8_t nb_undrawn_sections = 1;
        undrawn_sections[0].height_start = 0.0f;
        undrawn_sections[0].height_end = screen_height;

        //draw_commands_for_transparent_voxel.clear();

        const float x_angle_column_y_screen_offset = x_angle_yscreen_offset_first_column + i_ray * x_angle_yscreen_offset_increment_column;

        const float current_ray_angle = camera->y_angle - camera_fov_half + camera_angle_step * i_ray;
        const float current_ray_cos = cosf(current_ray_angle);
        const float current_ray_sin = sinf(current_ray_angle);

        // check the distance range of intersection between the ray and the terrain
        float ray_range_min_distance = 1.0f;
        float ray_range_max_distance = current_ray_max_distance;
        if (fabsf(current_ray_cos) < 1e-6f)
        {
            if (camera->x < 0.0f || camera->x > terrain_map->width) continue; // ray never hit the terrain
        }
        else
        {
            float t1 = - (camera->x / current_ray_cos);
            float t2 = (terrain_map->width - camera->x) / current_ray_cos;
            float tmin = dtr_fast_fminf(t1, t2);
            float tmax = dtr_fast_fmaxf(t1, t2);
            ray_range_min_distance = dtr_fast_fmaxf(ray_range_min_distance, tmin);
            ray_range_max_distance = dtr_fast_fminf(ray_range_max_distance, tmax);
        }
        if (fabsf(current_ray_sin) < 1e-6f)
        {
            if (camera->z < 0.0f || camera->z > terrain_map->height) continue; // ray never hit the terrain
        }
        else
        {
            float t1 = -(camera->z / current_ray_sin);
            float t2 = (terrain_map->height - camera->z) / current_ray_sin;
            float tmin = dtr_fast_fminf(t1, t2);
            float tmax = dtr_fast_fmaxf(t1, t2);
            ray_range_min_distance = dtr_fast_fmaxf(ray_range_min_distance, tmin);
            ray_range_max_distance = dtr_fast_fminf(ray_range_max_distance, tmax);
        }


        const float rvrse_diff_camera_y_angle_and_ray_angle_cos = 1.0f / (camera_y_angle_cos * current_ray_cos + camera_y_angle_sin * current_ray_sin);
        // F in : D = R(1+C(f-1)) => D = R*F   F = 1+C(f-1)
        const float radial_norm_compensation_factor = 1.0f + (1.0f - camera->fisheye_factor) * (rvrse_diff_camera_y_angle_and_ray_angle_cos - 1.0f);
        // Setup initial prefetches before the main loop starts (PREFETCH_DISTANCE steps ahead)
        static_assert(DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE != 0 && (DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE & (DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE - 1)) == 0, "PREFETCH_DISTANCE must be a power of two");

        // SoA for prefetched info
        float prefetched_distance[DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE] = {0.f};
        float prefetched_compensed_distance[DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE] = { 0.f };
        uint32_t prefetched_ray_x_i[DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE] = { 0 };
        uint32_t prefetched_ray_y_i[DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE] = { 0 };
        DTR_TerrainVoxelColumn* prefetched_voxel_column[DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE] = { 0 };
        // Chunk base height per prefetched slot: absolute height_offset = base + column.height_offset.
        int16_t prefetched_chunk_base[DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE] = { 0 };
        // Mip level per prefetched slot (used by ray-count LOD to widen a survivor's far rects).
        uint8_t prefetched_level[DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE] = { 0 };

        // The prefetch frontier marches with a level-dependent step (2^level): coarser
        // mip levels far from the camera advance faster (the performance win). The
        // frontier level is bumped monotonically as the distance crosses each threshold.
        float prefetch_frontier_distance = ray_range_min_distance;
        int prefetch_frontier_level = 0;
        // Chunk resolver cache, fresh per ray (invalid key so the first resolve misses).
        dtr_chunk_cache ccache;
        ccache.lvl = -1; ccache.cx = 0xFFFFFFFFu; ccache.cy = 0xFFFFFFFFu;
        for (int i = 0; i < DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE; ++i)
        {
            while (prefetch_frontier_level < mip_max_level && prefetch_frontier_distance >= mip_switch_distance[prefetch_frontier_level + 1])
                ++prefetch_frontier_level;
            const int lvl = prefetch_frontier_level;
            prefetched_distance[i] = prefetch_frontier_distance;
            prefetched_compensed_distance[i] = prefetch_frontier_distance * radial_norm_compensation_factor;
            const uint32_t rx = (uint32_t)(camera->x + prefetched_compensed_distance[i] * current_ray_cos);
            const uint32_t ry = (uint32_t)(camera->z + prefetched_compensed_distance[i] * current_ray_sin);
            prefetched_ray_x_i[i] = rx;
            prefetched_ray_y_i[i] = ry;
            int32_t cbase;
            prefetched_voxel_column[i] = dtr_resolve_chunked(terrain_map, &ccache, lvl,
                dtr_fast_pmod2p(rx >> lvl, heightmap_width_i >> lvl),
                dtr_fast_pmod2p(ry >> lvl, heightmap_height_i >> lvl), &cbase);
            prefetched_chunk_base[i] = (int16_t)cbase;
            prefetched_level[i] = (uint8_t)lvl;
            _mm_prefetch((const char*)(prefetched_voxel_column[i]), _MM_HINT_T0);
            prefetch_frontier_distance += (float)(1u << lvl);
        }

        uint32_t* restrict zbuffer32 = ((uint32_t*)zbuffer) + ray_start_offset_in_zbuffer_n2;

        float current_distance = ray_range_min_distance;
        uint16_t u_current_distance = 0;
        int step_index = 0;

        // Vertical-continuity ("ybuffer") state. The ray samples distance in discrete steps,
        // so a surface that rises more than one pixel between two steps leaves unpainted rows
        // in between (worst on thin voxels and across mip-level steps where the step doubles):
        // we see through to whatever is behind. We remember the PREVIOUS step's projection
        // (offset + scale/d) and re-project each opaque voxel's own world height at that
        // distance, then pull its bottom edge down to there. Re-projecting the voxel's OWN
        // height (not a tracked frontier) means a ceiling only bridges its own ~1px step
        // motion and never reaches down across the air gap to the floor below it.
        _Bool  has_prev_step = 0;
        float  prev_common_global_height_offset = 0.0f;
        float  prev_scale_factor_height_times_rdistance = 0.0f;

        while (current_distance < ray_range_max_distance)
        {
            const int current_info_index = dtr_fast_pmod2p(step_index, DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE);
			const int column_voxel_data_to_prefetch = dtr_fast_pmod2p(step_index + DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_VOXEL_DISTANCE, DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE);
            const uint32_t index_start_voxel = prefetched_voxel_column[column_voxel_data_to_prefetch]->index_start_voxel;
            _mm_prefetch((const char*)(terrain_map->voxel_pool + index_start_voxel), _MM_HINT_T0);

            const DTR_TerrainVoxelColumn current_voxel_column = *prefetched_voxel_column[current_info_index];
            const float current_column_height_offset =
                (float)((int32_t)prefetched_chunk_base[current_info_index] + (int32_t)current_voxel_column.height_offset);
            // Ray-count LOD: in the thinning band a survivor covers ray_thin_stride
            // screen columns (the ones that stopped). Read the slot's level before the
            // refill below overwrites it. Near bands keep the normal width 1.
            int16_t ray_span_right = (int16_t)(i_ray + 1);
            if (ray_thin_stride > 1u && prefetched_level[current_info_index] >= ray_thin_start_level)
            {
                uint32_t r = (uint32_t)i_ray + ray_thin_stride;
                if (r > (uint32_t)render_width) r = render_width;
                ray_span_right = (int16_t)r;
            }
            current_distance = prefetched_distance[current_info_index];
            u_current_distance = dtr_fast_pf_to_u32(current_distance);

            const float rdistance = _mm_cvtss_f32(_mm_rcp_ss(_mm_set_ss(current_distance))); // fast 1.0f / current_distance
            const float scale_factor_height_times_rdistance = scale_factor_height * rdistance;
            const float height_offset = screen_height_offseted - scale_factor_height_times_camera_y * rdistance;

            // We no longer need the current_prefetched_info to represents the current info, so we can start calculating the DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE-th ahead
            while (prefetch_frontier_level < mip_max_level && prefetch_frontier_distance >= mip_switch_distance[prefetch_frontier_level + 1])
                ++prefetch_frontier_level;
            const int refill_lvl = prefetch_frontier_level;
            prefetched_distance[current_info_index] = prefetch_frontier_distance;
            prefetched_compensed_distance[current_info_index] = prefetch_frontier_distance * radial_norm_compensation_factor;
            const uint32_t ray_x_i = (uint32_t)(camera->x + prefetched_compensed_distance[current_info_index] * current_ray_cos);
            const uint32_t ray_y_i = (uint32_t)(camera->z + prefetched_compensed_distance[current_info_index] * current_ray_sin);
            prefetched_ray_x_i[current_info_index] = ray_x_i;
            prefetched_ray_y_i[current_info_index] = ray_y_i;
            int32_t refill_cbase;
            prefetched_voxel_column[current_info_index] = dtr_resolve_chunked(terrain_map, &ccache, refill_lvl,
                dtr_fast_pmod2p(ray_x_i >> refill_lvl, heightmap_width_i >> refill_lvl),
                dtr_fast_pmod2p(ray_y_i >> refill_lvl, heightmap_height_i >> refill_lvl), &refill_cbase);
            prefetched_chunk_base[current_info_index] = (int16_t)refill_cbase;
            prefetched_level[current_info_index] = (uint8_t)refill_lvl;
            _mm_prefetch((const char*)(prefetched_voxel_column[current_info_index]), _MM_HINT_T0);
            prefetch_frontier_distance += (float)(1u << refill_lvl);

            const DTR_TerrainVoxel* restrict p_column_voxel_start = terrain_map->voxel_pool + current_voxel_column.index_start_voxel;

            const uint32_t nb_voxels_in_column = current_voxel_column.nb_voxels;
            float accumulated_column_height = current_column_height_offset;

            const uint16_t zbuffer_distance = u_current_distance * zbuffer_16_unorm;
            const uint32_t zbuffer_distance_pack32 = (uint32_t)zbuffer_distance | ((uint32_t)zbuffer_distance << 16);
            // Broadcast the 32-bit pack (2 zbuffer entries) across a 256-bit lane once
            // per step, so the per-section zbuffer fill below stores 16 entries at a time.
            const __m256i zbuffer_distance_pack256 = _mm256_set1_epi32((int)zbuffer_distance_pack32);
            const float common_global_height_offset = height_offset + x_angle_column_y_screen_offset;
            // for each voxel in the current batch
            for (uint32_t i_voxel = 0; i_voxel < nb_voxels_in_column; i_voxel++)
            {
                const DTR_TerrainVoxel* restrict p_current_voxel = &(p_column_voxel_start[i_voxel]);
                const float current_voxel_height = p_current_voxel->height;
                const float current_voxel_height_start = accumulated_column_height;
                const float current_voxel_height_end = current_voxel_height_start + current_voxel_height;
                accumulated_column_height = current_voxel_height_end;

                // If the voxel is fully transparent, we skip it.
                if (p_current_voxel->color.a == 0)
                    continue;

                float current_voxel_screen_height_start = common_global_height_offset + scale_factor_height_times_rdistance * current_voxel_height_start;
                float current_voxel_screen_height_end = common_global_height_offset + scale_factor_height_times_rdistance * current_voxel_height_end;

                // We must determine which sections of the voxel are visible, and add a draw command for each visible section.
                current_voxel_screen_height_start = dtr_fast_fclampf(current_voxel_screen_height_start, 0.f, screen_height);
                current_voxel_screen_height_end = dtr_fast_fclampf(current_voxel_screen_height_end, 0.f, screen_height);
                const _Bool is_new_voxel_opaque = p_current_voxel->color.a == 3;

                // Vertical-continuity fill (see the per-ray comment above). Bridge the inter-step
                // gap by lowering this voxel's bottom to where its OWN bottom edge projected one
                // distance-step ago. That target is this same surface's previous position, so the
                // fill spans exactly the step's screen motion of this surface and nothing else: a
                // floor/ceiling air gap is preserved (the ceiling re-projects to just above itself,
                // never down to the floor) and mip-step transitions are handled (bigger step => the
                // re-projected target is just proportionally further down). undrawn_sections still
                // clips the widened span, so already-painted/occluded rows are untouched.
                if (is_new_voxel_opaque && has_prev_step)
                {
                    const float prev_bottom = prev_common_global_height_offset
                        + prev_scale_factor_height_times_rdistance * current_voxel_height_start;
                    if (prev_bottom < current_voxel_screen_height_start)
                        current_voxel_screen_height_start = prev_bottom < 0.0f ? 0.0f : prev_bottom;
                }

                // Determines what sections of the voxel can be drawn (common with undrawn sections) and creates a draw command for each visisble section
                // Then updates the undrawn sections array (only if voxel is opaque)
                for (uint8_t i_undrawn_section = 0; i_undrawn_section < nb_undrawn_sections; i_undrawn_section++)
                {
                    DTR_ColumnSection* p_current_undrawn_section = &(undrawn_sections[i_undrawn_section]);
                    const float visible_start = dtr_fast_fmaxf(current_voxel_screen_height_start, p_current_undrawn_section->height_start);
                    const float visible_end = dtr_fast_fminf(current_voxel_screen_height_end, p_current_undrawn_section->height_end);
                    if (visible_start < visible_end)
                    {
                        const uint16_t u_visible_start = dtr_fast_pf_to_u32(visible_start);
                        const uint16_t u_visible_end = dtr_fast_pf_to_u32(visible_end);
                        if (u_visible_start == u_visible_end)
                            continue; // 0px intersection with THIS band only; other disjoint bands may still be hit

                        DTR_DrawCommand cmd;
                        cmd.type = DTR_DCT_FILLED_RECT;
                        cmd.filled_rect.left = i_ray;
                        cmd.filled_rect.right = ray_span_right;
                        cmd.filled_rect.bot = u_visible_start;
                        cmd.filled_rect.top = u_visible_end;
                        cmd.filled_rect.color = dtr_color_rgba8862_to_rgba8888(p_current_voxel->color);

                        if (is_new_voxel_opaque)
                        {
                            // Update the undrawn sections list. This is the crucial part.
                            // Compare in the SAME integer (pixel) space as the assignments
                            // below (u_visible_start/u_visible_end). Comparing the raw floats
                            // here while assigning the rounded ints could collapse one side
                            // of a "middle split" to height_start == height_end, creating
                            // 0px-tall sections that pile up and saturate the array.
                            // NOTE: height_start/end are float now but only ever hold exact
                            // integer rows (init + u_visible_* assignments), so comparing the
                            // uint u_visible_* against them stays an exact integer comparison.
                            const _Bool covers_bottom = u_visible_start <= p_current_undrawn_section->height_start;
                            const _Bool covers_top = u_visible_end >= p_current_undrawn_section->height_end;
                            if (covers_bottom && covers_top) // Case A: The voxel completely covers the section.
                            {
                                const size_t elements_to_move = (nb_undrawn_sections - 1) - i_undrawn_section;
                                if (elements_to_move > 0)
                                    memmove(&undrawn_sections[i_undrawn_section], &undrawn_sections[i_undrawn_section + 1], elements_to_move * sizeof(DTR_ColumnSection));
                                nb_undrawn_sections--;
                            }
                            else if (covers_bottom)
                            {
                                p_current_undrawn_section->height_start = u_visible_end;
                            }
                            else if (covers_top)
                            {
                                p_current_undrawn_section->height_end = u_visible_start;
                            }
                            //The voxel is in the middle, splitting the section in two.
                            else
                            {
                                if (nb_undrawn_sections < DTR_TERRAIN_RENDERER_MAX_UNDRAWN_SECTION_BY_RAY)
                                {
                                    // Add a new section for the part *above* the voxel.
                                    undrawn_sections[nb_undrawn_sections].height_start = u_visible_end;
                                    undrawn_sections[nb_undrawn_sections].height_end = p_current_undrawn_section->height_end;
                                    nb_undrawn_sections++;
                                }
                                // Then, modify the current section to be the part *below* the voxel.
                                p_current_undrawn_section->height_end = u_visible_start;
                            }
                            if (nb_undrawn_sections == 1 && p_current_undrawn_section->height_start == p_current_undrawn_section->height_end)
                                nb_undrawn_sections = 0;
                        }

                        // fill zbuffer section, once per screen column this span covers:
                        // width 1 normally, ray_thin_stride for a widened LOD survivor, so
                        // sprites clip against the terrain correctly in the covered columns.
                        // Fill EXACTLY rows [u_visible_start, u_visible_end) (top-exclusive,
                        // matching the drawn rect) in every covered column. Writing whole
                        // 32-bit packs must never touch pack index render_height/2, which is
                        // the first pack of the NEXT column: the previous inclusive/rounded
                        // bounds spilled there (heap OOB on the last column, cross-column
                        // corruption + inter-task race on inner columns). u_visible_end is
                        // clamped to render_height, so pack_end <= zb_col_stride here.
                        const uint32_t zb_col_stride = (uint32_t)render_height >> 1;   // uint32 packs per column
                        const uint32_t zb_span_cols  = (uint32_t)ray_span_right - (uint32_t)i_ray;
                        for (uint32_t zb_c = 0; zb_c < zb_span_cols; zb_c++)
                        {
                            uint32_t* restrict  zb32 = zbuffer32 + (size_t)zb_c * zb_col_stride;
                            zbuffer16_t* restrict zb16 = (zbuffer16_t*)zb32;
                            uint32_t lo = u_visible_start;
                            const uint32_t hi = u_visible_end;               // exclusive
                            // Odd bottom edge: one scalar entry, then lo is pack-aligned (even).
                            if (lo & 1u) { zb16[lo] = zbuffer_distance; ++lo; }
                            // Full 32-bit packs cover the even-aligned middle [lo, hi & ~1).
                            uint32_t pack = lo >> 1;
                            const uint32_t pack_end = hi >> 1;               // exclusive: packs [pack, pack_end)
                            // AVX2: 8 packs = 16 zbuffer entries per store (unaligned base).
                            for (; pack + 8u <= pack_end; pack += 8u)
                                _mm256_storeu_si256((__m256i*)(zb32 + pack), zbuffer_distance_pack256);
                            for (; pack < pack_end; ++pack)
                                zb32[pack] = zbuffer_distance_pack32;
                            // Odd top edge: one leftover scalar entry at hi-1 (within THIS column).
                            if (hi & 1u)
                                zb16[hi - 1u] = zbuffer_distance;
                        }


                        // Vertical merge: extend the last one/two commands of THIS ray
                        // when the span continues the same colour with an adjacent edge.
                        if (p_current_draw_command >= draw_commands + 2)
                        {
                            DTR_DrawCommand* const p_n_1 = p_current_draw_command - 1;
                            DTR_DrawCommand* const p_n_2 = p_current_draw_command - 2;
                            // Same colour AND same horizontal extent: a widened LOD
                            // survivor must not merge into a narrower neighbour (or vice
                            // versa) across a thinning-band boundary, which would drop the
                            // wider coverage. With thinning off, right is always i_ray+1 so
                            // this is a no-op.
                            const _Bool same_color_as_n_1 = p_n_1->filled_rect.color.rgba == cmd.filled_rect.color.rgba
                                                          && p_n_1->filled_rect.right == cmd.filled_rect.right;
                            const _Bool same_color_as_n_2 = p_n_2->filled_rect.color.rgba == cmd.filled_rect.color.rgba
                                                          && p_n_2->filled_rect.right == cmd.filled_rect.right;

                            if (same_color_as_n_1)
                            {
                                if (p_n_1->filled_rect.top == cmd.filled_rect.bot)
                                {
                                    p_n_1->filled_rect.top = cmd.filled_rect.top;
                                    DTR_HFUSION_REGISTER(p_n_1);
                                    continue;
                                }
                                else if (p_n_1->filled_rect.bot == cmd.filled_rect.top)
                                {
                                    p_n_1->filled_rect.bot = cmd.filled_rect.bot;
                                    DTR_HFUSION_REGISTER(p_n_1);
                                    continue;
                                }
                            }
                            if (same_color_as_n_2)
                            {
                                if (p_n_2->filled_rect.top == cmd.filled_rect.bot)
                                {
                                    p_n_2->filled_rect.top = cmd.filled_rect.top;
                                    DTR_HFUSION_REGISTER(p_n_2);
                                    continue;
                                }
                                else if (p_n_2->filled_rect.bot == cmd.filled_rect.top)
                                {
                                    p_n_2->filled_rect.bot = cmd.filled_rect.bot;
                                    DTR_HFUSION_REGISTER(p_n_2);
                                    continue;
                                }
                            }
                        }

#if DTR_TERRAIN_HFUSION
                        // Horizontal merge: if the previous ray (column i_ray-1) drew an
                        // identical span at this bottom row, widen it rightward instead of
                        // emitting a new command. The bot/top/color/right re-check keeps
                        // this correct even if the index slot is stale.
                        if (hidx)
                        {
                            const uint16_t kb = (uint16_t)cmd.filled_rect.bot;
                            DTR_DrawCommand* const c = (hidx[kb].ray == (uint16_t)(i_ray - 1)) ? hidx[kb].cmd : (DTR_DrawCommand*)0;
                            if (c
                                && c->filled_rect.bot == cmd.filled_rect.bot
                                && c->filled_rect.right == (int16_t)i_ray
                                && c->filled_rect.top == cmd.filled_rect.top
                                && c->filled_rect.color.rgba == cmd.filled_rect.color.rgba)
                            {
                                c->filled_rect.right = (int16_t)(i_ray + 1);
                                hidx[kb].cmd = c;
                                hidx[kb].ray = i_ray;
                                continue;
                            }
                        }
#endif

                        *p_current_draw_command = cmd;
                        DTR_HFUSION_REGISTER(p_current_draw_command);
                        ++p_current_draw_command;
                        // we hit the maximum number of draw commands for this ray ... you must stop
                        if (p_current_draw_command >= p_ray_end_draw_command)
                        {
                            goto lbl_end_ray;
                        }
                    }
                }
            }

            // remember this step's projection so the next step can re-project surfaces onto it
            prev_common_global_height_offset = common_global_height_offset;
            prev_scale_factor_height_times_rdistance = scale_factor_height_times_rdistance;
            has_prev_step = 1;

            // if the column is fully drawn (no more undrawn section) => we can step out
            if (nb_undrawn_sections == 0)
                break;
            ++step_index;
        }

        // appends transparent voxels
        //for (const VXTR_DrawCommand& draw_command_transparent_voxel : draw_commands_for_transparent_voxel)
        //{
        //    draw_commands.commands[i_line][ctx_ray.current_draw_command_idx] = draw_command_transparent_voxel;
        //    ++ctx_ray.current_draw_command_idx;
        //}
    lbl_end_ray:
        ;
    }
    
    const uint32_t emitted_draw_commands = (uint32_t)(p_current_draw_command - draw_commands);
    if (emitted_draw_commands > 0)
    {
        // Claim exactly what we emitted and copy the scratch in contiguously -> the
        // shared buffer stays hole-free. If the buffer is full the whole task's spans
        // are dropped (raise the buffer cap via set_max_nb_draw_commands).
        uint32_t dst_offset;
        if (dtr_graphical_context_claim_draw_commands(params->graphical_context, emitted_draw_commands, &dst_offset) == DTR_ESuccess)
            memcpy(draw_command_buffer + dst_offset, draw_commands, (size_t)emitted_draw_commands * sizeof(DTR_DrawCommand));
    }

    // draw_commands (tls_scratch) and hidx (tls_hidx) are thread-local and reused
    // across tasks/frames -> intentionally NOT freed here.
}

#define MAX_TERRAIN_RENDERER_WORKER_COUNT 256

void dtr_terrain_renderer(DTR_ParamTerrainRenderer* params)
{
	// We ask to the engine how many worker are dedicated to terrain rendering tasks
    size_t terrain_renderer_worker_count = 0;
	DTR_Engine* engine = dtr_graphical_context_get_engine(params->graphical_context);
	dtr_engine_get_option(engine, DTR_ENGINE_OPTION_TERRAIN_RENDERER_WORKER_COUNT, &terrain_renderer_worker_count);
	uint16_t render_width;
	uint16_t render_height;
	dtr_graphical_context_get_render_resolution(params->graphical_context, &render_width, &render_height);
    if(terrain_renderer_worker_count <= 0)
		terrain_renderer_worker_count = 1;
    else if(terrain_renderer_worker_count > MAX_TERRAIN_RENDERER_WORKER_COUNT)
		terrain_renderer_worker_count = MAX_TERRAIN_RENDERER_WORKER_COUNT;

    const int32_t rays_per_task = render_width / terrain_renderer_worker_count;

	DTR_Task                            render_terrain_tasks[MAX_TERRAIN_RENDERER_WORKER_COUNT];
	DTR_TerrainRendererTaskContext      task_contexts[MAX_TERRAIN_RENDERER_WORKER_COUNT];
    
	// Divide the work between the available terrain renderer workers
    for (size_t i_task = 0; i_task < terrain_renderer_worker_count; i_task++)
    {
        DTR_TerrainRendererTaskContext* task_context = &task_contexts[i_task];
		DTR_Task* task = &render_terrain_tasks[i_task];
		task_context->params = params;
		task_context->index_ray_start = i_task * rays_per_task;
		task_context->index_ray_end = (i_task == terrain_renderer_worker_count - 1)
            ? (render_width - 1)
			: ((i_task + 1) * rays_per_task - 1);
		// No pre-claim: each task renders into its own scratch and claims exactly the
		// commands it emitted at the end (see __internal_dtr_terrain_renderer_task).
		task->context.address = task_context;
		task->priority = 0;
		task->task_function = __internal_dtr_terrain_renderer_task;
		task->task_finalizer = NULL;
    }

    // Tasks self-claim their exact output at completion, so nothing to reserve here;
    // just wait for them. The frame's terminating DTR_DCT_END is written by the app
    // after all pipeline stages (terrain + sprites).
    const DTR_Job job = dtr_engine_execute_tasks(engine, render_terrain_tasks, terrain_renderer_worker_count, DTR_ETP_CurrentThreadAsWorker);
    dtr_engine_wait_for_job(engine, job);
}