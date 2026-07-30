#pragma once

#include "dtr_math.h"
#include <float.h>
#include <vector>
#include <algorithm>   // std::clamp (auparavant tire transitivement de SFML/Graphics.hpp)
#include "voxtrot.h"
#include "dtr.h"

constexpr int WIDTH = 1920;
constexpr int HEIGHT = 1080;

# ifndef M_PI
#   define M_PI                 3.14159265358979323846
# endif
# define CACHE_LINE_SIZE_BYTE   64

namespace vxtr
{
    class ColorRGBA8888 : public DTR_ColorRGBA8888
    {
    public:

        inline ColorRGBA8888 interpolate_multi(const DTR_ColorRGBA8888& target, float force, float k_constant, float k_linear, float k_quadratic) const
        {
            float fog_factor = k_constant + k_linear * force + k_quadratic * (force * force);
            fog_factor = std::clamp(fog_factor, 0.0f, 1.0f);

            ColorRGBA8888 color = *this;
            color.r += fog_factor * (target.r - r);
            color.g += fog_factor * (target.g - g);
            color.b += fog_factor * (target.b - b);
            //color.a += fog_factor * (target.a - a);
            return color;
        }

        inline ColorRGBA8888 interpolate_linear(const DTR_ColorRGBA8888& target, float force) const
        {
            ColorRGBA8888 color = *this;
            color.r += force * (target.r - r);
            color.g += force * (target.g - g);
            color.b += force * (target.b - b);
            //color.a += force * (target.a - a);
            return color;
        }

        inline ColorRGBA8888 interpolate_quadratic(const DTR_ColorRGBA8888& target, float force) const
        {
            ColorRGBA8888 color = *this;
            force *= force;
            color.r += force * (target.r - r);
            color.g += force * (target.g - g);
            color.b += force * (target.b - b);
            //color.a += force * (target.a - a);
            return color;
        }

        inline bool operator==(const ColorRGBA8888& c) const
        {
            return r == c.r && g == c.g && b == c.b;
        }

    };
}

struct stRenderMap
{
    uint32_t            m_width;
    uint32_t            m_height;
};

class CRenderMap : public stRenderMap
{
public:

    CRenderMap(uint32_t width, uint32_t height, std::vector<DTR_TerrainVoxel>& pool_voxel) : m_columns(width*height) , m_pool_batch(pool_voxel)
    {

        m_width = width;
        m_height = height;
        for (int i = 0; i < m_width*height; i++)
        {
            m_columns[i].index_start_voxel = 0;
        }
    }

    ~CRenderMap()
    {

    }

    inline DTR_TerrainVoxelColumn& get_voxel_column_at(uint32_t x, uint32_t y)
    {
        return m_columns[xy_to_zorder_index(x ,y)];
    }

    std::vector<DTR_TerrainVoxelColumn>         m_columns;
    std::vector<DTR_TerrainVoxel>&              m_pool_batch;
};