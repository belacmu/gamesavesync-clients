// Drawing helpers for the interface's few building blocks. Immediate mode: draw what you need each frame.
#pragma once
#include "gssui/canvas.hpp"
#include "gssui/theme.hpp"

#include <string>
#include <vector>

namespace gssui
{
    enum class Icon { Tick, Warning, Cross, Folder, Arrow, Cloud, Device, Spinner, Dot };

    struct Hint
    {
        std::string button;   // "A", "B", "X", "Y", "+"
        std::string action;   // "Select"
    };

    enum class Tone { Neutral, Good, Warn, Bad, Accent };

    /// Everything a screen needs to draw itself and register what can be clicked.
    struct Frame
    {
        Canvas &canvas;
        const Theme &theme;
        const Metrics &m;
        float time;                                    // seconds, for the spinner
        struct Hit { Rect rect; int id; };
        std::vector<Hit> *hits;                        // filled while drawing, used for mouse and touch

        void hit(Rect r, int id) { if (hits) { hits->push_back({r, id}); } }
        Color tone_color(Tone t) const;
    };

    void draw_icon(Frame &f, Icon icon, int cx, int cy, int size, Color c, float time = 0);
    /// A rounded pill with text, for statuses.
    int draw_badge(Frame &f, int right, int cy, const std::string &text, Tone tone);
    void draw_button(Frame &f, Rect r, const std::string &label, bool focused, Tone tone = Tone::Accent, bool enabled = true);
    void draw_card(Frame &f, Rect r, bool focused);
    void draw_spinner(Frame &f, int cx, int cy, int size);
    void draw_scrollbar(Frame &f, Rect track, int total, int visible, int first);
    void draw_footer(Frame &f, Rect r, const std::vector<Hint> &hints);
    /// The key cap for a controller or keyboard button: a small rounded square with the letter in it.
    int draw_keycap(Frame &f, int x, int cy, const std::string &label);
} // namespace gssui
