#ifndef DTR_BILLBOARD_SPRITE_RENDERER_H
#define DTR_BILLBOARD_SPRITE_RENDERER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif __cplusplus

typedef struct DTR_Camera DTR_Camera;
typedef struct DTR_Engine DTR_Engine;
typedef struct DTR_DrawCommand DTR_DrawCommand;
typedef struct DTR_ParamBillboardSpriteCustomRenderer DTR_ParamBillboardSpriteCustomRenderer;
typedef struct DTR_GraphicalContext DTR_GraphicalContext;

/**
* @brief Represents a billboard sprite in the 3D World.
* 
* Billboard sprites are 2D images that always face the camera, commonly used for effects like particles, foliage, and distant objects.
* They are defined by their position in 3D space, size, and a custom rendering function.
* 
* @note xyz defines the position of the center of the billboard sprite in the 3D world.
*/
typedef struct DTR_BillboardSprite
{
	float               x;
	float               y;
	float               z;
	float				width;
	float				height;

	void(*custom_renderer)(DTR_ParamBillboardSpriteCustomRenderer* params);
	void*				data;

	float				facing_angle;	// yaw monde vers lequel le sprite "regarde" (radians), pour les sprites directionnels
}DTR_BillboardSprite;

typedef struct DTR_ParamBillboardSpriteCustomRenderer
{
	DTR_GraphicalContext* graphical_context;
	const DTR_BillboardSprite* billboard_sprite;
	struct
	{
		float 					screen_top;
		float 					screen_bot;
		float 					screen_left;
		float 					screen_right;
		float 					y_angle_from_camera;
		float 					x_angle_from_camera;
		float 					distance_from_camera;
		float					view_angle_from_facing;	// angle de vue relatif au facing du sprite, basé position, normalisé [0,2π) ; pour choisir la frame directionnelle
		uint16_t				zbuffer_value;
	}sprite_info;

}DTR_ParamBillboardSpriteCustomRenderer;

typedef struct DTR_ParamBillboardSpritesRenderer
{
	DTR_GraphicalContext*			graphical_context;
	const DTR_BillboardSprite*		billboard_sprites;
	uint32_t						nb_billboard_sprites;
}DTR_ParamBillboardSpritesRenderer;

void dtr_billboard_sprite_renderer(DTR_ParamBillboardSpritesRenderer* params);

#ifdef __cplusplus
}
#endif __cplusplus

#endif // DTR_BILLBOARD_SPRITE_RENDERER_Ha
