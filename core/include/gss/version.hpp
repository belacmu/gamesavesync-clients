// The version every GameSaveSync build reports, and the plain "major.minor.patch" comparison updates use.
#pragma once
#include <string>

#define GSS_VERSION "0.2.0"

namespace gss
{
    struct Version { int major{}, minor{}, patch{}; };
    /// Exactly "N.N.N" (digits only, each at most 6 digits). False for anything else.
    bool parse_version(const std::string &text, Version &out);
    /// -1, 0 or 1. An unparsable version counts as 0.0.0.
    int compare_versions(const std::string &a, const std::string &b);
} // namespace gss
