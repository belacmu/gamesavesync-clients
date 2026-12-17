#include "gssui/canvas.hpp"

#include <algorithm>
#include <cmath>

namespace gssui
{
    // ---- font lookup -----------------------------------------------------------------------------------------

    const FontFace &pick_face(bool bold, int wantedPixels)
    {
        const FontFace *best = nullptr;
        for (int i = 0; i < all_face_count; ++i)
        {
            if (all_face_bold[i] != bold) { continue; }
            if (!best || std::abs(all_faces[i]->pixel_size - wantedPixels) < std::abs(best->pixel_size - wantedPixels)) { best = all_faces[i]; }
        }
        return *best;
    }

    const Glyph *find_glyph(const FontFace &face, uint32_t codepoint)
    {
        const Glyph *begin = face.glyphs, *end = face.glyphs + face.glyph_count;
        const Glyph *it = std::lower_bound(begin, end, codepoint, [](const Glyph &g, uint32_t cp) { return g.codepoint < cp; });
        return (it != end && it->codepoint == codepoint) ? it : nullptr;
    }

    uint32_t next_codepoint(const std::string &text, size_t &i)
    {
        const unsigned char c = static_cast<unsigned char>(text[i++]);
        if (c < 0x80) { return c; }
        int extra = (c >= 0xF0) ? 3 : (c >= 0xE0) ? 2 : (c >= 0xC0) ? 1 : -1;
        if (extra < 0 || i + static_cast<size_t>(extra) > text.size()) { return '?'; }
        uint32_t cp = c & (0x3F >> extra);
        for (int k = 0; k < extra; ++k)
        {
            const unsigned char d = static_cast<unsigned char>(text[i++]);
            if ((d & 0xC0) != 0x80) { return '?'; }
            cp = (cp << 6) | (d & 0x3F);
        }
        return cp;
    }

    // ---- canvas ----------------------------------------------------------------------------------------------

    Canvas::Canvas(int width, int height) : m_w(width), m_h(height), m_px(static_cast<size_t>(width) * static_cast<size_t>(height), 0xFF000000u) { m_clips.push_back({0, 0, width, height}); }

    void Canvas::clear(Color c) { std::fill(m_px.begin(), m_px.end(), c.argb()); }

    void Canvas::blend(int x, int y, Color c, int coverage)
    {
        const Rect k = clip();
        if (x < k.x || y < k.y || x >= k.right() || y >= k.bottom()) { return; }
        const int alpha = coverage * c.a / 255;
        if (alpha <= 0) { return; }
        uint32_t &dst = m_px[static_cast<size_t>(y) * static_cast<size_t>(m_w) + static_cast<size_t>(x)];
        if (alpha >= 255) { dst = c.argb() | 0xFF000000u; return; }
        const int dr = (dst >> 16) & 0xFF, dg = (dst >> 8) & 0xFF, db = dst & 0xFF;
        const int r = (c.r * alpha + dr * (255 - alpha) + 127) / 255;
        const int g = (c.g * alpha + dg * (255 - alpha) + 127) / 255;
        const int b = (c.b * alpha + db * (255 - alpha) + 127) / 255;
        dst = 0xFF000000u | (uint32_t(r) << 16) | (uint32_t(g) << 8) | uint32_t(b);
    }

    void Canvas::fill(Rect r, Color c)
    {
        const Rect k = clip();
        const int x0 = std::max(r.x, k.x), y0 = std::max(r.y, k.y), x1 = std::min(r.right(), k.right()), y1 = std::min(r.bottom(), k.bottom());
        for (int y = y0; y < y1; ++y)
        {
            for (int x = x0; x < x1; ++x) { blend(x, y, c, 255); }
        }
    }

