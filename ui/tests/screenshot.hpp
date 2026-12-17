// Writes a canvas to a 24-bit BMP, which macOS "sips" converts to PNG for viewing.
#pragma once
#include "gssui/canvas.hpp"

#include <cstdio>
#include <string>

namespace gssui
{
    inline bool write_bmp(const Canvas &canvas, const std::string &path)
    {
        FILE *file = std::fopen(path.c_str(), "wb");
        if (!file) { return false; }
        const int w = canvas.width(), h = canvas.height(), rowBytes = (w * 3 + 3) & ~3;
        const uint32_t size = 54 + static_cast<uint32_t>(rowBytes * h);
        unsigned char header[54] = {'B', 'M'};
        auto put32 = [&](int at, uint32_t v) { for (int i = 0; i < 4; ++i) { header[at + i] = static_cast<unsigned char>(v >> (8 * i)); } };
        put32(2, size); put32(10, 54); put32(14, 40); put32(18, static_cast<uint32_t>(w)); put32(22, static_cast<uint32_t>(h));
        header[26] = 1; header[28] = 24; put32(34, static_cast<uint32_t>(rowBytes * h));
        std::fwrite(header, 1, 54, file);
        std::string row(static_cast<size_t>(rowBytes), '\0');
        for (int y = h - 1; y >= 0; --y)
        {
            for (int x = 0; x < w; ++x)
            {
                const uint32_t p = canvas.pixel(x, y);
                row[static_cast<size_t>(x) * 3 + 0] = static_cast<char>(p & 0xFF);
                row[static_cast<size_t>(x) * 3 + 1] = static_cast<char>((p >> 8) & 0xFF);
                row[static_cast<size_t>(x) * 3 + 2] = static_cast<char>((p >> 16) & 0xFF);
            }
            std::fwrite(row.data(), 1, row.size(), file);
        }
        std::fclose(file);
        return true;
    }
} // namespace gssui
