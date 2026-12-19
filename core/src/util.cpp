#include "gss/util.hpp"

namespace gss
{
    namespace
    {
        bool match_from(const char *pattern, const char *text)
        {
            while (*pattern)
            {
                if (*pattern == '*')
                {
                    while (*pattern == '*') { ++pattern; }
                    if (!*pattern) { return true; }
                    for (const char *t = text;; ++t)
                    {
                        if (match_from(pattern, t)) { return true; }
                        if (!*t) { return false; }
                    }
                }
                if (!*text) { return false; }
                if (*pattern != '?' && *pattern != *text) { return false; }
                ++pattern;
                ++text;
            }
            return *text == '\0';
        }
    } // namespace

    bool name_less(const std::string &a, const std::string &b)
    {
        const auto fold = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; };
        const size_t n = a.size() < b.size() ? a.size() : b.size();
        for (size_t i = 0; i < n; ++i)
        {
            const char x = fold(a[i]), y = fold(b[i]);
            if (x != y) { return static_cast<unsigned char>(x) < static_cast<unsigned char>(y); }
        }
        return a.size() != b.size() ? a.size() < b.size() : a < b;
    }

    bool glob_match(const std::string &pattern, const std::string &text) { return match_from(pattern.c_str(), text.c_str()); }

    bool matches_any(const std::vector<std::string> &patterns, const std::string &text)
    {
        for (const std::string &pattern : patterns)
        {
            if (glob_match(pattern, text)) { return true; }
        }
        return false;
    }

    std::string slug(const std::string &text)
    {
        std::string out;
        for (char c : text)
        {
            if (c >= 'A' && c <= 'Z') { out.push_back(static_cast<char>(c - 'A' + 'a')); }
            else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') { out.push_back(c); }
            else if (out.empty() || out.back() != '-') { out.push_back('-'); }
        }
        while (!out.empty() && out.back() == '-') { out.pop_back(); }
        while (!out.empty() && out.front() == '-') { out.erase(out.begin()); }
        return out.empty() ? "device" : out;
    }

    std::vector<std::string> split(const std::string &text, char separator)
    {
        std::vector<std::string> parts;
        size_t start = 0;
        while (true)
        {
            const size_t end = text.find(separator, start);
            if (end == std::string::npos) { parts.push_back(text.substr(start)); return parts; }
            parts.push_back(text.substr(start, end - start));
            start = end + 1;
        }
    }

    bool is_safe_relative_path(const std::string &path)
    {
        if (path.empty() || path[0] == '/' || path.find('\\') != std::string::npos) { return false; }
        for (char c : path) { if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) { return false; } }   // a NUL ends a C path early: "a/..<NUL>x" would mean "a/.."
        for (const std::string &part : split(path, '/'))
        {
            if (part.empty() || part == "." || part == "..") { return false; }
        }
        return true;
    }

    std::string url_encode(const std::string &text)
    {
        static const char HEX[] = "0123456789ABCDEF";
        std::string out;
        for (unsigned char c : text)
        {
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') { out.push_back(static_cast<char>(c)); }
            else { out.push_back('%'); out.push_back(HEX[c >> 4]); out.push_back(HEX[c & 0xF]); }
        }
        return out;
    }

    std::string url_decode(const std::string &text)
    {
        std::string out;
        for (size_t i = 0; i < text.size(); ++i)
        {
            if (text[i] == '+') { out.push_back(' '); }
            else if (text[i] == '%' && i + 2 < text.size())
            {
                auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : (c | 0x20) >= 'a' && (c | 0x20) <= 'f' ? (c | 0x20) - 'a' + 10 : -1; };
                const int hi = hex(text[i + 1]), lo = hex(text[i + 2]);
                if (hi < 0 || lo < 0) { out.push_back('%'); continue; }
                out.push_back(static_cast<char>(hi * 16 + lo));
                i += 2;
            }
            else { out.push_back(text[i]); }
        }
        return out;
    }

    std::string form_encode(const std::vector<std::pair<std::string, std::string>> &fields)
    {
        std::string out;
        for (const auto &[key, value] : fields)
        {
            if (!out.empty()) { out.push_back('&'); }
            out += url_encode(key) + "=" + url_encode(value);
        }
        return out;
    }
} // namespace gss
