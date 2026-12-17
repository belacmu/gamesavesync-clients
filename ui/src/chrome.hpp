// What the screens share to look like Carryover's desktop app made small: the size classes, Carryover's words for a game's state, and a few drawing pieces.
#pragma once
#include "nav.hpp"

namespace gssui
{
    /// By the height of the screen: 480x320 is Small, 720x480 and 854x480 are Medium, 1280x720 and up is Large.
    enum class Size { Small, Medium, Large };
    inline Size size_class(const Canvas &c) { return c.height() < 400 ? Size::Small : c.height() < 600 ? Size::Medium : Size::Large; }

    struct Badge { std::string text; Tone tone; };
    /// Carryover's word for a game's state: Synced, Not uploaded, Newer on Drive, Conflict, Sync error, Syncing, ...
    Badge status_badge(StatusKind kind);
    /// A conflict, a problem, something not uploaded, a game that cannot be used yet: what Carryover's "Needs attention" collects.
    bool needs_attention(StatusKind kind);

    /// The height a control needs for one line of this style, never less than `wanted`.
    int control_height(Frame &f, int wanted, TextStyle style);
    /// A tinted pill whose left edge is at x. Returns its width.
    int draw_pill(Frame &f, int x, int cy, const std::string &text, Tone tone);
    /// "L / R": the two shoulder buttons that switch sections.
    Hint sections_hint(const Model &m);
} // namespace gssui
