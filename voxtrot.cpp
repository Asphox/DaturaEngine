#include "voxtrot.hpp"
#include "dtr_math.h"
#include <emmintrin.h>
#include <immintrin.h>


constexpr uint32_t PREFETCH_DISTANCE = 16;
constexpr uint32_t MAX_UNDRAWN_SECTION_BY_RAY = 8;

struct stColumnSection
{
    float height_start;
	float height_end;
};
/*
void _4dof_render_variable_norm_equidistant_raycasting_roof_prefetchN_internalUpdateSection(const VXTR_Camera& camera, const CRenderMap& render_map, CColDrawCommands& draw_commands, const std::vector<DTR_TerrainVoxelBatch>& pool_batch)
{
    const float screen_height = static_cast<float>(camera.terrain.nb_lines);
    const float heightmap_width = render_map.m_width;
    const float heightmap_height = render_map.m_height;
    const uint32_t heightmap_width_i = heightmap_width;
    const uint32_t heightmap_height_i = heightmap_height;
    const float pos_x = pfmodf(camera.x, heightmap_width);
    const float pos_z = pfmodf(camera.z, heightmap_height);
    const uint32_t pos_x_i = pos_x;
    const uint32_t pos_z_i = pos_z;
    const float camera_y = std::max(trunc16_float32_t_to_float32(render_map.get_first_voxel_batch_at(pos_x_i, pos_z_i).voxels[0].height_end) + 20.0f, camera.y);
    const float camera_angle_step = camera.fov / (float)(camera.terrain.nb_columns);
    const float camera_fov_half = camera.fov / 2.0f;
    const float scale_factor_height = 1.0f / atanf(camera.fov) * screen_height / 2.54f;
    const float offset_z_angle_simulate = 300.f * camera.z_angle;
    const float screen_height_offseted = screen_height - offset_z_angle_simulate;
    const float camera_y_angle_cos = cosf(camera.y_angle);
    const float camera_y_angle_sin = sinf(camera.y_angle);

    // x angle can't be represented as a real rotation because we render terrain in columns
    // so we calculate a Y-screen offset to apply on each column based on the x-angle
    // => we want an offset of :
    //  45°     : half the render-height to the bottom on the first column and half the render-height to the top on the last column
    //  -45°    : half the render-height to the top on the first column and half the render-height to the bottom on the last column
    // 0°       : none
    // in short => offset on the first column is -nb_lines*tan(x_angle)/2, offset on the last column is nb_lines*tan(x_angle)/2
    // and so increment for each line is (nb_lines*tan(x_angle)/2 - (-nb_lines*tan(x_angle)/2))/nb_columns => nb_lines*tan(x_angle)/nb_columns
    const float x_angle_yscreen_offset_first_column = -camera.terrain.nb_lines * tanf(camera.x_angle) / 2.0f;
    const float x_angle_yscreen_offset_increment_column = camera.terrain.nb_lines * tanf(camera.x_angle) / camera.terrain.nb_columns;

    const float camera_z_angle_cos = cosf(camera.x_angle);
    const float r_camera_render_distance = 1.0f / camera.render_distance;
    const uint8_t camera_terrain_force_ray_vanished = camera.terrain.lod_force;
    std::vector< VXTR_DrawCommand > draw_commands_for_transparent_voxel;    // transparent voxels must be render at the end
    draw_commands_for_transparent_voxel.reserve(256);
    stColumnSection undrawn_sections[MAX_UNDRAWN_SECTION_BY_RAY] = {}; // aligned with cache line

    for (std::size_t i_line = 0; i_line < camera.terrain.nb_columns; i_line++)
    {
        std::size_t idx_current_draw_command = 0;

        // with a non-zero vanishing force for the terrain renderer, some rays are shorter than others, and so the non-painted zone of the ray is painted by the previous longer ray.
        // acts like a very simplified LOD mechanism => but it works !
        const int8_t current_ray_force_vanished = camera_terrain_force_ray_vanished == 0 ? 0 : (camera_terrain_force_ray_vanished - abs(((int16_t)(i_line % (camera_terrain_force_ray_vanished * 2))) - camera_terrain_force_ray_vanished));
        const float current_ray_max_distance = camera.render_distance / (1 << current_ray_force_vanished);

        uint8_t nb_undrawn_sections = 1;
		undrawn_sections[0].height_start = 0.f;
		undrawn_sections[0].height_end = screen_height;

        draw_commands_for_transparent_voxel.clear();

        const float x_angle_column_y_screen_offset = x_angle_yscreen_offset_first_column + i_line * x_angle_yscreen_offset_increment_column;

        const float current_ray_angle = camera.y_angle - camera_fov_half + camera_angle_step * i_line;
        const float current_ray_cos = cosf(current_ray_angle);
        const float current_ray_sin = sinf(current_ray_angle);
        const float rvrse_diff_camera_y_angle_and_ray_angle_cos = 1.0f / (camera_y_angle_cos * current_ray_cos + camera_y_angle_sin * current_ray_sin);
        // F in : D = R(1+C(f-1)) => D = R*F   F = 1+C(f-1)
        const float radial_norm_compensation_factor = 1.0f + (1.0f - camera.fisheye_factor) * (rvrse_diff_camera_y_angle_and_ray_angle_cos - 1.0f);
        float current_highest_point_on_screen = 0.f;
        float step = 1.0f;
        struct st_prefetched_info
        {
            float distance;
            float compensed_distance;
            float ray_x;
            float ray_y;
            uint32_t ray_x_i;
            uint32_t ray_y_i;
            DTR_TerrainVoxelBatch_index voxel_batch_index;
        };
        // Setup initial prefetches before the main loop starts (PREFETCH_DISTANCE steps ahead)
        static_assert(PREFETCH_DISTANCE != 0 && (PREFETCH_DISTANCE & (PREFETCH_DISTANCE - 1)) == 0, "PREFETCH_DISTANCE must be a power of two");
        alignas(64) st_prefetched_info prefetched_info[PREFETCH_DISTANCE] = {};
        for (int i = 0; i < PREFETCH_DISTANCE; ++i)
        {
            prefetched_info[i].distance = 1.0f + i * step;
            prefetched_info[i].compensed_distance = prefetched_info[i].distance * radial_norm_compensation_factor;
            prefetched_info[i].ray_x = camera.x + prefetched_info[i].compensed_distance * current_ray_cos;
            prefetched_info[i].ray_y = camera.z + prefetched_info[i].compensed_distance * current_ray_sin;
            prefetched_info[i].ray_x_i = fast_pmod2p(prefetched_info[i].ray_x, heightmap_width_i);
            prefetched_info[i].ray_y_i = fast_pmod2p(prefetched_info[i].ray_y, heightmap_height_i);
            prefetched_info[i].voxel_batch_index = render_map.get_first_voxel_batch_index_at(prefetched_info[i].ray_x_i, prefetched_info[i].ray_y_i);
            _mm_prefetch((const char*)&pool_batch[prefetched_info[i].voxel_batch_index], _MM_HINT_T0);
        }

        float current_distance = 1.f;
        int step_index = 0;

        while (current_distance < current_ray_max_distance)
        {
            const int current_info_index = fast_pmod2p(step_index, PREFETCH_DISTANCE);
            DTR_TerrainVoxelBatch_index current_voxel_batch_index = prefetched_info[current_info_index].voxel_batch_index;
            current_distance = prefetched_info[current_info_index].distance;

            const float rdistance = 1.0f / current_distance;
            const float scale_factor_height_times_rdistance = scale_factor_height * rdistance;
            const float height_offset = screen_height_offseted - scale_factor_height_times_rdistance * camera_y;

            const DTR_TerrainVoxelBatch* p_current_voxel_batch = nullptr;
            bool current_voxel_batch_has_next = false;
            // for each batch ...
            do
            {
                p_current_voxel_batch = &pool_batch[current_voxel_batch_index];
                current_voxel_batch_has_next = p_current_voxel_batch->has_next;
                const uint8_t nb_voxels_in_batch = p_current_voxel_batch->nb_voxels;
                // for each voxel in the current batch
                for (std::size_t i_voxel = 0; i_voxel < nb_voxels_in_batch; i_voxel++)
                {
                    const auto& current_voxel = p_current_voxel_batch->voxels[i_voxel];
					const float current_voxel_height_start = trunc16_float32_t_to_float32(current_voxel.height_start);
					const float current_voxel_height_end = trunc16_float32_t_to_float32(current_voxel.height_end);
                    float current_voxel_screen_height_start = height_offset + scale_factor_height_times_rdistance * current_voxel_height_start + x_angle_column_y_screen_offset;
                    float current_voxel_screen_height_end = height_offset + scale_factor_height_times_rdistance * current_voxel_height_end + x_angle_column_y_screen_offset;
                    if (current_voxel_screen_height_end > 0.0f && current_voxel_screen_height_start < screen_height)
                    {
                        // We must determine which sections of the voxel are visible, and add a draw command for each visible section.
                        current_voxel_screen_height_start = std::max(current_voxel_screen_height_start, 0.f);
                        current_voxel_screen_height_end = std::min(current_voxel_screen_height_end, screen_height);
                        const bool is_new_voxel_opaque = current_voxel.color.a == 255;

                        // Determines what sections of the voxel can be drawn (common with undrawn sections) and creates a draw command for each visisble section
                        // Then updates the undrawn sections array (only if voxel is opaque)
                        for (std::size_t i_undrawn_section = 0; i_undrawn_section < nb_undrawn_sections; i_undrawn_section++)
                        {
                            stColumnSection& current_undrawn_section = undrawn_sections[i_undrawn_section];
                            const float visible_start = std::max(current_voxel_screen_height_start, current_undrawn_section.height_start);
                            const float visible_end = std::min(current_voxel_screen_height_end, current_undrawn_section.height_end);
                            if (visible_start < visible_end)
                            {
                                VXTR_DrawCommand cmd;
                                cmd.type = VXTR_DrawCommand::FILLED_RECT;
                                cmd.filled_rect.left = i_line;
                                cmd.filled_rect.right = i_line+1;
                                cmd.filled_rect.bot = visible_start;
                                cmd.filled_rect.top = visible_end;
                                cmd.filled_rect.color = current_voxel.color;
                                if (cmd.filled_rect.top == cmd.filled_rect.bot)
                                    break;

                                if (is_new_voxel_opaque)
                                {
                                    // Update the undrawn sections list. This is the crucial part.
                                    const bool covers_bottom = visible_start <= current_undrawn_section.height_start;
                                    const bool covers_top = visible_end >= current_undrawn_section.height_end;
                                    if (covers_bottom && covers_top) // Case A: The voxel completely covers the section.
                                    {
                                        const size_t elements_to_move = (nb_undrawn_sections - 1) - i_undrawn_section;
                                        if (elements_to_move > 0)
                                            memmove(&undrawn_sections[i_undrawn_section], &undrawn_sections[i_undrawn_section + 1], elements_to_move * sizeof(stColumnSection));
                                        nb_undrawn_sections--;
                                    }
                                    else if (covers_bottom)
                                    {
                                        current_undrawn_section.height_start = visible_end;
                                    }
                                    else if(covers_top)
                                    {
                                        current_undrawn_section.height_end = visible_start;
                                    }
                                    //The voxel is in the middle, splitting the section in two.
                                    else
                                    {
                                        if (nb_undrawn_sections < MAX_UNDRAWN_SECTION_BY_RAY)
                                        {
                                            // Add a new section for the part *above* the voxel.
                                            undrawn_sections[nb_undrawn_sections].height_start = visible_end;
                                            undrawn_sections[nb_undrawn_sections].height_end = current_undrawn_section.height_end;
                                            nb_undrawn_sections++;
                                        }
                                        // Then, modify the current section to be the part *below* the voxel.
                                        current_undrawn_section.height_end = visible_start;
                                    }
                                }
                                if (idx_current_draw_command > 1)
                                {
                                    const bool same_color_as_n_1 = draw_commands.commands[i_line][idx_current_draw_command - 1].filled_rect.color.rgba == cmd.filled_rect.color.rgba;
                                    const bool same_color_as_n_2 = draw_commands.commands[i_line][idx_current_draw_command - 2].filled_rect.color.rgba == cmd.filled_rect.color.rgba;

                                    if (same_color_as_n_1)
                                    {
                                        if (draw_commands.commands[i_line][idx_current_draw_command - 1].filled_rect.top == cmd.filled_rect.bot)
                                        {
                                            draw_commands.commands[i_line][idx_current_draw_command - 1].filled_rect.top = cmd.filled_rect.top;
                                            continue;
                                        }
                                        else if (draw_commands.commands[i_line][idx_current_draw_command - 1].filled_rect.bot == cmd.filled_rect.top)
                                        {
                                            draw_commands.commands[i_line][idx_current_draw_command - 1].filled_rect.bot = cmd.filled_rect.bot;
                                            continue;
                                        }
                                    }
                                    if (same_color_as_n_2)
                                    {
                                        if (draw_commands.commands[i_line][idx_current_draw_command - 2].filled_rect.top == cmd.filled_rect.bot)
                                        {
                                            draw_commands.commands[i_line][idx_current_draw_command - 2].filled_rect.top = cmd.filled_rect.top;
                                            continue;
                                        }
                                        else if (draw_commands.commands[i_line][idx_current_draw_command - 2].filled_rect.bot == cmd.filled_rect.top)
                                        {
                                            draw_commands.commands[i_line][idx_current_draw_command - 2].filled_rect.bot = cmd.filled_rect.bot;
                                            continue;
                                        }
                                    }
                                }
                                draw_commands.commands[i_line][idx_current_draw_command] = cmd;
                                ++idx_current_draw_command;
                            }
                        }
                    }
                }
                ++current_voxel_batch_index;
            } while (current_voxel_batch_has_next);

            // if the column is fully drawn (no more undrawn section) => we can step out
            if (nb_undrawn_sections == 0)
                break;

            // OPTIMISATION : inline la fonction get_first_voxel_batch_index_at si possible, ou la marquer comme 'inline' dans son header
            const int future_info_index = fast_pmod2p(step_index + PREFETCH_DISTANCE, PREFETCH_DISTANCE);
            st_prefetched_info& future_info = prefetched_info[future_info_index];

            future_info.distance = 1.0f + (step_index + PREFETCH_DISTANCE) * step;
            future_info.compensed_distance = future_info.distance * radial_norm_compensation_factor;
            future_info.ray_x = camera.x + future_info.compensed_distance * current_ray_cos;
            future_info.ray_y = camera.z + future_info.compensed_distance * current_ray_sin;
            future_info.ray_x_i = fast_pmod2p(future_info.ray_x, heightmap_width_i);
            future_info.ray_y_i = fast_pmod2p(future_info.ray_y, heightmap_height_i);
            future_info.voxel_batch_index = render_map.get_first_voxel_batch_index_at(future_info.ray_x_i, future_info.ray_y_i);

            _mm_prefetch((const char*)&pool_batch[future_info.voxel_batch_index], _MM_HINT_T0);

            ++step_index;
        }

        // appends transparent voxels
        //for (const VXTR_DrawCommand& draw_command_transparent_voxel : draw_commands_for_transparent_voxel)
        //{
        //    draw_commands.commands[i_line][ctx_ray.current_draw_command_idx] = draw_command_transparent_voxel;
        //    ++ctx_ray.current_draw_command_idx;
        //}
        draw_commands.commands[i_line][idx_current_draw_command].type = VXTR_DrawCommand::END;
    }
}
*/