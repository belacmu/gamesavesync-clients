#include "gss/update.hpp"

#include "gss/ed25519.hpp"
#include "gss/json.hpp"
#include "gss/sha256.hpp"
#include "gss/util.hpp"
#include "gss/version.hpp"

#include <cctype>
#include <cstdlib>
#include <cstring>

#if __has_include("gss/update_key.hpp")
#include "gss/update_key.hpp"
#endif
#ifndef GSS_UPDATE_PUBLIC_KEY_HEX
#define GSS_UPDATE_PUBLIC_KEY_HEX ""
#endif

namespace gss
{
    namespace
    {
        constexpr uint64_t MAX_PACKAGE = 256ull * 1024 * 1024;
        constexpr size_t MAX_FILES = 5000;
        constexpr const char *MAGIC = "GSU1\n";

        bool plain_name(const std::string &name)
        {
            if (name.empty() || name.size() > 96 || name == "." || name == "..") { return false; }
            for (char c : name) { if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_')) { return false; } }
            return true;
        }

        bool hex_sha256(const std::string &s)
        {
            if (s.size() != 64) { return false; }
            for (char c : s) { if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) { return false; } }
            return true;
        }
    } // namespace

    // ---- versions ----
    bool parse_version(const std::string &text, Version &out)
    {
        int parts[3] = {0, 0, 0}, index = 0, digits = 0;
        if (text.empty()) { return false; }
        for (char c : text)
        {
            if (c >= '0' && c <= '9') { if (++digits > 6) { return false; } parts[index] = parts[index] * 10 + (c - '0'); }
            else if (c == '.' && digits > 0 && index < 2) { ++index; digits = 0; }
            else { return false; }
        }
        if (index != 2 || digits == 0) { return false; }
        out = {parts[0], parts[1], parts[2]};
        return true;
    }

    int compare_versions(const std::string &a, const std::string &b)
    {
        Version x, y;
        if (!parse_version(a, x)) { x = {}; }
        if (!parse_version(b, y)) { y = {}; }
        if (x.major != y.major) { return x.major < y.major ? -1 : 1; }
        if (x.minor != y.minor) { return x.minor < y.minor ? -1 : 1; }
        if (x.patch != y.patch) { return x.patch < y.patch ? -1 : 1; }
        return 0;
    }

    // ---- packages ----
    std::string pack_update(Codec &codec, const std::vector<PackFile> &files)
    {
        std::string raw = MAGIC;
        for (const PackFile &f : files) { raw += f.path + "\n" + std::to_string(f.mode) + "\n" + std::to_string(f.data.size()) + "\n" + f.data; }
        std::string out;
        return codec.deflate(raw, out) ? out : std::string();
    }

    bool unpack_update(Codec &codec, const std::string &package, std::vector<PackFile> &out, std::string &error)
    {
        out.clear();
        std::string raw;
        if (!codec.inflate(package, raw)) { error = "the update package is damaged"; return false; }
        if (raw.compare(0, std::strlen(MAGIC), MAGIC) != 0) { error = "not an update package"; return false; }
        size_t pos = std::strlen(MAGIC);
        uint64_t total = 0;
        auto line = [&](std::string &into) -> bool
        {
            const size_t end = raw.find('\n', pos);
            if (end == std::string::npos || end - pos > 300) { return false; }
            into = raw.substr(pos, end - pos);
            pos = end + 1;
            return true;
        };
        while (pos < raw.size())
        {
            PackFile f;
            std::string modeText, sizeText;
            if (!line(f.path) || !line(modeText) || !line(sizeText)) { error = "the update package is damaged"; return false; }
            if (!is_safe_relative_path(f.path)) { error = "the update package names a file outside its folder"; return false; }
            if (modeText.empty() || modeText.size() > 5 || sizeText.empty() || sizeText.size() > 12) { error = "the update package is damaged"; return false; }
            for (char c : modeText + sizeText) { if (c < '0' || c > '9') { error = "the update package is damaged"; return false; } }
            f.mode = std::atoi(modeText.c_str());
            const uint64_t size = std::strtoull(sizeText.c_str(), nullptr, 10);
            if (size > raw.size() - pos) { error = "the update package is cut short"; return false; }
            total += size;
            if (total > MAX_PACKAGE || out.size() >= MAX_FILES) { error = "the update package is too large"; return false; }
            f.data = raw.substr(pos, static_cast<size_t>(size));
            pos += static_cast<size_t>(size);
            out.push_back(std::move(f));
        }
        if (out.empty()) { error = "the update package is empty"; return false; }
        return true;
    }

