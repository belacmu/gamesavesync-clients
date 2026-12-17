// Applying a recipe's transform to the files of a version before they are written on this device.
#pragma once
#include "gss/adapters.hpp"
#include "gss/recipe.hpp"

#include <map>
#include <string>
#include <vector>

namespace gss
{
    /// Runs every step over the files (path -> contents), in place. Files a step does not match are untouched.
    /// A file that is not in the format a step expects is left as it is and noted in `warnings` (assist, don't forbid).
    /// Returns false only if a step cannot be done at all, for example no codec on this device.
    bool apply_transform(const Transform &transform, Codec *codec, std::map<std::string, std::string> &files,
                         std::vector<std::string> &warnings, std::string &error);

    /// True if the bytes begin like a zlib stream.
    bool looks_like_zlib(const std::string &data);
} // namespace gss