    // Coverage of a pixel against a rounded rectangle, from the distance to the corner circle (1-pixel soft edge).
    static int round_coverage(int px, int py, const Rect &r, int radius)
    {
        const float cx = px + 0.5f, cy = py + 0.5f;
        const float left = r.x + radius, right = r.right() - radius, top = r.y + radius, bottom = r.bottom() - radius;
        float dx = 0, dy = 0;
        if (cx < left) { dx = left - cx; } else if (cx > right) { dx = cx - right; }
        if (cy < top) { dy = top - cy; } else if (cy > bottom) { dy = cy - bottom; }
        if (dx == 0 && dy == 0) { return 255; }
        const float dist = std::sqrt(dx * dx + dy * dy);
        const float cover = std::clamp(radius - dist + 0.5f, 0.0f, 1.0f);
        return static_cast<int>(cover * 255);
    }

    void Canvas::fill_round(Rect r, int radius, Color c)
    {
        radius = std::max(0, std::min(radius, std::min(r.w, r.h) / 2));
        const Rect k = clip();
        const int x0 = std::max(r.x, k.x), y0 = std::max(r.y, k.y), x1 = std::min(r.right(), k.right()), y1 = std::min(r.bottom(), k.bottom());
        for (int y = y0; y < y1; ++y)
        {
            for (int x = x0; x < x1; ++x) { blend(x, y, c, round_coverage(x, y, r, radius)); }
        }
    }

    void Canvas::blit(const Image &image, Rect dest, int radius, bool fill)
    {
        if (image.empty() || dest.w <= 0 || dest.h <= 0) { return; }
        radius = std::max(0, std::min(radius, std::min(dest.w, dest.h) / 2));
        const Rect k = clip();
        const int x0 = std::max(dest.x, k.x), y0 = std::max(dest.y, k.y), x1 = std::min(dest.right(), k.right()), y1 = std::min(dest.bottom(), k.bottom());
        // the part of the picture that is shown: all of it, or (fill) the middle that has the box's shape
        float sx = 0, sy = 0, sw = static_cast<float>(image.w), sh = static_cast<float>(image.h);
        if (fill)
        {
            const float boxRatio = static_cast<float>(dest.w) / static_cast<float>(dest.h), picRatio = sw / sh;
            if (picRatio > boxRatio) { const float w = sh * boxRatio; sx = (sw - w) / 2; sw = w; }
            else { const float h = sw / boxRatio; sy = 0; sh = h; }   // keep the top: a cover's title is there
        }
        const float stepX = sw / static_cast<float>(dest.w), stepY = sh / static_cast<float>(dest.h);
        for (int y = y0; y < y1; ++y)
        {
            const float fy = std::max(0.0f, std::min(static_cast<float>(image.h - 1), sy + (static_cast<float>(y - dest.y) + 0.5f) * stepY - 0.5f));
            const int iy = static_cast<int>(fy), iy2 = std::min(image.h - 1, iy + 1);
            const float wy = fy - static_cast<float>(iy);
            for (int x = x0; x < x1; ++x)
            {
                const int cover = radius > 0 ? round_coverage(x, y, dest, radius) : 255;
                if (cover <= 0) { continue; }
                const float fx = std::max(0.0f, std::min(static_cast<float>(image.w - 1), sx + (static_cast<float>(x - dest.x) + 0.5f) * stepX - 0.5f));
                const int ix = static_cast<int>(fx), ix2 = std::min(image.w - 1, ix + 1);
                const float wx = fx - static_cast<float>(ix);
                const uint32_t a = image.px[static_cast<size_t>(iy) * static_cast<size_t>(image.w) + static_cast<size_t>(ix)];
                const uint32_t b = image.px[static_cast<size_t>(iy) * static_cast<size_t>(image.w) + static_cast<size_t>(ix2)];
                const uint32_t c = image.px[static_cast<size_t>(iy2) * static_cast<size_t>(image.w) + static_cast<size_t>(ix)];
                const uint32_t d = image.px[static_cast<size_t>(iy2) * static_cast<size_t>(image.w) + static_cast<size_t>(ix2)];
                auto channel = [&](int shift)
                {
                    const float top = static_cast<float>((a >> shift) & 0xFF) * (1 - wx) + static_cast<float>((b >> shift) & 0xFF) * wx;
                    const float bottom = static_cast<float>((c >> shift) & 0xFF) * (1 - wx) + static_cast<float>((d >> shift) & 0xFF) * wx;
                    return static_cast<uint8_t>(top * (1 - wy) + bottom * wy + 0.5f);
                };
                blend(x, y, Color(channel(16), channel(8), channel(0)), cover);
            }
        }
    }

