// view_dtrs.cpp - a small standalone SFML viewer for a .dtrs sprite pack.
//
// Loads a .dtrs (default "demo.dtrs", or argv[1]) and shows, for every sprite /
// animation:
//   - a LIVE preview that rotates through the stored angles and plays the frames
//     at the animation's fps (so you can eyeball the rotation + the animation);
//   - a CONTACT SHEET of every (frame x angle) grid.
// Transparent texels show the dark checker background. Scroll with the mouse wheel
// or the up/down arrows.
//
// Build (from the repo root, VS x64 dev prompt), static SFML so no DLLs are needed:
//   cl /nologo /O2 /EHsc /std:c++20 /MD /DSFML_STATIC /I . /I SFML\include ^
//      /I ThirdParties\zstd\lib view_dtrs.exe tools\view_dtrs.cpp dtrs\dtrs.c ^
//      ThirdParties\zstd\zstd_unity.c /link /LIBPATH:SFML\lib ^
//      sfml-graphics-s.lib sfml-window-s.lib sfml-system-s.lib freetype.lib ^
//      opengl32.lib winmm.lib gdi32.lib user32.lib advapi32.lib

#include <SFML/Graphics.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include "dtrs/dtrs.h"

namespace {

// One animation's worth of textures (one per frame x angle grid), plus its meta.
struct AnimView
{
    std::string spriteName;
    std::string animName;
    std::uint16_t W = 0, H = 0, frames = 0, angles = 0;
    float fps = 0.0f;
    std::uint32_t flags = 0;
    std::size_t texStart = 0;                 // index into `textures` of grid (f=0, a=0)
};

// grid(f, a) texture index within an anim block.
std::size_t texIndex(const AnimView& v, std::uint16_t f, std::uint16_t a)
{
    return v.texStart + (std::size_t)f * v.angles + a;
}

} // namespace

