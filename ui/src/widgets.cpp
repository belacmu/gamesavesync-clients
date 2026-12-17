#include "gssui/widgets.hpp"

#include <cmath>

namespace gssui
{
    Color Frame::tone_color(Tone t) const
    {
        switch (t)
        {
            case Tone::Good: return theme.good;
            case Tone::Warn: return theme.warn;
            case Tone::Bad: return theme.bad;
            case Tone::Accent: return theme.accent;
            case Tone::Neutral: break;
        }
        return theme.info;
    }

    void draw_spinner(Frame &f, int cx, int cy, int size)
    {
        const int dots = 10;
        const float radius = static_cast<float>(size) * 0.38f;
        const int head = static_cast<int>(f.time * 10.0f) % dots;
        for (int i = 0; i < dots; ++i)
        {
            const float angle = static_cast<float>(i) / dots * 6.2831853f;
            const int age     = (head - i + dots) % dots;
            const int alpha   = 255 - age * 22;
            f.canvas.circle(cx + static_cast<int>(std::sin(angle) * radius), cy - static_cast<int>(std::cos(angle) * radius), std::max(2, size / 11), f.theme.accent.with_alpha(static_cast<uint8_t>(alpha)));
        }
    }

    void draw_icon(Frame &f, Icon icon, int cx, int cy, int size, Color c, float)
    {
        Canvas &v      = f.canvas;
        const float s  = static_cast<float>(size);
        const float t  = std::max(2.0f, s / 9.0f);
        const float fx = static_cast<float>(cx), fy = static_cast<float>(cy);
        switch (icon)
        {
            case Icon::Tick:
                v.line(fx - s * 0.28f, fy + s * 0.02f, fx - s * 0.08f, fy + s * 0.24f, t, c);
                v.line(fx - s * 0.08f, fy + s * 0.24f, fx + s * 0.30f, fy - s * 0.22f, t, c);
                break;
            case Icon::Cross:
                v.line(fx - s * 0.24f, fy - s * 0.24f, fx + s * 0.24f, fy + s * 0.24f, t, c);
                v.line(fx + s * 0.24f, fy - s * 0.24f, fx - s * 0.24f, fy + s * 0.24f, t, c);
                break;
            case Icon::Warning:
                v.line(fx, fy - s * 0.34f, fx - s * 0.36f, fy + s * 0.28f, t, c);
                v.line(fx, fy - s * 0.34f, fx + s * 0.36f, fy + s * 0.28f, t, c);
                v.line(fx - s * 0.36f, fy + s * 0.28f, fx + s * 0.36f, fy + s * 0.28f, t, c);
                v.line(fx, fy - s * 0.08f, fx, fy + s * 0.10f, t, c);
                v.circle(cx, cy + static_cast<int>(s * 0.19f), std::max(1, static_cast<int>(t / 2)), c);
                break;
            case Icon::Folder:
                v.fill_round({cx - static_cast<int>(s * 0.38f), cy - static_cast<int>(s * 0.22f), static_cast<int>(s * 0.34f), static_cast<int>(s * 0.16f)}, 3, c);
                v.fill_round({cx - static_cast<int>(s * 0.38f), cy - static_cast<int>(s * 0.12f), static_cast<int>(s * 0.76f), static_cast<int>(s * 0.46f)}, static_cast<int>(s * 0.08f), c);
                break;
            case Icon::Arrow:
                v.line(fx - s * 0.30f, fy, fx + s * 0.30f, fy, t, c);
                v.line(fx + s * 0.30f, fy, fx + s * 0.08f, fy - s * 0.22f, t, c);
                v.line(fx + s * 0.30f, fy, fx + s * 0.08f, fy + s * 0.22f, t, c);
                break;
            case Icon::Cloud:
                v.circle(cx - static_cast<int>(s * 0.16f), cy + static_cast<int>(s * 0.04f), static_cast<int>(s * 0.20f), c);
                v.circle(cx + static_cast<int>(s * 0.04f), cy - static_cast<int>(s * 0.08f), static_cast<int>(s * 0.26f), c);
                v.circle(cx + static_cast<int>(s * 0.24f), cy + static_cast<int>(s * 0.06f), static_cast<int>(s * 0.18f), c);
                v.fill({cx - static_cast<int>(s * 0.16f), cy + static_cast<int>(s * 0.04f), static_cast<int>(s * 0.40f), static_cast<int>(s * 0.20f)}, c);
                break;
            case Icon::Device:
                v.stroke_round({cx - static_cast<int>(s * 0.34f), cy - static_cast<int>(s * 0.24f), static_cast<int>(s * 0.68f), static_cast<int>(s * 0.48f)}, static_cast<int>(s * 0.08f), std::max(2, static_cast<int>(t)), c);
                break;
            case Icon::Spinner: draw_spinner(f, cx, cy, size); break;
            case Icon::Dot: v.circle(cx, cy, std::max(2, size / 4), c); break;
        }
    }