    Color Image::average() const
    {
        if (empty()) { return Color(40, 44, 56); }
        unsigned long long r = 0, g = 0, b = 0, n = 0;
        const size_t step = std::max<size_t>(1, px.size() / 4096);   // a sample is enough
        for (size_t i = 0; i < px.size(); i += step) { r += (px[i] >> 16) & 0xFF; g += (px[i] >> 8) & 0xFF; b += px[i] & 0xFF; ++n; }
        return n == 0 ? Color(40, 44, 56) : Color(static_cast<uint8_t>(r / n), static_cast<uint8_t>(g / n), static_cast<uint8_t>(b / n));
    }

    void Canvas::stroke_round(Rect r, int radius, int thickness, Color c)
    {
        radius = std::max(0, std::min(radius, std::min(r.w, r.h) / 2));
        const Rect inner = r.inset(thickness);
        const int innerRadius = std::max(0, radius - thickness);
        const Rect k = clip();
        const int x0 = std::max(r.x, k.x), y0 = std::max(r.y, k.y), x1 = std::min(r.right(), k.right()), y1 = std::min(r.bottom(), k.bottom());
        for (int y = y0; y < y1; ++y)
        {
            for (int x = x0; x < x1; ++x)
            {
                const int outer  = round_coverage(x, y, r, radius);
                const int hollow = inner.w > 0 && inner.h > 0 ? round_coverage(x, y, inner, innerRadius) : 0;
                blend(x, y, c, std::max(0, outer - hollow));
            }
        }
    }

    void Canvas::stroke(Rect r, int thickness, Color c) { stroke_round(r, 0, thickness, c); }

    void Canvas::circle(int cx, int cy, int radius, Color c) { fill_round({cx - radius, cy - radius, radius * 2, radius * 2}, radius, c); }

    void Canvas::line(float x0, float y0, float x1, float y1, float thickness, Color c)
    {
        const float half = thickness / 2;
        const int minX = static_cast<int>(std::floor(std::min(x0, x1) - half - 1)), maxX = static_cast<int>(std::ceil(std::max(x0, x1) + half + 1));
        const int minY = static_cast<int>(std::floor(std::min(y0, y1) - half - 1)), maxY = static_cast<int>(std::ceil(std::max(y0, y1) + half + 1));
        const float vx = x1 - x0, vy = y1 - y0, len2 = vx * vx + vy * vy;
        for (int y = minY; y <= maxY; ++y)
        {
            for (int x = minX; x <= maxX; ++x)
            {
                const float px = x + 0.5f - x0, py = y + 0.5f - y0;
                float t        = len2 > 0 ? (px * vx + py * vy) / len2 : 0;
                t              = std::clamp(t, 0.0f, 1.0f);
                const float dx = px - t * vx, dy = py - t * vy;
                const float dist = std::sqrt(dx * dx + dy * dy);
                blend(x, y, c, static_cast<int>(std::clamp(half - dist + 0.5f, 0.0f, 1.0f) * 255));
            }
        }
    }

