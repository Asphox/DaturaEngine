#ifndef DTR_EVENT_H
#define DTR_EVENT_H

// Backend-agnostic input/window events.
//
// These types are the engine's own vocabulary for window/input events: the
// application (main.cpp) receives them through the DTR_AppCallbacks::on_event
// callback (see dtr_backend.h) and never touches a backend-specific type
// (sokol, SDL, ...). Each render backend is responsible for translating its
// native events into these.
//
// NOTE on key codes: DTR_KeyCode values are DELIBERATELY equal to the standard
// GLFW / USB-HID-derived layout that sokol_app also uses (SAPP_KEYCODE_*), so
// the built-in sokol backend translates with a plain cast. A non-sokol backend
// MUST map its native key codes onto these canonical values.

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum DTR_EventType
{
    DTR_EVT_INVALID = 0,
    DTR_EVT_KEY_DOWN,
    DTR_EVT_KEY_UP,
    DTR_EVT_CHAR,           // Unicode text input (char_code)
    DTR_EVT_MOUSE_DOWN,
    DTR_EVT_MOUSE_UP,
    DTR_EVT_MOUSE_MOVE,
    DTR_EVT_MOUSE_SCROLL,
    DTR_EVT_RESIZED,        // window resized (window_width/height)
    DTR_EVT_FOCUS,
    DTR_EVT_UNFOCUS,
    DTR_EVT_QUIT_REQUESTED,
} DTR_EventType;

// Mouse buttons (values match the sokol/standard layout).
typedef enum DTR_MouseButton
{
    DTR_MBTN_INVALID = -1,
    DTR_MBTN_LEFT    = 0,
    DTR_MBTN_RIGHT   = 1,
    DTR_MBTN_MIDDLE  = 2,
} DTR_MouseButton;

// Modifier bitmask (values match the sokol/standard layout).
enum
{
    DTR_MOD_SHIFT = (1 << 0),
    DTR_MOD_CTRL  = (1 << 1),
    DTR_MOD_ALT   = (1 << 2),
    DTR_MOD_SUPER = (1 << 3),
};

