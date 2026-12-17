#include "chrome.hpp"

#include <algorithm>

namespace gssui
{
    Badge status_badge(StatusKind kind)
    {
        switch (kind)
        {
            case StatusKind::InSync: return {"Synced", Tone::Good};
            case StatusKind::Upload: return {"Not uploaded", Tone::Warn};
            case StatusKind::Download: return {"Newer on Drive", Tone::Accent};
            case StatusKind::Conflict: return {"Conflict", Tone::Warn};
            case StatusKind::Error: return {"Sync error", Tone::Bad};
            case StatusKind::Syncing: return {"Syncing", Tone::Accent};
            case StatusKind::Checking: return {"Checking", Tone::Neutral};
            case StatusKind::Waiting: return {"Playing", Tone::Accent};
            case StatusKind::NeedsSignIn: return {"Sign in", Tone::Warn};
            case StatusKind::Offline: return {"Offline", Tone::Warn};
            case StatusKind::Unsupported: return {"Not supported", Tone::Neutral};
            case StatusKind::NotAdded: return {"Needs setup", Tone::Warn};
            case StatusKind::Nothing: return {"No saves yet", Tone::Neutral};
            case StatusKind::Unknown: break;
        }
        // Not looked at yet (the app has only just opened, or is waiting for a game to close): that is not the same as never synced.
        return {"Checking", Tone::Neutral};
    }

    bool needs_attention(StatusKind kind)
    {
        switch (kind)
        {
            case StatusKind::Upload: case StatusKind::Conflict: case StatusKind::Error: case StatusKind::NeedsSignIn: case StatusKind::Unsupported: case StatusKind::NotAdded: return true;
            default: return false;
        }
    }

    int control_height(Frame &f, int wanted, TextStyle style) { return std::max(wanted, f.canvas.line_height(style) + f.m.u(12)); }

    int draw_pill(Frame &f, int x, int cy, const std::string &text, Tone tone)
    {
        const int w = f.canvas.text_width(text, TextStyle{true, f.m.u(18)}) + f.m.u(22);
        draw_badge(f, x + w, cy, text, tone);
        return w;
    }

    Hint sections_hint(const Model &m) { return {button_name(m, Key::PageUp) + " " + button_name(m, Key::PageDown), "Sections"}; }
} // namespace gssui
