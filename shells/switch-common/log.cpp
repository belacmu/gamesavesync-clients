#include "log.hpp"

#include <sys/stat.h>

#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <mutex>

namespace gssnx
{
    namespace
    {
        std::mutex g_mutex;
        std::string g_path, g_component;
        constexpr long MAX_BYTES = 96 * 1024;
    } // namespace

    void log_init(const std::string &path, const std::string &component)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_path      = path;
        g_component = component;
    }

    void log_text(const std::string &line)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_path.empty()) { return; }
        struct stat info{};
        if (stat(g_path.c_str(), &info) == 0 && info.st_size > MAX_BYTES)
        {
            const std::string old = g_path + ".1";
            std::remove(old.c_str());
            std::rename(g_path.c_str(), old.c_str());
        }
        FILE *file = std::fopen(g_path.c_str(), "ab");
        if (!file) { return; }
        const std::time_t now = std::time(nullptr);
        std::tm local{};
        localtime_r(&now, &local);
        char stamp[32];
        std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &local);
        std::fprintf(file, "%s [%s] %s\n", stamp, g_component.c_str(), line.c_str());
        std::fclose(file);
    }

    void log(const char *format, ...)
    {
        char buffer[512];
        va_list args;
        va_start(args, format);
        std::vsnprintf(buffer, sizeof(buffer), format, args);
        va_end(args);
        log_text(buffer);
    }
} // namespace gssnx