// Canonical key codes. Values == GLFW / SAPP_KEYCODE_* so the sokol backend can
// cast. Printable keys use their ASCII code; the rest follow the GLFW layout.
typedef enum DTR_KeyCode
{
    DTR_KEY_INVALID       = 0,
    DTR_KEY_SPACE         = 32,
    DTR_KEY_APOSTROPHE    = 39,   // '
    DTR_KEY_COMMA         = 44,   // ,
    DTR_KEY_MINUS         = 45,   // -
    DTR_KEY_PERIOD        = 46,   // .
    DTR_KEY_SLASH         = 47,   // /
    DTR_KEY_0             = 48,
    DTR_KEY_1             = 49,
    DTR_KEY_2             = 50,
    DTR_KEY_3             = 51,
    DTR_KEY_4             = 52,
    DTR_KEY_5             = 53,
    DTR_KEY_6             = 54,
    DTR_KEY_7             = 55,
    DTR_KEY_8             = 56,
    DTR_KEY_9             = 57,
    DTR_KEY_SEMICOLON     = 59,   // ;
    DTR_KEY_EQUAL         = 61,   // =
    DTR_KEY_A             = 65,
    DTR_KEY_B             = 66,
    DTR_KEY_C             = 67,
    DTR_KEY_D             = 68,
    DTR_KEY_E             = 69,
    DTR_KEY_F             = 70,
    DTR_KEY_G             = 71,
    DTR_KEY_H             = 72,
    DTR_KEY_I             = 73,
    DTR_KEY_J             = 74,
    DTR_KEY_K             = 75,
    DTR_KEY_L             = 76,
    DTR_KEY_M             = 77,
    DTR_KEY_N             = 78,
    DTR_KEY_O             = 79,
    DTR_KEY_P             = 80,
    DTR_KEY_Q             = 81,
    DTR_KEY_R             = 82,
    DTR_KEY_S             = 83,
    DTR_KEY_T             = 84,
    DTR_KEY_U             = 85,
    DTR_KEY_V             = 86,
    DTR_KEY_W             = 87,
    DTR_KEY_X             = 88,
    DTR_KEY_Y             = 89,
    DTR_KEY_Z             = 90,
    DTR_KEY_LEFT_BRACKET  = 91,   // [
    DTR_KEY_BACKSLASH     = 92,   // backslash
    DTR_KEY_RIGHT_BRACKET = 93,   // ]
    DTR_KEY_GRAVE_ACCENT  = 96,   // `
    DTR_KEY_WORLD_1       = 161,
    DTR_KEY_WORLD_2       = 162,
    DTR_KEY_ESCAPE        = 256,
    DTR_KEY_ENTER         = 257,
    DTR_KEY_TAB           = 258,
    DTR_KEY_BACKSPACE     = 259,
    DTR_KEY_INSERT        = 260,
    DTR_KEY_DELETE        = 261,
    DTR_KEY_RIGHT         = 262,
    DTR_KEY_LEFT          = 263,
    DTR_KEY_DOWN          = 264,
    DTR_KEY_UP            = 265,
    DTR_KEY_PAGE_UP       = 266,
    DTR_KEY_PAGE_DOWN     = 267,
    DTR_KEY_HOME          = 268,
    DTR_KEY_END           = 269,
    DTR_KEY_CAPS_LOCK     = 280,
    DTR_KEY_SCROLL_LOCK   = 281,
    DTR_KEY_NUM_LOCK      = 282,
    DTR_KEY_PRINT_SCREEN  = 283,
    DTR_KEY_PAUSE         = 284,
    DTR_KEY_F1            = 290,
    DTR_KEY_F2            = 291,
    DTR_KEY_F3            = 292,
    DTR_KEY_F4            = 293,
    DTR_KEY_F5            = 294,
    DTR_KEY_F6            = 295,
    DTR_KEY_F7            = 296,
    DTR_KEY_F8            = 297,
    DTR_KEY_F9            = 298,
    DTR_KEY_F10           = 299,
    DTR_KEY_F11           = 300,
    DTR_KEY_F12           = 301,
    DTR_KEY_KP_0          = 320,
    DTR_KEY_KP_1          = 321,
    DTR_KEY_KP_2          = 322,
    DTR_KEY_KP_3          = 323,
    DTR_KEY_KP_4          = 324,
    DTR_KEY_KP_5          = 325,
    DTR_KEY_KP_6          = 326,
    DTR_KEY_KP_7          = 327,
    DTR_KEY_KP_8          = 328,
    DTR_KEY_KP_9          = 329,
    DTR_KEY_KP_DECIMAL    = 330,
    DTR_KEY_KP_DIVIDE     = 331,
    DTR_KEY_KP_MULTIPLY   = 332,
    DTR_KEY_KP_SUBTRACT   = 333,
    DTR_KEY_KP_ADD        = 334,
    DTR_KEY_KP_ENTER      = 335,
    DTR_KEY_KP_EQUAL      = 336,
    DTR_KEY_LEFT_SHIFT    = 340,
    DTR_KEY_LEFT_CONTROL  = 341,
    DTR_KEY_LEFT_ALT      = 342,
    DTR_KEY_LEFT_SUPER    = 343,
    DTR_KEY_RIGHT_SHIFT   = 344,
    DTR_KEY_RIGHT_CONTROL = 345,
    DTR_KEY_RIGHT_ALT     = 346,
    DTR_KEY_RIGHT_SUPER   = 347,
    DTR_KEY_MENU          = 348,
    DTR_KEY_MAX           = 512,   // key-state arrays can be sized to this
} DTR_KeyCode;

// A single window/input event, translated by the active render backend.
typedef struct DTR_Event
{
    DTR_EventType   type;
    DTR_KeyCode     key_code;       // KEY_DOWN / KEY_UP
    uint32_t        char_code;      // CHAR (Unicode code point)
    int             key_repeat;     // bool: auto-repeat KEY_DOWN
    uint32_t        modifiers;      // DTR_MOD_* bitmask
    DTR_MouseButton mouse_button;   // MOUSE_DOWN / MOUSE_UP
    float           mouse_x, mouse_y;   // window-space cursor position
    float           mouse_dx, mouse_dy; // relative motion (mouse-look)
    float           scroll_x, scroll_y; // MOUSE_SCROLL
    int             window_width;   // RESIZED
    int             window_height;  // RESIZED
} DTR_Event;

#ifdef __cplusplus
}
#endif

#endif // DTR_EVENT_H
