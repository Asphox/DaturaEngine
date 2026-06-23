// Colors
#ifndef DTR_COLOR_H
#define DTR_COLOR_H

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/**
* @brief RGBA8888 color.
*/
typedef struct
{
    union
    {
        struct
        {
            uint8_t r;
            uint8_t g;
            uint8_t b;
            uint8_t a;
        };
        uint32_t rgba;
    };

}DTR_ColorRGBA8888;


typedef struct
{
    union
    {
        struct
        {
            uint8_t r;
            uint8_t g;
            uint8_t b : 6;
            uint8_t a : 2;
        };
        uint8_t rgba[3];
    };
}DTR_ColorRGBA8862;

typedef struct
{
    uint8_t color_code;
}DTR_Color8;

/**
* @brief Converts a DTR_ColorRGBA8862 to DTR_ColorRGBA8888.
*/
inline DTR_ColorRGBA8888 dtr_color_rgba8862_to_rgba8888(DTR_ColorRGBA8862 color_8862)
{
    DTR_ColorRGBA8888 color_8888;
    color_8888.r = color_8862.r;
    color_8888.g = color_8862.g;
    color_8888.b = (color_8862.b << 2) | (color_8862.b >> 4);
	color_8888.a = (color_8862.a << 6) | (color_8862.a << 4) | (color_8862.a << 2) | (color_8862.a);
	return color_8888;
}

/**
* @brief Converts a DTR_ColorRGBA8888 to DTR_ColorRGBA8862.
*/
inline DTR_ColorRGBA8862 dtr_color_rgba8888_to_rgba8862(DTR_ColorRGBA8888 color_8888)
{
    DTR_ColorRGBA8862 color_8862;
	color_8862.r = color_8888.r;
    color_8862.g = color_8888.g;
	color_8862.b = color_8888.b >> 2;
	color_8862.a = color_8888.a >> 6;
	return color_8862;
}


#ifdef __cplusplus
}
#endif

#endif // DTR_COLOR_H
