#include "gss/transform.hpp"

#include "gss/util.hpp"

namespace gss
{
    bool looks_like_zlib(const std::string &data)
    {
        if (data.size() < 6) { return false; }
        const unsigned cmf = static_cast<unsigned char>(data[0]);
        const unsigned flg = static_cast<unsigned char>(data[1]);
        return (cmf & 0x0F) == 8 && ((cmf << 8) | flg) % 31 == 0;
    }

    bool apply_transform(const Transform &transform, Codec *codec, std::map<std::string, std::string> &files,
                         std::vector<std::string> &warnings, std::string &error)
    {
        for (const TransformStep &step : transform.steps)
        {
            for (auto &[path, data] : files)
            {
                if (!matches_any(step.match, path) || matches_any(step.skip, path)) { continue; }

                if (!codec) { error = "this device cannot convert this game's saves (no compression support)"; return false; }

                if (step.op == "zlib_inflate")
                {
                    if (!looks_like_zlib(data)) { continue; }          // already plain, nothing to do
                    std::string plain;
                    if (!codec->inflate(data, plain)) { warnings.push_back(path + " looked compressed but could not be unpacked, so it was left as it is"); continue; }
                    data = std::move(plain);
                }
                else if (step.op == "zlib_deflate")
                {
                    std::string check;
                    if (looks_like_zlib(data) && codec->inflate(data, check)) { continue; }   // already compressed
                    std::string packed;
                    if (!codec->deflate(data, packed)) { error = "could not compress " + path; return false; }
                    data = std::move(packed);
                }
            }
        }
        return true;
    }
} // namespace gss
