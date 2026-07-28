#ifndef DTR_MATH_H
#define DTR_MATH_H

#define _USE_MATH_DEFINES
#include <math.h>
#include <stdint.h>
#include <immintrin.h>
#include "dtr_defines.h"

// positive fmodf
static inline float pfmodf(float x, float y)
{
    x = fmodf(x, y);
    if (x < 0.0f)
        x = y + x;
    if (x == y)
        x = nextafterf(x, 0.0f);
    return x;
}

// fast fmodf for X modulo power of 2 (IEEE-754 floating point representation)
static inline float fast_ieee754_fmodf2p(float x, float y)
{
    uint32_t x_i = *(uint32_t*)(&x);
    uint32_t y_i = *(uint32_t*)(&y);
    uint8_t x_e = (x_i >> 23) & 0x000000FF;
    uint8_t y_e = (y_i >> 23) & 0x000000FF;
    x_e -= 127; // removes exponent bias
    y_e -= 127; // removes exponent bias
    x_e -= y_e; // difference between exponents
    x_e = 23 - x_e; // how many bits must be removed from mantissa
    if (x_e >= 24) return x;
    x_i = (x_i >> x_e) << x_e;
    return x - *(float*)(&x_i);
}

// fast positive fmodf for X modulo power of 2 (IEEE-754 floating point representation)
static inline float fast_ieee754_pfmodf2p(float x, float y)
{
    x = fast_ieee754_fmodf2p(x, y);
    if (x < 0.0f)
        x = y + x;
    if (x == y)
        x = nextafterf(x, 0.0f);
    return x;
}

// fast integer modulo with power of 2
static inline uint32_t dtr_fast_pmod2p(uint32_t n, uint32_t m)
{
    return n & (m - 1);
}

/**
* @brief Conversion of a [0, 2^23] float to a u32 without using conversion instruction.
*/
static inline uint32_t dtr_fast_pf_to_u32(float f)
{ 
    f += (float)(1 << 23);
    return (*(uint32_t*)(&f) ) - 0x4B000000;
}

static inline float dtr_fast_fminf(float a, float b)
{
	return (a < b) ? a : b;
}

static inline float dtr_fast_fmaxf(float a, float b)
{
    return (a > b) ? a : b;
}

static inline float dtr_fast_fclampf(float v, float min, float max)
{
    v = (v > min) ? v : min;
    v = (v < max) ? v : max;
    return v;
}

/**
* @brief Custom 16 bits float with 1 sign bit, 7 exponent bits and 8 mantissa bits (1S7E8M).
* Created from a truncation of a standard 32 bits float.
*/
typedef uint16_t dtr_float16_t;

static inline dtr_float16_t float32_to_dtr_float16(float f)
{
    return (dtr_float16_t)((*(uint32_t*)&f) >> 16);
}

static inline float dtr_float16_to_float32(dtr_float16_t t)
{
    uint32_t u = ((uint32_t)t) << 16;
    return *(float*)&u;
}

/**
* @brief Custom 16 bits unsigned float with 0 sign bit, 7 exponent bits and 9 mantissa bits (0S7E9M).
* 
* @note This type can only represent positive float values.
*/
typedef uint16_t dtr_ufloat16_t;

static inline dtr_ufloat16_t float32_to_dtr_ufloat16(float f)
{
	return (dtr_ufloat16_t)((*(uint32_t*)&f) >> 15);
}

static inline float dtr_ufloat16_to_float32(dtr_ufloat16_t t)
{
    uint32_t u = ((uint32_t)t) << 15;
	return *(float*)&u;
}

__forceinline uint32_t xy_to_zorder_index_scalar(uint32_t x, uint32_t y)
{
    x &= 0x0000ffff;
    x = (x | (x << 8)) & 0x00FF00FF;
    x = (x | (x << 4)) & 0x0F0F0F0F;
    x = (x | (x << 2)) & 0x33333333;
    x = (x | (x << 1)) & 0x55555555;

    y &= 0x0000ffff;
    y = (y | (y << 8)) & 0x00FF00FF;
    y = (y | (y << 4)) & 0x0F0F0F0F;
    y = (y | (y << 2)) & 0x33333333;
    y = (y | (y << 1)) & 0x55555555;

    return (y << 1) | x;
}

__forceinline uint32_t xy_to_zorder_index_bmi2(uint32_t x, uint32_t y)
{
    return _pdep_u32(x, 0x55555555) | _pdep_u32(y, 0xAAAAAAAA);
}

#if HAS_BMI2
#define xy_to_zorder_index(x, y) xy_to_zorder_index_bmi2(x ,y)
#else
#define xy_to_zorder_index(x, y) xy_to_zorder_index_scalar(x ,y)
#endif


#endif // DTR_MATH_H