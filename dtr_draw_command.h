#ifndef DTR_DRAW_COMMAND_H
#define DTR_DRAW_COMMAND_H

#ifdef __cplusplus
extern "C" {
#endif 

#include <stdint.h>
#include "dtr_color.h"

enum DTR_DrawCommandEType
{
    DTR_DCT_NOP = 0,                // Does nothing
    DTR_DCT_FILLED_RECT = 1,        // Draws a filled rectangle
    DTR_DCT_JUMP = 2,               // Jumps to the next draw command
    DTR_DCT_END = UINT8_MAX,        // Ends the current draw batch
};
typedef struct DTR_DrawCommand
{
    union
    {
        struct
        {
            uint8_t unused;
        }nop;

        struct
        {
            DTR_ColorRGBA8888   color;
            int16_t             top;
            int16_t             bot;
            int16_t             left;
            int16_t             right;
        }filled_rect;

        struct
        {
            int32_t value;
        }jump;

        struct
        {
            uint8_t unused;
        }end;
    };
    uint8_t type;
}DTR_DrawCommand;

#ifdef __cplusplus
}
#endif

#endif // DTR_DRAW_COMMAND_H