int main(int argc, char** argv)
{
    const char* path = (argc > 1) ? argv[1] : "demo.dtrs";

    dtrs_pack* pack = nullptr;
    const dtrs_result r = dtrs_load(path, &pack);
    if (r != DTRS_OK)
    {
        std::fprintf(stderr, "dtrs_load(\"%s\") failed: %d\n", path, (int)r);
        return 1;
    }

    // Turn every stored grid into a texture, and record one AnimView per animation.
    std::vector<sf::Texture> textures;
    std::vector<AnimView> anims;

    std::size_t total_grids = 0;
    for (std::uint16_t s = 0; s < dtrs_pack_sprite_count(pack); s++)
    {
        std::uint16_t na = 0;
        dtrs_sprite_get_info(pack, s, nullptr, nullptr, &na, nullptr);
        for (std::uint16_t a = 0; a < na; a++)
        {
            std::uint16_t fc = 0, ac = 0;
            dtrs_animation_get_info(pack, s, a, &fc, &ac, nullptr, nullptr);
            total_grids += (std::size_t)fc * ac;
        }
    }
    textures.reserve(total_grids);            // stable addresses: sprites hold texture ptrs

    for (std::uint16_t s = 0; s < dtrs_pack_sprite_count(pack); s++)
    {
        std::uint16_t W = 0, H = 0, na = 0;
        dtrs_sprite_get_info(pack, s, &W, &H, &na, nullptr);
        const char* sname = dtrs_pack_sprite_name(pack, s);

        for (std::uint16_t a = 0; a < na; a++)
        {
            AnimView v;
            v.spriteName = sname ? sname : "(unnamed)";
            const char* aname = dtrs_animation_name(pack, s, a);
            v.animName = aname ? aname : "(unnamed)";
            v.W = W; v.H = H;
            dtrs_animation_get_info(pack, s, a, &v.frames, &v.angles, &v.fps, &v.flags);
            v.texStart = textures.size();

            std::vector<DTR_ColorRGBA8888> px((std::size_t)W * H);
            for (std::uint16_t f = 0; f < v.frames; f++)
                for (std::uint16_t ang = 0; ang < v.angles; ang++)
                {
                    dtrs_animation_decode_grid(pack, s, a, f, ang, px.data());
                    sf::Image img(sf::Vector2u(W, H), reinterpret_cast<const std::uint8_t*>(px.data()));
                    sf::Texture tex;
                    (void)tex.loadFromImage(img);
                    tex.setSmooth(false);
                    textures.push_back(std::move(tex));
                }
            anims.push_back(std::move(v));
        }
    }

    // Optional label font (system Arial); text is simply skipped if it is missing.
    sf::Font font;
    const bool hasFont = font.openFromFile("C:/Windows/Fonts/arial.ttf")
                      || font.openFromFile("C:/Windows/Fonts/segoeui.ttf");

    sf::RenderWindow window(sf::VideoMode(sf::Vector2u(1500u, 900u)), "dtrs viewer");
    window.setFramerateLimit(60);

    const sf::Color BG(24, 24, 30);
    const sf::Color CELL_BG(44, 44, 56);          // shows through transparent texels
    const sf::Color CELL_BG2(54, 54, 68);
    const sf::Color LIVE_BG(30, 40, 34);

    float scrollY = 0.0f;
    float contentHeight = 0.0f;
    sf::Clock clock;

    while (window.isOpen())
    {
        while (const std::optional<sf::Event> ev = window.pollEvent())
        {
            if (ev->is<sf::Event::Closed>())
                window.close();
            else if (const auto* sc = ev->getIf<sf::Event::MouseWheelScrolled>())
                scrollY -= sc->delta * 60.0f;
            else if (const auto* kp = ev->getIf<sf::Event::KeyPressed>())
            {
                if (kp->scancode == sf::Keyboard::Scancode::Escape) window.close();
                else if (kp->scancode == sf::Keyboard::Scancode::Down) scrollY += 80.0f;
                else if (kp->scancode == sf::Keyboard::Scancode::Up)   scrollY += -80.0f;
            }
        }

        // clamp scroll to content
        const float maxScroll = (contentHeight > 900.0f) ? (contentHeight - 900.0f + 20.0f) : 0.0f;
        if (scrollY < 0.0f) scrollY = 0.0f;
        if (scrollY > maxScroll) scrollY = maxScroll;

        const float t = clock.getElapsedTime().asSeconds();

        window.clear(BG);

        auto drawLabel = [&](const std::string& str, float x, float y, unsigned size, sf::Color col)
        {
            if (!hasFont) return;
            sf::Text txt(font, str, size);
            txt.setFillColor(col);
            txt.setPosition(sf::Vector2f(x, std::floor(y)));
            window.draw(txt);
        };

        const float margin = 14.0f;
        float y = margin - scrollY;

        drawLabel(std::string("dtrs viewer  -  ") + path
                  + "   (wheel / up-down to scroll)", margin, y, 18, sf::Color(210, 210, 220));
        y += 34.0f;

        for (const AnimView& v : anims)
        {
            // --- header ---
            char hdr[256];
            std::snprintf(hdr, sizeof hdr, "%s / %s   %ux%u   frames=%u  angles=%u  fps=%.0f%s",
                          v.spriteName.c_str(), v.animName.c_str(), v.W, v.H,
                          v.frames, v.angles, v.fps,
                          (v.flags & DTRS_ANIM_FLAG_LOOP) ? "  LOOP" : "");
            drawLabel(hdr, margin, y, 16, sf::Color(150, 200, 255));
            y += 24.0f;

            // --- live preview (rotate angles over ~5s, play frames at fps) ---
            const float liveScale = 4.0f;
            const float liveW = v.W * liveScale, liveH = v.H * liveScale;
            {
                sf::RectangleShape bg(sf::Vector2f(liveW, liveH));
                bg.setPosition(sf::Vector2f(margin, y));
                bg.setFillColor(LIVE_BG);
                window.draw(bg);

                const std::uint16_t curAngle =
                    v.angles > 1 ? (std::uint16_t)((std::size_t)(t / 5.0f * v.angles) % v.angles) : 0;
                std::uint16_t curFrame = 0;
                if (v.frames > 1)
                {
                    const float f = (v.fps > 0.0f) ? v.fps : 8.0f;
                    curFrame = (std::uint16_t)((std::size_t)(t * f) % v.frames);
                }

                sf::Sprite spr(textures[texIndex(v, curFrame, curAngle)]);
                spr.setScale(sf::Vector2f(liveScale, liveScale));
                spr.setPosition(sf::Vector2f(margin, y));
                window.draw(spr);

                char sub[96];
                std::snprintf(sub, sizeof sub, "live  a=%u f=%u", curAngle, curFrame);
                drawLabel(sub, margin, y + liveH + 2.0f, 13, sf::Color(140, 160, 150));
            }

            // --- contact sheet (rows = frames, cols = angles) ---
            const float sheetScale = 2.0f;
            const float cellW = v.W * sheetScale, cellH = v.H * sheetScale;
            const float gap = 3.0f;
            const float sheetX = margin + liveW + 30.0f;

            for (std::uint16_t f = 0; f < v.frames; f++)
            {
                for (std::uint16_t a = 0; a < v.angles; a++)
                {
                    const float cx = sheetX + a * (cellW + gap);
                    const float cy = y + f * (cellH + gap);

                    sf::RectangleShape bg(sf::Vector2f(cellW, cellH));
                    bg.setPosition(sf::Vector2f(cx, cy));
                    bg.setFillColor(((a + f) & 1) ? CELL_BG : CELL_BG2);
                    window.draw(bg);

                    sf::Sprite spr(textures[texIndex(v, f, a)]);
                    spr.setScale(sf::Vector2f(sheetScale, sheetScale));
                    spr.setPosition(sf::Vector2f(cx, cy));
                    window.draw(spr);
                }
            }

            const float sheetH = v.frames * (cellH + gap);
            const float blockH = (liveH + 18.0f > sheetH ? liveH + 18.0f : sheetH);
            y += blockH + 26.0f;
        }

        contentHeight = y + scrollY + margin;     // total, independent of current scroll

        window.display();
    }

    dtrs_free_pack(pack);
    return 0;
}