    // ---- publishing ----
    bool publish_release(Cloud &cloud, Release release, const std::map<std::string, std::string> &packageBytes, const uint8_t secretKey[64], std::string &error)
    {
        Version v;
        if (!parse_version(release.version, v)) { error = "the version must look like 1.2.3"; return false; }
        if (!release.min_version.empty() && !parse_version(release.min_version, v)) { error = "min_version must look like 1.2.3"; return false; }
        release.packages.clear();
        for (const auto &[key, bytes] : packageBytes)
        {
            if (!plain_name(key)) { error = "bad package name: " + key; return false; }
            PackageInfo info;
            info.key = key; info.file = key + ".gsu"; info.sha256 = sha256_hex(bytes); info.size = bytes.size();
            if (!cloud.write(std::string(UPDATE_DIR) + "/" + release.version + "/" + info.file, bytes)) { error = "could not upload " + info.file + ": " + cloud.last_error(); return false; }
            release.packages[key] = info;
        }
        Json doc = Json::object(), pk = Json::object();
        doc.set("schema", 1).set("version", release.version).set("min_version", release.min_version.empty() ? std::string("0.0.0") : release.min_version)
           .set("notes", release.notes).set("published", release.published);
        for (const auto &[key, info] : release.packages)
        {
            Json p = Json::object();
            p.set("file", info.file).set("sha256", info.sha256).set("size", static_cast<long long>(info.size));
            pk.set(key, p);
        }
        doc.set("packages", pk);
        const std::string text = doc.dump(true);
        uint8_t sig[64];
        ed25519_sign(secretKey, text, sig);
        if (!cloud.write(std::string(UPDATE_DIR) + "/release.json", text)) { error = "could not upload release.json: " + cloud.last_error(); return false; }
        if (!cloud.write(std::string(UPDATE_DIR) + "/release.sig", to_hex(sig, 64))) { error = "could not upload release.sig: " + cloud.last_error(); return false; }
        return true;
    }

    // ---- checking ----
    bool built_in_update_key(uint8_t out[32])
    {
        const std::string hex = GSS_UPDATE_PUBLIC_KEY_HEX;
        if (!from_hex(hex, out, 32)) { return false; }
        for (int i = 0; i < 32; ++i) { if (out[i]) { return true; } }
        return false;
    }

    UpdateCheck check_for_update(Cloud &cloud, const uint8_t publicKey[32], const std::string &currentVersion)
    {
        UpdateCheck check;
        std::string text, sigHex;
        const Result r = cloud.read(std::string(UPDATE_DIR) + "/release.json", text);
        if (r == Result::NotFound) { check.state = UpdateState::NoChannel; return check; }
        if (r != Result::Ok) { check.state = UpdateState::Error; check.message = "could not reach the update folder: " + cloud.last_error(); return check; }
        if (cloud.read(std::string(UPDATE_DIR) + "/release.sig", sigHex) != Result::Ok)
        {
            check.state = UpdateState::Invalid; check.message = "the release has no signature"; return check;
        }
        while (!sigHex.empty() && std::isspace(static_cast<unsigned char>(sigHex.back()))) { sigHex.pop_back(); }
        uint8_t sig[64];
        if (!from_hex(sigHex, sig, 64) || !ed25519_verify(publicKey, text, sig))
        {
            check.state = UpdateState::Invalid; check.message = "the release is not signed by the owner of this app, so it was ignored"; return check;
        }
        Json doc;
        Version v;
        if (!Json::parse(text, doc) || !doc.is_object() || !parse_version(doc.get("version").str(), v))
        {
            check.state = UpdateState::Invalid; check.message = "the release could not be read"; return check;
        }
        Release &rel = check.release;
        rel.version     = doc.get("version").str();
        rel.min_version = doc.get("min_version").str();
        rel.notes       = doc.get("notes").str();
        rel.published   = doc.get("published").num();
        if (!rel.min_version.empty() && !parse_version(rel.min_version, v)) { check.state = UpdateState::Invalid; check.message = "the release could not be read"; return check; }
        for (const auto &[key, p] : doc.get("packages").members())
        {
            PackageInfo info;
            info.key = key; info.file = p.get("file").str(); info.sha256 = p.get("sha256").str();
            const double size = p.get("size").num(-1);
            if (!plain_name(key) || !plain_name(info.file) || !hex_sha256(info.sha256) || size < 0 || size > static_cast<double>(MAX_PACKAGE))
            {
                check.state = UpdateState::Invalid; check.message = "the release could not be read"; return check;
            }
            info.size = static_cast<uint64_t>(size);
            rel.packages[key] = info;
        }
        check.required = !rel.min_version.empty() && compare_versions(currentVersion, rel.min_version) < 0;
        check.state    = compare_versions(rel.version, currentVersion) > 0 ? UpdateState::Available : UpdateState::UpToDate;
        return check;
    }

    bool fetch_package(Cloud &cloud, const Release &release, const std::string &key, std::string &bytes, std::string &error)
    {
        auto found = release.packages.find(key);
        if (found == release.packages.end()) { error = "this release has no package for this device"; return false; }
        const PackageInfo &info = found->second;
        if (cloud.read(std::string(UPDATE_DIR) + "/" + release.version + "/" + info.file, bytes) != Result::Ok) { error = "the update file could not be downloaded"; return false; }
        if (bytes.size() != info.size || sha256_hex(bytes) != info.sha256) { bytes.clear(); error = "the downloaded update does not match the signed release, so it was thrown away"; return false; }
        return true;
    }
} // namespace gss