    void Canvas::push_clip(Rect r)
    {
        const Rect k = clip();
        const int x0 = std::max(r.x, k.x), y0 = std::max(r.y, k.y), x1 = std::min(r.right(), k.right()), y1 = std::min(r.bottom(), k.bottom());
        m_clips.push_back({x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)});
    }

    void Canvas::pop_clip()
    {
        if (m_clips.size() > 1) { m_clips.pop_back(); }
    }

    // ---- text ------------------------------------------------------------------------------------------------

    int Canvas::line_height(TextStyle style) const { return pick_face(style.bold, style.pixels).line_height; }
    int Canvas::ascent(TextStyle style) const { return pick_face(style.bold, style.pixels).ascent; }

    int Canvas::text_width(const std::string &text, TextStyle style) const
    {
        const FontFace &face = pick_face(style.bold, style.pixels);
        int width = 0;
        for (size_t i = 0; i < text.size();)
        {
            const Glyph *g = find_glyph(face, next_codepoint(text, i));
            if (!g) { g = find_glyph(face, '?'); }
            if (g) { width += g->advance; }
        }
        return width;
    }

    int Canvas::text(int x, int y, const std::string &str, TextStyle style, Color c)
    {
        const FontFace &face = pick_face(style.bold, style.pixels);
        const int baseline   = y + face.ascent;
        int pen              = x;
        for (size_t i = 0; i < str.size();)
        {
            const uint32_t cp = next_codepoint(str, i);
            if (cp == '\n') { continue; }
            const Glyph *g = find_glyph(face, cp);
            if (!g) { g = find_glyph(face, '?'); }
            if (!g) { continue; }
            const uint8_t *bits = face.bitmap + g->offset;
            for (int row = 0; row < g->h; ++row)
            {
                const int py = baseline - g->yoff + row;
                for (int col = 0; col < g->w; ++col)
                {
                    const int cover = bits[row * g->w + col];
                    if (cover) { blend(pen + g->xoff + col, py, c, cover); }
                }
            }
            pen += g->advance;
        }
        {
            const Rect k = clip();
            const bool visibleRow = y < k.bottom() && y + face.ascent + 4 > k.y;
            if (visibleRow && pen > x && k.w > 0 && (pen > k.right() || x < k.x))
            {
                ++m_overflow;
                if (m_overflowSamples.size() < 8) { m_overflowSamples.push_back(str.substr(0, 60)); }
            }
        }
        return pen - x;
    }

    std::string Canvas::fit(const std::string &str, TextStyle style, int maxWidth) const
    {
        if (text_width(str, style) <= maxWidth) { return str; }
        const std::string dots = "...";
        std::string out;
        for (size_t i = 0; i < str.size();)
        {
            const size_t start = i;
            next_codepoint(str, i);
            const std::string candidate = out + str.substr(start, i - start);
            if (text_width(candidate + dots, style) > maxWidth) { break; }
            out = candidate;
        }
        return out + dots;
    }

    std::vector<std::string> Canvas::wrap(const std::string &str, TextStyle style, int maxWidth) const
    {
        std::vector<std::string> lines;
        std::string paragraph;
        auto flush = [&](const std::string &para)
        {
            std::string line;
            size_t i = 0;
            while (i <= para.size())
            {
                size_t j = para.find(' ', i);
                if (j == std::string::npos) { j = para.size(); }
                const std::string word      = para.substr(i, j - i);
                const std::string candidate = line.empty() ? word : line + " " + word;
                if (!line.empty() && text_width(candidate, style) > maxWidth) { lines.push_back(line); line = word; }
                else { line = candidate; }
                i = j + 1;
            }
            lines.push_back(line);
        };
        size_t start = 0;
        while (true)
        {
            const size_t nl = str.find('\n', start);
            flush(str.substr(start, nl == std::string::npos ? std::string::npos : nl - start));
            if (nl == std::string::npos) { break; }
            start = nl + 1;
        }
        return lines;
    }

    int Canvas::text_wrapped(Rect box, const std::string &str, TextStyle style, Color c, int maxLines)
    {
        const int height = line_height(style);
        int y            = box.y;
        int count        = 0;
        for (const std::string &line : wrap(str, style, box.w))
        {
            if (count++ >= maxLines) { break; }
            text(box.x, y, line, style, c);
            y += height + height / 6;
        }
        return y - box.y;
    }
} // namespace gssui
