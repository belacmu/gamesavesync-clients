// Pictures for the interface: cover art decoded from JPEG or PNG, shrunk to what the screen needs, and the stand-ins drawn when a game has none.
#pragma once
#include "gssui/canvas.hpp"

#include <string>

namespace gssui
{
    /// Decodes a JPEG or PNG and shrinks it (box filter) until it fits within maxW x maxH, keeping its shape. False if the bytes are not a picture we can read, or it is
    /// unreasonably large (more than 4096 pixels on a side).
    bool decode_image(const std::string &bytes, int maxW, int maxH, Image &out);

    /// A stable colour for a name, for a poster that has no picture: dark enough for light text on it.
    Color name_color(const std::string &name);

    /// "Insaniquarium Deluxe" -> "ID"; "Celeste" -> "C"; at most two letters.
    std::string name_initials(const std::string &name);

    /// How a picture is placed in a poster-shaped box: a picture that is taller than wide fills it; a wide one (a store header) is centred at the box's width over
    /// the picture's own average colour, so nothing is cut off.
    void draw_poster(Canvas &canvas, Rect box, const Image *image, const std::string &name, TextStyle initialsStyle, int radius);
} // namespace gssui
