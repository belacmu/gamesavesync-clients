// Drives the real app screens with fake files and a fake cloud, and saves a screenshot of each state.
#include "rig.hpp"
#include "screenshot.hpp"

#include <cstdio>

using namespace gssui;
using namespace gssui_test;

int main(int argc, char **argv)
{
    const std::string dir = argc > 1 ? argv[1] : ".";
    int count = 0;
    for (auto [w, h] : {std::pair<int, int>{1280, 720}, std::pair<int, int>{720, 480}})
    {
        int index = 0;
        walk_screens([&](Rig &rig, const std::string &name)
        {
            Canvas canvas(w, h);
            rig.app->draw(canvas);
            char path[256];
            std::snprintf(path, sizeof(path), "%s/%02d-%s-%dx%d.bmp", dir.c_str(), index++, name.c_str(), w, h);
            write_bmp(canvas, path);
            ++count;
        });
    }
    std::printf("saved %d screenshots\n", count);
    return 0;
}
