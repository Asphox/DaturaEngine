#include "dtr_terrain_renderer.h"
#include "dtr_camera.h"
#include "dtr_math.h"
#include "dtr.h"
#include "dtr_draw_command.h"
#include <math.h>
#include <emmintrin.h>
#include <immintrin.h>

#define DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE 32
#define DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_VOXEL_DISTANCE (DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE/2)
#define DTR_TERRAIN_RENDERER_MAX_UNDRAWN_SECTION_BY_RAY 8

typedef struct DTR_ColumnSection
{
    uint16_t height_start;
    uint16_t height_end;
}DTR_ColumnSection;

typedef struct DTR_TerrainRendererTaskContext
{
    const DTR_ParamTerrainRenderer* params;
	uint32_t draw_commands_offset;
    uint16_t index_ray_start;
    uint16_t index_ray_end;
}DTR_TerrainRendererTaskContext;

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
	DTR_DrawCommand* restrict draw_commands = draw_command_buffer + task_context_param->draw_commands_offset;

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

    const uint8_t camera_terrain_force_ray_vanished = camera->lod_force;
    // undrawn sections array
    DTR_ColumnSection undrawn_sections[DTR_TERRAIN_RENDERER_MAX_UNDRAWN_SECTION_BY_RAY];

    DTR_DrawCommand* p_current_draw_command = draw_commands;

    for (uint16_t i_ray = i_start_ray; i_ray <= i_end_ray; i_ray++)
    {
        DTR_DrawCommand* const p_ray_end_draw_command = p_current_draw_command + max_draw_commands_per_ray;
        const uint32_t ray_start_offset_in_zbuffer = i_ray * render_height;
        const uint32_t ray_start_offset_in_zbuffer_n2 = ray_start_offset_in_zbuffer >> 1; // divided by to for filling zbuffer by 32 bits packs

        // with a non-zero vanishing force for the terrain renderer, some rays are shorter than others, and so the non-painted zone of the ray is painted by the previous longer ray.
        // acts like a very simplified LOD mechanism => but it works !
        const int8_t current_ray_force_vanished = camera_terrain_force_ray_vanished == 0 ? 0 : (camera_terrain_force_ray_vanished - abs(((int16_t)(i_ray % (camera_terrain_force_ray_vanished * 2))) - camera_terrain_force_ray_vanished));
        const float current_ray_max_distance = camera->render_distance / (1 << current_ray_force_vanished);

        uint8_t nb_undrawn_sections = 1;
        undrawn_sections[0].height_start = 0;
        undrawn_sections[0].height_end = u_screen_height;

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

        // The prefetch frontier marches with a level-dependent step (2^level): coarser
        // mip levels far from the camera advance faster (the performance win). The
        // frontier level is bumped monotonically as the distance crosses each threshold.
        float prefetch_frontier_distance = ray_range_min_distance;
        int prefetch_frontier_level = 0;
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
            prefetched_voxel_column[i] = terrain_map->mip_columns[lvl] + xy_to_zorder_index(dtr_fast_pmod2p(rx >> lvl, heightmap_width_i >> lvl), dtr_fast_pmod2p(ry >> lvl, heightmap_height_i >> lvl));
            _mm_prefetch((const char*)(prefetched_voxel_column[i]), _MM_HINT_T0);
            prefetch_frontier_distance += (float)(1u << lvl);
        }

        uint32_t* restrict zbuffer32 = ((uint32_t*)zbuffer) + ray_start_offset_in_zbuffer_n2;

        float current_distance = ray_range_min_distance;
        uint16_t u_current_distance = 0;
        int step_index = 0;

        while (current_distance < ray_range_max_distance)
        {
            const int current_info_index = dtr_fast_pmod2p(step_index, DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE);
			const int column_voxel_data_to_prefetch = dtr_fast_pmod2p(step_index + DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_VOXEL_DISTANCE, DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE);
            const uint32_t index_start_voxel = prefetched_voxel_column[column_voxel_data_to_prefetch]->index_start_voxel;
            _mm_prefetch((const char*)(terrain_map->voxel_pool + index_start_voxel), _MM_HINT_T0);

            const DTR_TerrainVoxelColumn current_voxel_column = *prefetched_voxel_column[current_info_index];
            const float current_column_height_offset = current_voxel_column.height_offset;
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
            prefetched_voxel_column[current_info_index] = terrain_map->mip_columns[refill_lvl] + xy_to_zorder_index(dtr_fast_pmod2p(ray_x_i >> refill_lvl, heightmap_width_i >> refill_lvl), dtr_fast_pmod2p(ray_y_i >> refill_lvl, heightmap_height_i >> refill_lvl));
            _mm_prefetch((const char*)(prefetched_voxel_column[current_info_index]), _MM_HINT_T0);
            prefetch_frontier_distance += (float)(1u << refill_lvl);

            const DTR_TerrainVoxel* restrict p_column_voxel_start = terrain_map->voxel_pool + current_voxel_column.index_start_voxel;

            const uint32_t nb_voxels_in_column = current_voxel_column.nb_voxels;
            float accumulated_column_height = current_column_height_offset;

            const uint16_t zbuffer_distance = u_current_distance * zbuffer_16_unorm;
            const uint32_t zbuffer_distance_pack32 = (uint32_t)zbuffer_distance | ((uint32_t)zbuffer_distance << 16);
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
                            break;

                        DTR_DrawCommand cmd;
                        cmd.type = DTR_DCT_FILLED_RECT;
                        cmd.filled_rect.left = i_ray;
                        cmd.filled_rect.right = i_ray + 1;
                        cmd.filled_rect.bot = u_visible_start;
                        cmd.filled_rect.top = u_visible_end;
                        cmd.filled_rect.color = dtr_color_rgba8862_to_rgba8888(p_current_voxel->color);

                        if (is_new_voxel_opaque)
                        {
                            // Update the undrawn sections list. This is the crucial part.
                            const _Bool covers_bottom = visible_start <= p_current_undrawn_section->height_start;
                            const _Bool covers_top = visible_end >= p_current_undrawn_section->height_end;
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

                        // fill zbuffer section
                        const uint32_t u_visible_start_pack = u_visible_start >> 1;
                        const uint32_t u_visible_end_pack = u_visible_end >> 1;
                        for (uint32_t i_line = u_visible_start_pack; i_line <= u_visible_end_pack; ++i_line)
                        {
                            zbuffer32[i_line] = zbuffer_distance_pack32;
                        }
                        // if odd count
                        if (u_visible_end & 1)
                            zbuffer[u_visible_end - 1] = zbuffer_distance;


                        if (p_current_draw_command >= draw_commands + 2)
                        {
                            DTR_DrawCommand* const p_n_1 = p_current_draw_command - 1;
                            DTR_DrawCommand* const p_n_2 = p_current_draw_command - 2;
                            const _Bool same_color_as_n_1 = p_n_1->filled_rect.color.rgba == cmd.filled_rect.color.rgba;
                            const _Bool same_color_as_n_2 = p_n_2->filled_rect.color.rgba == cmd.filled_rect.color.rgba;

                            if (same_color_as_n_1)
                            {
                                if (p_n_1->filled_rect.top == cmd.filled_rect.bot)
                                {
                                    p_n_1->filled_rect.top = cmd.filled_rect.top;
                                    continue;
                                }
                                else if (p_n_1->filled_rect.bot == cmd.filled_rect.top)
                                {
                                    p_n_1->filled_rect.bot = cmd.filled_rect.bot;
                                    continue;
                                }
                            }
                            if (same_color_as_n_2)
                            {
                                if (p_n_2->filled_rect.top == cmd.filled_rect.bot)
                                {
                                    p_n_2->filled_rect.top = cmd.filled_rect.top;
                                    continue;
                                }
                                else if (p_n_2->filled_rect.bot == cmd.filled_rect.top)
                                {
                                    p_n_2->filled_rect.bot = cmd.filled_rect.bot;
                                    continue;
                                }
                            }
                        }
                        *p_current_draw_command = cmd;
                        ++p_current_draw_command;
                        // we hit the maximum number of draw commands for this ray ... you must stop
                        if (p_current_draw_command >= p_ray_end_draw_command)
                            goto lbl_end_ray;
                    }
                }
            }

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
    if (emitted_draw_commands < max_draw_commanbs_task)
    {
        p_current_draw_command->type = DTR_DCT_JUMP;
        p_current_draw_command->jump.value = max_draw_commanbs_task - emitted_draw_commands;
    }
    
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
		size_t nb_rays_in_task = task_context->index_ray_end - task_context->index_ray_start + 1;
        const DTR_Error status = dtr_graphical_context_claim_draw_commands(params->graphical_context, nb_rays_in_task*params->max_draw_commands_per_ray, &(task_context->draw_commands_offset));
        if(status != DTR_ESuccess)
        {
            continue;
		}
		task->context.address = task_context;
		task->priority = 0;
		task->task_function = __internal_dtr_terrain_renderer_task;
		task->task_finalizer = NULL;
    }

    const DTR_Job job = dtr_engine_execute_tasks(engine, render_terrain_tasks, terrain_renderer_worker_count, DTR_ETP_CurrentThreadAsWorker);
    uint32_t end_index;
    const DTR_Error status = dtr_graphical_context_claim_draw_commands(params->graphical_context, 1, &end_index);
    if (status != DTR_ESuccess)
    {
        return;
    }
    DTR_DrawCommand* draw_commands = dtr_graphical_context_get_draw_command_buffer(params->graphical_context);
    draw_commands[end_index].type = DTR_DCT_NOP;
    dtr_engine_wait_for_job(engine, job);
}