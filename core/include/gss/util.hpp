#pragma once
#include <string>
#include <utility>
#include <vector>

namespace gss
{
    /// Shell-style match where '*' also matches '/', '?' matches one character. Same as Python's fnmatch on a path.
    bool glob_match(const std::string &pattern, const std::string &text);

    bool matches_any(const std::vector<std::string> &patterns, const std::string &text);

    /// Lowercase letters, digits and '-', everything else becomes '-', never empty.
    std::string slug(const std::string &text);

    /// True if the relative path is safe to join under a root: no empty parts, no "..", no leading '/', no backslash.
    bool is_safe_relative_path(const std::string &path);

    std::vector<std::string> split(const std::string &text, char separator);

    std::string url_encode(const std::string &text);
    std::string url_decode(const std::string &text);
    /// key=value&key=value, both sides percent-encoded.
    std::string form_encode(const std::vector<std::pair<std::string, std::string>> &fields);
} // namespace gss