    int draw_badge(Frame &f, int right, int cy, const std::string &text, Tone tone)
    {
        const TextStyle style = {true, f.m.u(18)};
        const int pad         = f.m.u(11);
        const int w           = f.canvas.text_width(text, style) + pad * 2;
        const int h           = f.canvas.line_height(style) + f.m.u(6);
        const Rect r{right - w, cy - h / 2, w, h};
        const Color base = f.tone_color(tone);
        f.canvas.fill_round(r, h / 2, base.with_alpha(tone == Tone::Neutral ? 50 : 40));
        f.canvas.text(r.x + pad, r.y + (h - f.canvas.line_height(style)) / 2, text, style, tone == Tone::Neutral ? f.theme.text_dim : base);
        return w;
    }

    void draw_button(Frame &f, Rect r, const std::string &label, bool focused, Tone tone, bool enabled)
    {
        const int radius = f.m.u(10);
        const TextStyle style = f.m.bold();
        const std::string fitted = f.canvas.fit(label, style, r.w - f.m.u(16));
        const int tx = r.x + (r.w - f.canvas.text_width(fitted, style)) / 2, ty = r.y + (r.h - f.canvas.line_height(style)) / 2;
        if (!enabled)
        {
            f.canvas.fill_round(r, radius, f.theme.panel);
            f.canvas.text(tx, ty, fitted, style, f.theme.text_dim);
            return;
        }
        // Carryover's buttons: the one main button of a view is solid blue; the others are a step above the card; a risky one is tinted red, a warning amber.
        Color fill = f.theme.panel_focus, ink = f.theme.text;
        if (tone == Tone::Accent) { fill = f.theme.accent; ink = f.theme.accent_text; }
        else if (tone == Tone::Good) { fill = f.theme.good; ink = Color(8, 30, 20); }
        else if (tone == Tone::Warn) { fill = f.theme.warn.with_alpha(60); ink = f.theme.warn; }
        else if (tone == Tone::Bad) { fill = f.theme.bad.with_alpha(50); ink = f.theme.bad; }
        f.canvas.fill_round(r, radius, fill);
        if (focused) { f.canvas.stroke_round(r.inset(-f.m.u(3)), radius + f.m.u(3), std::max(2, f.m.u(3)), f.theme.accent.with_alpha(tone == Tone::Accent ? 255 : 255)); }
        f.canvas.text(tx, ty, fitted, style, ink);
    }

    void draw_card(Frame &f, Rect r, bool focused)
    {
        const int radius = f.m.u(12);
        f.canvas.fill_round(r, radius, focused ? f.theme.panel_focus : f.theme.panel);
        f.canvas.stroke_round(r, radius, focused ? std::max(2, f.m.u(3)) : 1, focused ? f.theme.accent : f.theme.line);
    }

    void draw_scrollbar(Frame &f, Rect track, int total, int visible, int first)
    {
        if (total <= visible || track.h <= 0) { return; }
        f.canvas.fill_round(track, track.w / 2, f.theme.line.with_alpha(120));
        const int thumbH = std::max(f.m.u(24), track.h * visible / total);
        const int travel = track.h - thumbH;
        const int y      = track.y + (total - visible > 0 ? travel * first / (total - visible) : 0);
        f.canvas.fill_round({track.x, y, track.w, thumbH}, track.w / 2, f.theme.text_dim);
    }

    int draw_keycap(Frame &f, int x, int cy, const std::string &label)
    {
        const TextStyle style = f.m.bold();
        const int h = f.canvas.line_height(style) + f.m.u(6);
        const int w = std::max(h, f.canvas.text_width(label, style) + f.m.u(16));
        f.canvas.fill_round({x, cy - h / 2, w, h}, h / 3, f.theme.line);
        f.canvas.text(x + (w - f.canvas.text_width(label, style)) / 2, cy - f.canvas.line_height(style) / 2, label, style, f.theme.text);
        return w;
    }

    void draw_footer(Frame &f, Rect r, const std::vector<Hint> &hints)
    {
        f.canvas.fill(r, f.theme.header);
        f.canvas.hline(r.x, r.y, r.w, f.theme.line);
        const int cy = r.y + r.h / 2;
        int x        = r.x + f.m.u(32);
        for (const Hint &hint : hints)
        {
            x += draw_keycap(f, x, cy, hint.button) + f.m.u(10);
            x += f.canvas.text(x, cy - f.canvas.line_height(f.m.body()) / 2, hint.action, f.m.body(), f.theme.text_dim) + f.m.u(36);
        }
    }
} // namespace gssui
