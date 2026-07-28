#include "dtr_billboard_sprite_renderer.h"
#include "dtr_camera.h"
#include "dtr_math.h"
#include "dtr.h"

void dtr_billboard_sprite_renderer(DTR_ParamBillboardSpritesRenderer* params)
{
	const DTR_Camera* camera = dtr_graphical_context_get_camera(params->graphical_context);
	uint16_t width_resolution;
	uint16_t height_resolution;
	dtr_graphical_context_get_render_resolution(params->graphical_context, &width_resolution, &height_resolution);
	// Même tangage recentré/symétrique que le terrain (cf. dtr_terrain_renderer.c), pour
	// que les sprites restent alignés verticalement avec le terrain quand on regarde haut/bas.
	const float screen_height_offseted = height_resolution * (0.5f - 0.3333f * camera->z_angle);
	const float aspect_ratio = (float)width_resolution / (float)height_resolution;
	const float scale_factor_height = (height_resolution / 2.0f) / (tanf(camera->fov / 2.0f) / aspect_ratio);

	// for each billboard sprite, we call its draw function
	for (uint32_t i_sprite = 0; i_sprite < params->nb_billboard_sprites; ++i_sprite)
	{
		const DTR_BillboardSprite* sprite = &(params->billboard_sprites[i_sprite]);
		if(sprite->custom_renderer != NULL)
		{
			const float dx = sprite->x - camera->x;
			const float dy = sprite->y - camera->y;
			const float dz = sprite->z - camera->z;

			const float y_angle_to_sprite = atan2f(dz, dx);
			const float y_rel_angle = remainderf(y_angle_to_sprite - camera->y_angle, 2.0f * M_PI);

			// if the sprite is behind the camera, we can skip it (doesnt use cosine for performance)
			if (y_rel_angle > M_PI_2 || y_rel_angle < -M_PI_2)
                continue;

			const float dist_xz = sqrtf(dx * dx + dz * dz); // horizontal distance from camera to sprite
			// if the sprite is too close or too far, we can skip it
			if (dist_xz < 0.1f || dist_xz > camera->render_distance)
				continue;

			// sprite x center relative on screen
			const float sprite_center_screen_x_relative = (y_rel_angle / camera->fov) * width_resolution;
			const float sprite_center_screen_x = (float)width_resolution / 2.0f + sprite_center_screen_x_relative;

			// Now we can calculate the top, bot, left, right screen coordinates of the sprite
			const float rdistance_xz = 1.0f / dist_xz;
			const float scale_factor_height_times_rdistance = scale_factor_height * rdistance_xz;
			const float height_offset = screen_height_offseted - scale_factor_height_times_rdistance * camera->y;

			const float sprite_screen_bot = height_offset + scale_factor_height_times_rdistance * (sprite->y - sprite->height/2.0f);
			const float sprite_screen_top = height_offset + scale_factor_height_times_rdistance * (sprite->y + sprite->height / 2.0f);
			const float sprite_screen_left = sprite_center_screen_x - (sprite->width * scale_factor_height_times_rdistance) / 2.0f;
			const float sprite_screen_right = sprite_center_screen_x + (sprite->width * scale_factor_height_times_rdistance) / 2.0f;

			// if the sprite is outside the screen, we can skip it
			if (sprite_screen_right < 0.0f || sprite_screen_left >= (float)width_resolution ||
				sprite_screen_bot > (float)height_resolution || sprite_screen_top < 0.0f)
				continue;

			const float x_angle_to_sprite = atanf(dy / dist_xz);
			const float x_rel_angle = x_angle_to_sprite - camera->x_angle;
			const float distance = sqrtf(dist_xz * dist_xz + dy * dy); 	// total distance from camera to sprite

			const float rvrse_diff_camera_y_angle_and_ray_angle_cos = 1.0f / cosf(x_rel_angle); // correction for fisheye effect
			const float radial_norm_compensation_factor = 1.0f + (1.0f - camera->fisheye_factor) * (rvrse_diff_camera_y_angle_and_ray_angle_cos - 1.0f);
			const float comp_distance = dist_xz * radial_norm_compensation_factor;
			// Quantize depth EXACTLY like the terrain zbuffer (dtr_terrain_renderer.c):
			// integer distance * integer (UINT16_MAX / render_distance). Using the float
			// ratio (16.38 vs the terrain's truncated 16) over-estimated sprite depth
			// proportionally to distance, so far from the camera a sprite in front of an
			// obstacle still read as farther and got occluded by it.
			const uint32_t zbuffer_16_unorm = (uint32_t)((uint16_t)((float)UINT16_MAX / camera->render_distance));
			const uint32_t sprite_zbuffer_value_u32 = (uint32_t)comp_distance * zbuffer_16_unorm;
			const uint16_t sprite_zbuffer_value = (uint16_t)(sprite_zbuffer_value_u32 > (uint32_t)UINT16_MAX ? (uint32_t)UINT16_MAX : sprite_zbuffer_value_u32);

			// Angle de vue directionnel : direction sprite -> caméra (monde) = y_angle_to_sprite + PI,
			// relatif au facing du sprite. BASÉ POSITION (n'inclut pas camera->y_angle) => la frame
			// choisie ne change pas quand le joueur tourne sur place, seulement quand il se déplace
			// autour du sprite (ou que le sprite tourne). Normalisé dans [0, 2π).
			const float TWO_PI = 2.0f * (float)M_PI;
			float view_angle_from_facing = y_angle_to_sprite + (float)M_PI - sprite->facing_angle;
			view_angle_from_facing -= TWO_PI * floorf(view_angle_from_facing / TWO_PI);

			DTR_ParamBillboardSpriteCustomRenderer sprite_params;
			sprite_params.graphical_context = params->graphical_context;
			sprite_params.billboard_sprite = sprite;
			sprite_params.sprite_info.screen_top = sprite_screen_top;
			sprite_params.sprite_info.screen_bot = sprite_screen_bot;
			sprite_params.sprite_info.screen_left = sprite_screen_left;
			sprite_params.sprite_info.screen_right = sprite_screen_right;
			sprite_params.sprite_info.y_angle_from_camera = y_rel_angle;
			sprite_params.sprite_info.x_angle_from_camera = x_rel_angle;
			sprite_params.sprite_info.distance_from_camera = distance;
			sprite_params.sprite_info.view_angle_from_facing = view_angle_from_facing;
			sprite_params.sprite_info.zbuffer_value = sprite_zbuffer_value;

			sprite->custom_renderer(&sprite_params);
		}
	}
}