// Draws a sample sheet (text sizes, shapes) so the canvas and font can be checked by eye.
#include "gssui/canvas.hpp"
#include "screenshot.hpp"

using namespace gssui;

int main(int argc, char **argv)
{
    Canvas c(1000, 560);
    c.clear({18, 20, 26});
    int y = 16;
    for (int size : {14, 18, 22, 28, 36, 48})
    {
        c.text(20, y, "GameSaveSync - Stardew Valley, Insaniquarium (12 files)", {false, size}, {235, 238, 245});
        y += c.line_height({false, size}) + 4;
    }
    c.text(20, y, "Bold: Conflict - Both sides changed. Caf\xC3\xA9 \xE2\x80\xA2 na\xC3\xAFve \xE2\x80\xA6", {true, 28}, {255, 200, 90});
    y += 44;
    c.fill_round({20, y, 220, 56}, 12, {60, 130, 246});
    c.text(36, y + 12, "Sync now", {true, 28}, {255, 255, 255});
    c.stroke_round({260, y, 220, 56}, 12, 3, {120, 200, 255});
    c.text(276, y + 12, "Focused", {false, 28}, {235, 238, 245});
    c.fill_round({500, y + 8, 150, 40}, 20, {40, 160, 90});
    c.text(520, y + 12, "In sync", {true, 22}, {255, 255, 255});
    c.circle(700, y + 28, 24, {200, 80, 80});
    c.line(690, y + 28, 698, y + 38, 5, {255, 255, 255});
    c.line(698, y + 38, 714, y + 18, 5, {255, 255, 255});
    y += 80;
    c.text_wrapped({20, y, 420, 120}, "Either way, the save you do not pick is kept on Drive and never deleted. This long sentence wraps at the edge of its box.", {false, 22}, {200, 205, 215});
    c.push_clip({520, y, 200, 60});
    c.text(520, y, "Clipped text runs off the edge of its box and is cut", {false, 22}, {255, 120, 120});
    c.pop_clip();
    c.text(20, y + 110, c.fit("A very long folder path that should be shortened /Users/crab/Library/Application Support/Something", {false, 22}, 700), {false, 22}, {150, 160, 175});
    return write_bmp(c, argc > 1 ? argv[1] : "smoke.bmp") ? 0 : 1;
}
