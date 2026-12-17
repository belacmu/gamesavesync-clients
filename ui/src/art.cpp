#include "art.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>

#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_FAILURE_STRINGS
#define STB_IMAGE_IMPLEMENTATION
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wcast-qual"
#pragma clang diagnostic ignored "-Wsign-compare"
#pragma clang diagnostic ignored "-Wunused-parameter"
#include "../third_party/stb_image.h"
#pragma clang diagnostic pop

namespace gssui
{
    bool decode_image(const std::string &bytes, int maxW, int maxH, Image &out)
    {
        out = Image{};
        if (bytes.size() < 16 || maxW <= 0 || maxH <= 0) { return false; }
        int w = 0, h = 0, comp = 0;
        if (!stbi_info_from_memory(reinterpret_cast<const unsigned char *>(bytes.data()), static_cast<int>(bytes.size()), &w, &h, &comp)) { return false; }
        if (w <= 0 || h <= 0 || w > 4096 || h > 4096) { return false; }
        unsigned char *data = stbi_load_from_memory(reinterpret_cast<const unsigned char *>(bytes.data()), static_cast<int>(bytes.size()), &w, &h, &comp, 4);
        if (!data) { return false; }
        // shrink to fit (box filter: each destination pixel is the mean of the source pixels it covers)
        const double scale = std::min(1.0, std::min(static_cast<double>(maxW) / w, static_cast<double>(maxH) / h));
        const int dw = std::max(1, static_cast<int>(w * scale + 0.5)), dh = std::max(1, static_cast<int>(h * scale + 0.5));
        out.w = dw; out.h = dh;
        out.px.assign(static_cast<size_t>(dw) * static_cast<size_t>(dh), 0xFF000000u);
        for (int y = 0; y < dh; ++y)
        {
            const int sy0 = static_cast<int>(static_cast<long long>(y) * h / dh), sy1 = std::max(sy0 + 1, static_cast<int>(static_cast<long long>(y + 1) * h / dh));
            for (int x = 0; x < dw; ++x)
            {
                const int sx0 = static_cast<int>(static_cast<long long>(x) * w / dw), sx1 = std::max(sx0 + 1, static_cast<int>(static_cast<long long>(x + 1) * w / dw));
                unsigned r = 0, g = 0, b = 0, a = 0, n = 0;
                for (int sy = sy0; sy < sy1 && sy < h; ++sy)
                {
                    const unsigned char *row = data + (static_cast<size_t>(sy) * static_cast<size_t>(w) + static_cast<size_t>(sx0)) * 4;
                    for (int sx = sx0; sx < sx1 && sx < w; ++sx, row += 4) { r += row[0]; g += row[1]; b += row[2]; a += row[3]; ++n; }
                }
                if (n == 0) { continue; }
                // a picture with transparency is flattened onto black: covers are opaque in practice
                const unsigned alpha = a / n;
                const unsigned rr = (r / n) * alpha / 255, gg = (g / n) * alpha / 255, bb = (b / n) * alpha / 255;
                out.px[static_cast<size_t>(y) * static_cast<size_t>(dw) + static_cast<size_t>(x)] = 0xFF000000u | (rr << 16) | (gg << 8) | bb;
            }
        }
        stbi_image_free(data);
        return true;
    }

    Color name_color(const std::string &name)
    {
        // FNV-1a, then a hue; fixed saturation and lightness so every poster is as dark as the next
        uint32_t hash = 2166136261u;
        for (const char c : name) { hash = (hash ^ static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(c)))) * 16777619u; }
        const float hue = static_cast<float>(hash % 360u), sat = 0.38f, light = 0.27f;
        const float chroma = (1.0f - std::abs(2.0f * light - 1.0f)) * sat;
        const float hp = hue / 60.0f;
        const float x = chroma * (1.0f - std::abs(std::fmod(hp, 2.0f) - 1.0f));
        float r = 0, g = 0, b = 0;
        if (hp < 1) { r = chroma; g = x; } else if (hp < 2) { r = x; g = chroma; } else if (hp < 3) { g = chroma; b = x; }
        else if (hp < 4) { g = x; b = chroma; } else if (hp < 5) { r = x; b = chroma; } else { r = chroma; b = x; }
        const float m = light - chroma / 2.0f;
        auto byte = [](float v) { return static_cast<uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
        return Color(byte(r + m), byte(g + m), byte(b + m));
    }

    std::string name_initials(const std::string &name)
    {
        // The first letter of each of the first two words; a letter is an ASCII letter or digit or any character from U+00C0 up (accented letters, other alphabets), so
        // a name in any script has an initial. Only ASCII is put in capitals.
        std::string out;
        int count = 0;
        bool start = true;
        for (size_t i = 0; i < name.size() && count < 2;)
        {
            const size_t from = i;
            const uint32_t cp = next_codepoint(name, i);
            const bool letter = (cp < 128 && std::isalnum(static_cast<int>(cp))) || cp >= 0xC0;
            if (letter)
            {
                if (start)
                {
                    if (cp < 128) { out += static_cast<char>(std::toupper(static_cast<int>(cp))); }
                    else { out += name.substr(from, i - from); }
                    ++count;
                }
                start = false;
            }
            else { start = true; }
        }
        return out;
    }

    static bool font_has(const std::string &text, TextStyle style)
    {
        const FontFace &face = pick_face(style.bold, style.pixels);
        for (size_t i = 0; i < text.size();) { if (!find_glyph(face, next_codepoint(text, i))) { return false; } }
        return true;
    }

    void draw_poster(Canvas &canvas, Rect box, const Image *image, const std::string &name, TextStyle initialsStyle, int radius)
    {
        if (image && !image->empty())
        {
            if (image->h >= image->w)   // a poster: it fills the box
            {
                canvas.blit(*image, box, radius, true);
                return;
            }
            // a wide picture: over its own average colour, the whole picture at the box's width
            canvas.fill_round(box, radius, image->average());
            const int h = std::max(1, box.w * image->h / image->w);
            canvas.blit(*image, {box.x, box.y + (box.h - h) / 2, box.w, h}, 0, false);
            return;
        }
        canvas.fill_round(box, radius, name_color(name));
        const std::string letters = name_initials(name);
        if (!letters.empty() && font_has(letters, initialsStyle))   // a name in a script the font lacks gets just its colour, not boxes
        {
            const int w = canvas.text_width(letters, initialsStyle);
            canvas.text(box.x + (box.w - w) / 2, box.y + (box.h - canvas.line_height(initialsStyle)) / 2, letters, initialsStyle, Color(255, 255, 255, 150));
        }
    }
} // namespace gssui
