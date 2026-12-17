// What a shell sends the app. Every device (controller, keyboard, mouse, touch) is mapped to these.
#pragma once
#include <cstdint>

namespace gssui
{
    enum class Key
    {
        None, Up, Down, Left, Right,
        Accept,      // A, Enter, click
        Back,        // B, Esc, right-click
        Alt1,        // X
        Alt2,        // Y
        Menu,        // + / Start / Tab
        PageUp, PageDown,
        Backspace,
    };

    struct Event
    {
        enum class Type { Key, Text, PointerDown, PointerUp, PointerMove, Scroll };
        Type type{Type::Key};
        Key key{Key::None};
        uint32_t ch{};   // Text: a typed character (Unicode code point)
        int x{}, y{};    // pointer position in canvas pixels
        int dy{};        // Scroll: positive means the content should move up (scrolling down)

        static Event press(Key k) { Event e; e.type = Type::Key; e.key = k; return e; }
        static Event text(uint32_t c) { Event e; e.type = Type::Text; e.ch = c; return e; }
        static Event pointer_down(int px, int py) { Event e; e.type = Type::PointerDown; e.x = px; e.y = py; return e; }
        static Event pointer_up(int px, int py) { Event e; e.type = Type::PointerUp; e.x = px; e.y = py; return e; }
        static Event pointer_move(int px, int py) { Event e; e.type = Type::PointerMove; e.x = px; e.y = py; return e; }
        static Event scroll(int d) { Event e; e.type = Type::Scroll; e.dy = d; return e; }
    };
} // namespace gssui
