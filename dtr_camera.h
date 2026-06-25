#ifndef DTR_CAMERA_H
#define DTR_CAMERA_H

#include "dtr_color.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
* @brief Represents a camera in the 3D World.
*/
typedef struct DTR_Camera
{
    float x;
    float y;
    float z;
    float x_angle;
    float y_angle;
    float z_angle;
    float fov;
    float aspect_ratio;
    float fisheye_factor;
    float render_distance;
    float mipmap_aggressiveness;    // terrain mipmap LOD switching: 0 = mips off (always level 0),
                                    // 1 = switch level when a column texel projects narrower than one
                                    // screen column, >1 = divides the switch distances (switch sooner).
    uint8_t  lod_force;
}DTR_Camera;

#ifdef __cplusplus
}
#endif

#endif //DTR_CAMERA_H
