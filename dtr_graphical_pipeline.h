#ifndef DTR_GRAPHICAL_PIPELINE_H
#define DTR_GRAPHICAL_PIPELINE_H

#ifdef __cplusplus
extern "C" {
#endif

struct DTR_ParamTerrainRenderer;
struct DTR_ParamBillboardSpritesRenderer;

typedef struct DTR_GraphicalPipeline
{
	void(*frame_started)();
	void(*terrain_renderer)(DTR_ParamTerrainRenderer* params);
	void(*billboard_sprite_renderer)(DTR_ParamBillboardSpritesRenderer* params);
	void(*frame_ended)();
}DTR_GraphicalPipeline;

#ifdef __cplusplus
}
#endif

#endif // DTR_GRAPHICAL_PIPELINE_H
