// A software canvas: 32-bit ARGB pixels (0xAARRGGBB) and the few drawing operations the interface needs.
#pragma once
#include "gssui/font.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace gssui
{
    struct Rect
    {
        int x{}, y{}, w{}, h{};
        int right() const { return x + w; }
        int bottom() const { return y + h; }
        bool contains(int px, int py) const { return px >= x && py >= y && px < x + w && py < y + h; }
        Rect inset(int d) const { return {x + d, y + d, w - 2 * d, h - 2 * d}; }
        Rect inset(int dx, int dy) const { return {x + dx, y + dy, w - 2 * dx, h - 2 * dy}; }
    };

    struct Color
    {
        uint8_t r{}, g{}, b{}, a{255};
        constexpr Color() = default;
        constexpr Color(uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha = 255) : r(red), g(green), b(blue), a(alpha) {}
        constexpr Color with_alpha(uint8_t alpha) const { return Color(r, g, b, alpha); }
        constexpr uint32_t argb() const { return (uint32_t(a) << 24) | (uint32_t(r) << 16) | (uint32_t(g) << 8) | b; }
    };

    /// A picture: 0xAARRGGBB pixels, row by row.
    struct Image
    {
        int w{}, h{};
        std::vector<uint32_t> px;
        bool empty() const { return px.empty() || w <= 0 || h <= 0; }
        /// The average colour (sampled), for tinting around a picture that does not fill its box.
        Color average() const;
    };

    struct TextStyle
    {
        bool bold{false};
        int pixels{24};        // wanted pixel height; the nearest embedded size is used
    };

    class Canvas
    {
        public:
            Canvas(int width, int height);

            int width() const { return m_w; }
            int height() const { return m_h; }
            uint32_t *pixels() { return m_px.data(); }
            const uint32_t *pixels() const { return m_px.data(); }
            uint32_t pixel(int x, int y) const { return m_px[static_cast<size_t>(y) * static_cast<size_t>(m_w) + static_cast<size_t>(x)]; }

            void clear(Color c);
            void fill(Rect r, Color c);
            void fill_round(Rect r, int radius, Color c);
            void stroke(Rect r, int thickness, Color c);
            void stroke_round(Rect r, int radius, int thickness, Color c);
            void hline(int x, int y, int length, Color c) { fill({x, y, length, 1}, c); }
            void circle(int cx, int cy, int radius, Color c);
            /// A line of thickness t drawn with round coverage; good enough for the tick, arrow and spinner icons.
            void line(float x0, float y0, float x1, float y1, float thickness, Color c);

            /// Draws a picture into `dest`, scaled (bilinear), with rounded corners. `fill`: the picture fills the box and what does not fit is cut off at the sides or
            /// the bottom (a poster); otherwise it is stretched to the box exactly.
            void blit(const Image &image, Rect dest, int radius = 0, bool fill = false);

            // ---- text (UTF-8) ----
            int text_width(const std::string &text, TextStyle style) const;
            int line_height(TextStyle style) const;
            int ascent(TextStyle style) const;
            /// Draws with the top of the line at y. Returns the width drawn.
            int text(int x, int y, const std::string &text, TextStyle style, Color c);
            /// Shortens with "..." so the text fits in `maxWidth`.
            std::string fit(const std::string &text, TextStyle style, int maxWidth) const;
            /// Breaks into lines no wider than maxWidth (at spaces where possible; also honours \n).
            std::vector<std::string> wrap(const std::string &text, TextStyle style, int maxWidth) const;
            int text_wrapped(Rect box, const std::string &text, TextStyle style, Color c, int maxLines = 1000);

            // ---- layout checks (for tests) ----
            /// Text that was drawn where part of it fell outside its clip rectangle sideways (cut off by a panel or the screen edge).
            int text_overflows() const { return m_overflow; }
            const std::vector<std::string> &overflow_samples() const { return m_overflowSamples; }

            // ---- clipping ----
            void push_clip(Rect r);
            void pop_clip();

        private:
            void blend(int x, int y, Color c, int coverage);
            Rect clip() const { return m_clips.back(); }

            int m_w, m_h;
            std::vector<uint32_t> m_px;
            std::vector<Rect> m_clips;
            int m_overflow{0};
            std::vector<std::string> m_overflowSamples;
    };

    /// Decodes one UTF-8 character from text at position i (advancing i). Invalid bytes become '?'.
    uint32_t next_codepoint(const std::string &text, size_t &i);
} // namespace gssui
