// A small append-only log on the SD card for the Switch app and the background job. Each process names its own file so
// two processes never write the same one. The file is rotated at 96 KB (log.1 keeps the previous generation).
#pragma once
#include <string>

namespace gssnx
{
    /// Starts logging to `path` (for example "sdmc:/config/GameSaveSync/log-app.txt") and tags lines with `component`.
    void log_init(const std::string &path, const std::string &component);
    /// printf-style; adds a timestamp and the component. Safe from any thread. Never throws, never blocks long.
    void log(const char *format, ...) __attribute__((format(printf, 1, 2)));
    void log_text(const std::string &line);
} // namespace gssnx
