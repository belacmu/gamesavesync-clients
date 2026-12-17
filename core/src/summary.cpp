#include "gss/summary.hpp"

#include "gss/util.hpp"

#include <cstdio>
#include <cstdlib>

namespace gss
{
    namespace
    {
        // The text between <tag> and </tag>, first occurrence. Enough for the flat fields these games keep in a plain XML header.
        bool tag_value(const std::string &xml, const std::string &tag, std::string &out)
        {
            const std::string open = "<" + tag + ">", close = "</" + tag + ">";
            const size_t a = xml.find(open);
            if (a == std::string::npos) { return false; }
            const size_t b = xml.find(close, a + open.size());
            if (b == std::string::npos) { return false; }
            out = xml.substr(a + open.size(), b - a - open.size());
            return !out.empty();
        }

        std::string describe(const SummaryField &field, const std::string &raw)
        {
            if (field.kind == "hours")
            {
                char text[32];
                std::snprintf(text, sizeof(text), "%.1f h", std::atof(raw.c_str()) / 3'600'000.0);
                return text;
            }
            if (field.kind == "season")
            {
                static const char *names[] = {"Spring", "Summer", "Fall", "Winter"};
                const int n = std::atoi(raw.c_str());
                if (n >= 0 && n < 4) { return names[n]; }
            }
            return field.label.empty() ? raw : field.label + " " + raw;
        }
    } // namespace

    Summary summarize_files(const SummarySpec &spec, FileAccess &files, const std::string &root, const std::vector<std::string> &paths)
    {
        Summary best;
        if (spec.file.empty() || spec.fields.empty()) { return best; }
        for (const std::string &path : paths)
        {
            if (!matches_any({spec.file}, path)) { continue; }
            std::string data;
            if (!files.read(root, path, data) || data.size() > 4u * 1024 * 1024) { continue; }
            Summary one;
            for (const SummaryField &field : spec.fields)
            {
                std::string raw;
                if (!tag_value(data, field.tag, raw)) { continue; }
                const std::string piece = describe(field, raw);
                if (!piece.empty()) { one.text += (one.text.empty() ? "" : ", ") + piece; }
            }
            std::string progressRaw;
            if (!spec.progress.empty() && tag_value(data, spec.progress, progressRaw)) { one.progress = std::atof(progressRaw.c_str()); }
            if (one.empty()) { continue; }
            if (best.empty() || one.progress > best.progress) { best = one; }
        }
        return best;
    }

    bool clearly_ahead(double a, double b)
    {
        if (a < 0 || b < 0) { return false; }
        return a > b * 1.05 && a - b > 60'000;   // 5 percent and at least a minute of play when progress is in milliseconds
    }

    bool clearly_later(double a, double b, double gap)
    {
        return a > 0 && b > 0 && a - b >= gap;
    }
} // namespace gss
