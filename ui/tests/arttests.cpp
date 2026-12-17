// The picture code: decoding, shrinking, drawing with rounded corners, and the stand-in posters.
#include "art.hpp"
#include "testimages.hpp"

#include <cstdio>
#include <string>

using namespace gssui;

static int g_checks = 0, g_failures = 0;
static void check(bool ok, const std::string &what)
{
    ++g_checks;
    if (!ok) { ++g_failures; std::printf("  FAIL %s\n", what.c_str()); }
}

int main()
{
    const std::string png(reinterpret_cast<const char *>(kPng60x90), kPng60x90_len), jpg(reinterpret_cast<const char *>(kJpg120x56), kJpg120x56_len);

    Image a;
    check(decode_image(png, 600, 900, a), "a PNG decodes");
    check(a.w == 60 && a.h == 90, "and keeps its size when it fits");
    check(((a.px[0] >> 16) & 0xFF) < 8 && ((a.px[0] >> 8) & 0xFF) < 8, "top left is dark red and dark green");
    const uint32_t bottomRight = a.px[static_cast<size_t>(a.w) * static_cast<size_t>(a.h) - 1];
    check(((bottomRight >> 16) & 0xFF) > 247 && ((bottomRight >> 8) & 0xFF) > 247, "bottom right is bright red and green");

    Image small;
    check(decode_image(png, 30, 30, small), "it can be shrunk");
    check(small.w == 20 && small.h == 30, "to fit the box, keeping its shape: " + std::to_string(small.w) + "x" + std::to_string(small.h));
    check(small.px.size() == 600, "with exactly the pixels it says");

    Image j;
    check(decode_image(jpg, 1000, 1000, j) && j.w == 120 && j.h == 56, "a JPEG decodes");
    Image wide;
    check(decode_image(jpg, 60, 60, wide) && wide.w == 60 && wide.h == 28, "and shrinks keeping its shape");

    Image bad;
    check(!decode_image("this is not a picture at all", 100, 100, bad) && bad.empty(), "bytes that are not a picture are refused");
    check(!decode_image(png.substr(0, 40), 100, 100, bad), "a cut-off picture is refused");
    check(!decode_image("", 100, 100, bad), "nothing is refused");
    check(!decode_image(png, 0, 10, bad), "a box with no size is refused");

    // drawing
    Canvas canvas(100, 100);
    canvas.clear(Color(0, 0, 0));
    canvas.blit(a, {10, 10, 40, 60}, 0, true);
    check((canvas.pixel(5, 5) & 0xFFFFFF) == 0, "nothing is drawn outside the box");
    const uint32_t inside = canvas.pixel(30, 40);
    check(((inside >> 16) & 0xFF) > 60 && ((inside >> 16) & 0xFF) < 200, "the picture shows inside it");
    Canvas rounded(100, 100);
    rounded.clear(Color(0, 0, 0));
    rounded.blit(a, {10, 10, 40, 60}, 12, true);
    check((rounded.pixel(10, 10) & 0xFFFFFF) == 0, "a rounded corner leaves the corner pixel alone");
    check((rounded.pixel(30, 40) & 0xFFFFFF) != 0, "and the middle is drawn");
    // clipping is respected
    Canvas clipped(100, 100);
    clipped.clear(Color(0, 0, 0));
    clipped.push_clip({0, 0, 20, 100});
    clipped.blit(a, {10, 10, 40, 60}, 0, true);
    check((clipped.pixel(30, 40) & 0xFFFFFF) == 0 && (clipped.pixel(15, 40) & 0xFFFFFF) != 0, "the clip rectangle is respected");
    // a picture wider than its box, filled: the middle part is shown
    Canvas filled(100, 100);
    filled.clear(Color(0, 0, 0));
    filled.blit(j, {0, 0, 28, 56}, 0, true);
    const uint32_t left = filled.pixel(1, 28), right = filled.pixel(26, 28);
    check(((right >> 16) & 0xFF) > ((left >> 16) & 0xFF), "the box still shows a left-to-right gradient (the middle of the picture)");

    // a wide picture in a poster box sits whole over its own colour
    Canvas poster(100, 150);
    poster.clear(Color(0, 0, 0));
    draw_poster(poster, {0, 0, 100, 150}, &j, "Wide One", {false, 14}, 6);
    check((poster.pixel(50, 75) & 0xFFFFFF) != 0, "a wide picture is drawn in a poster box");
    check((poster.pixel(50, 5) & 0xFFFFFF) != 0, "and the box around it takes the picture's colour (not left empty)");

    // the stand-in
    check(name_initials("Insaniquarium Deluxe") == "ID", "initials of two words");
    check(name_initials("Celeste") == "C", "initials of one word");
    check(name_initials("  the (best) game: 2") == "TB", "at most two letters, punctuation skipped: " + name_initials("  the (best) game: 2"));
    check(name_initials("").empty() && name_initials("...").empty(), "nothing to show for no letters");
    check(name_initials("\xC3\x89t\xC3\xA9") == "\xC3\x89", "an accented first letter is the initial");
    check(name_initials("\xE3\x82\xB2\xE3\x83\xBC\xE3\x83\xA0") == "\xE3\x82\xB2", "so is the first letter of a name in another script");
    const Color c1 = name_color("Celeste"), c2 = name_color("celeste"), c3 = name_color("Hollow Knight");
    check(c1.argb() == c2.argb(), "a name always gets the same colour, whatever its case");
    check(c1.argb() != c3.argb(), "different names get different colours");
    check(c1.r < 140 && c1.g < 140 && c1.b < 140, "and it is dark enough for light text");
    Canvas plain(60, 90);
    plain.clear(Color(0, 0, 0));
    draw_poster(plain, {0, 0, 60, 90}, nullptr, "Celeste", {true, 28}, 6);
    check((plain.pixel(30, 80) & 0xFFFFFF) != 0, "a game with no picture gets a coloured poster");
    Canvas other(60, 90);
    other.clear(Color(0, 0, 0));
    draw_poster(other, {0, 0, 60, 90}, nullptr, "\xE3\x82\xB2\xE3\x83\xBC\xE3\x83\xA0", {true, 28}, 6);
    check((other.pixel(30, 45) & 0xFFFFFF) == (name_color("\xE3\x82\xB2\xE3\x83\xBC\xE3\x83\xA0").argb() & 0xFFFFFF), "a name in a script the font lacks gets its colour and no junk letters");

    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
