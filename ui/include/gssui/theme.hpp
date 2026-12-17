// Colours and sizes. Plain on purpose: dark, high contrast, one accent.
#pragma once
#include "gssui/canvas.hpp"

namespace gssui
{
    /// Carryover's dark palette (its own colours, so a device looks like a smaller Carryover): the page, cards one step up, the step above that for secondary buttons and
    /// hovers, hairlines, text, muted text, the blue accent, and green / amber / red for synced / needs a look / problem.
    struct Theme
    {
        Color background{14, 15, 20};
        Color panel{21, 23, 31};           // cards, the bar at the top and bottom
        Color panel_focus{32, 35, 45};     // a card under the cursor, secondary buttons
        Color header{21, 23, 31};
        Color line{42, 46, 58};
        Color text{231, 233, 238};
        Color text_dim{139, 144, 160};
        Color accent{91, 140, 255};
        Color accent_text{255, 255, 255};
        Color good{60, 207, 145};
        Color warn{245, 184, 75};
        Color bad{255, 107, 107};
        Color info{139, 144, 160};
    };

    /// Sizes that scale with the canvas. Design size is 720 pixels high.
    struct Metrics
    {
        explicit Metrics(int canvasHeight) : scale(static_cast<float>(canvasHeight) / 720.0f) {}
        float scale;
        int u(int n) const { const int v = static_cast<int>(static_cast<float>(n) * scale + 0.5f); return v < 1 ? 1 : v; }
        TextStyle small() const { return {false, u(18)}; }
        TextStyle body() const { return {false, u(22)}; }
        TextStyle bold() const { return {true, u(22)}; }
        TextStyle large() const { return {true, u(28)}; }
        TextStyle title() const { return {true, u(36)}; }
        TextStyle huge() const { return {true, u(48)}; }
    };
} // namespace gssui
