#include "gss/layout.hpp"

#include "gss/sha256.hpp"
#include "gss/util.hpp"

#include <algorithm>

namespace gss
{
    namespace layout
    {
        std::string game_dir(const std::string &game) { return game; }
        std::string version_dir(const std::string &game, const std::string &version) { return game + "/versions/" + version; }

        Result read_pointer(Cloud &cloud, const std::string &game, Pointer &out)
        {
            std::string text;
            const Result result = cloud.read(game + "/latest.json", text);
            if (result != Result::Ok) { return result; }
            Json json;
            if (!Json::parse(text, json) || !json.is_object() || json.get("version").str().empty()) { return Result::Error; }
            out.version  = json.get("version").str();
            out.device   = json.get("device").str();
            out.tree     = json.get("tree").str();
            out.time     = json.get("time").num();
            out.count    = static_cast<int>(json.get("count").num());
            out.restored = json.get("restored").boolean();
            out.summary_text     = json.get("summary").get("text").str();
            out.summary_progress = json.get("summary").get("progress").num(-1);
            return Result::Ok;
        }

        bool write_pointer(Cloud &cloud, const std::string &game, const Pointer &pointer)
        {
            Json json = Json::object();
            json.set("version", pointer.version).set("device", pointer.device).set("tree", pointer.tree)
                .set("time", pointer.time).set("count", pointer.count);
            if (pointer.restored) { json.set("restored", true); }
            if (!pointer.summary_text.empty())
            {
                Json summary = Json::object();
                summary.set("text", pointer.summary_text).set("progress", pointer.summary_progress);
                json.set("summary", summary);
            }
            return cloud.write(game + "/latest.json", json.dump(true));
        }

        Result read_protected(Cloud &cloud, const std::string &game, std::map<std::string, ProtectedEntry> &out)
        {
            out.clear();
            std::string text;
            const Result result = cloud.read(game + "/protected.json", text);
            if (result != Result::Ok) { return result; }
            Json json;
            if (!Json::parse(text, json) || !json.is_object()) { return Result::Error; }
            for (const auto &[name, entry] : json.members()) { out[name] = {entry.get("reason").str(), entry.get("time").num()}; }
            return Result::Ok;
        }

        bool protect(Cloud &cloud, const std::string &game, const std::string &version, const std::string &reason, double now)
        {
            std::map<std::string, ProtectedEntry> entries;
            if (read_protected(cloud, game, entries) == Result::Error) { return false; }
            entries[version] = {reason, now};
            Json json = Json::object();
            for (const auto &[name, entry] : entries)
            {
                Json item = Json::object();
                item.set("reason", entry.reason).set("time", entry.time);
                json.set(name, item);
            }
            return cloud.write(game + "/protected.json", json.dump(true));
        }

        std::vector<std::string> list_versions(Cloud &cloud, const std::string &game)
        {
            std::vector<CloudEntry> entries;
            std::vector<std::string> names;
            if (cloud.list(game + "/versions", entries) != Result::Ok) { return names; }
            for (const CloudEntry &entry : entries)
            {
                if (entry.is_dir && entry.name.find("__") != std::string::npos) { names.push_back(entry.name); }
            }
            std::sort(names.begin(), names.end());
            return names;
        }

        Result read_manifest(Cloud &cloud, const std::string &game, const std::string &version, Manifest &out)
        {
            std::string text;
            const Result result = cloud.read(version_dir(game, version) + "/manifest.json", text);
            if (result != Result::Ok) { return result; }
            Json json;
            if (!Json::parse(text, json) || !json.is_object()) { return Result::Error; }
            out         = {};
            out.version = json.get("version").str();
            out.game    = json.get("game").str();
            out.device  = json.get("device").str();
            out.location = json.get("location").str();
            out.tree    = json.get("tree").str();
            out.bundle  = json.get("bundle").str();
            out.format  = static_cast<int>(json.get("format").num(0));
            out.summary_text     = json.get("summary").get("text").str();
            out.summary_progress = json.get("summary").get("progress").num(-1);
            if (out.format > FORMAT_KNOWN) { return Result::Error; }   // written by a newer app: refuse rather than misread
            // A bundled version always says it is bundled and where it was made (the receiving device decides on conversion from that).
            // A manifest missing either was damaged: refuse it, because guessing "no conversion" would put a wrongly formatted save on a device.
            if (!out.bundle.empty() && (out.format < 2 || out.location.empty())) { return Result::Error; }
            out.time    = json.get("time").num();
            for (const auto &[path, hash] : json.get("files").members()) { out.files[path] = hash.str(); }
            return Result::Ok;
        }

        namespace
        {
            bool write_manifest(Cloud &cloud, const std::string &dir, const Manifest &manifest)
            {
                Json files = Json::object();
                for (const auto &[path, hash] : manifest.files) { files.set(path, hash); }
                Json json = Json::object();
                json.set("version", manifest.version).set("game", manifest.game).set("device", manifest.device)
                    .set("time", manifest.time).set("files", files).set("tree", manifest.tree);
                if (!manifest.location.empty()) { json.set("location", manifest.location); }
                if (!manifest.bundle.empty()) { json.set("bundle", manifest.bundle); }
                if (!manifest.summary_text.empty())
                {
                    Json summary = Json::object();
                    summary.set("text", manifest.summary_text).set("progress", manifest.summary_progress);
                    json.set("summary", summary);
                }
                json.set("format", manifest.bundle.empty() ? 1 : 2);
                // The manifest goes last, so a version without one is known to be an unfinished upload.
                return cloud.write(dir + "/manifest.json", json.dump(true));
            }
        } // namespace

        bool write_version_packed(Cloud &cloud, const std::string &game, const Manifest &manifestIn, const std::string &compressedBundle)
        {
            Manifest manifest = manifestIn;
            manifest.bundle   = "bundle.zlib";
            const std::string dir = version_dir(game, manifest.version);
            if (!cloud.write(dir + "/" + manifest.bundle, compressedBundle)) { return false; }
            return write_manifest(cloud, dir, manifest);
        }

        bool write_version(Cloud &cloud, const std::string &game, const Manifest &manifestIn, const std::map<std::string, std::string> &contents, Codec *codec)
        {
            Manifest manifest = manifestIn;
            const std::string dir = version_dir(game, manifest.version);
            if (codec)
            {
                // One compressed file per version: one upload instead of one per save file (each costs a round trip).
                std::string packed;
                for (const auto &[path, data] : contents) { packed += path + "\n" + std::to_string(data.size()) + "\n" + data; }
                std::string compressed;
                if (codec->deflate(packed, compressed))
                {
                    manifest.bundle = "bundle.zlib";
                    if (!cloud.write(dir + "/" + manifest.bundle, compressed)) { return false; }
                }
            }
            if (manifest.bundle.empty())
            {
                for (const auto &[path, data] : contents)
                {
                    if (!cloud.write(dir + "/" + path, data)) { return false; }
                }
            }
            return write_manifest(cloud, dir, manifest);
        }

        bool read_version_files(Cloud &cloud, const std::string &game, const Manifest &manifest, std::map<std::string, std::string> &out, std::string &error, Codec *codec)
        {
            std::map<std::string, std::string> collected;
            if (!manifest.bundle.empty())
            {
                if (!codec) { error = "this version uses compression that this device does not support"; return false; }
                std::string compressed, packed;
                if (cloud.read(version_dir(game, manifest.version) + "/" + manifest.bundle, compressed) != Result::Ok) { error = "missing on the cloud: " + manifest.bundle; return false; }
                if (!codec->inflate(compressed, packed)) { error = "the version's bundle is damaged"; return false; }
                size_t pos = 0;
                while (pos < packed.size())
                {
                    const size_t nl1 = packed.find('\n', pos);
                    if (nl1 == std::string::npos) { error = "the version's bundle is damaged"; return false; }
                    const size_t nl2 = packed.find('\n', nl1 + 1);
                    if (nl2 == std::string::npos) { error = "the version's bundle is damaged"; return false; }
                    const std::string path = packed.substr(pos, nl1 - pos);
                    size_t size = 0;
                    for (size_t i = nl1 + 1; i < nl2; ++i) { if (packed[i] < '0' || packed[i] > '9') { error = "the version's bundle is damaged"; return false; } size = size * 10 + static_cast<size_t>(packed[i] - '0'); }
                    if (nl2 + 1 + size > packed.size()) { error = "the version's bundle is damaged"; return false; }
                    if (!is_safe_relative_path(path)) { error = "the version contains an unsafe path: " + path; return false; }
                    collected[path] = packed.substr(nl2 + 1, size);
                    pos = nl2 + 1 + size;
                }
                for (const auto &[path, hash] : manifest.files)
                {
                    auto found = collected.find(path);
                    if (found == collected.end()) { error = "missing in the bundle: " + path; return false; }
                    if (sha256_hex(found->second) != hash) { error = "does not match its manifest: " + path; return false; }
                }
                if (collected.size() != manifest.files.size()) { error = "the bundle has files the manifest does not list"; return false; }
                out = std::move(collected);
                return true;
            }
            for (const auto &[path, hash] : manifest.files)
            {
                if (!is_safe_relative_path(path)) { error = "the version contains an unsafe path: " + path; return false; }
                std::string data;
                if (cloud.read(version_dir(game, manifest.version) + "/" + path, data) != Result::Ok) { error = "missing on the cloud: " + path; return false; }
                if (sha256_hex(data) != hash) { error = "does not match its manifest: " + path; return false; }
                collected[path] = std::move(data);
            }
            out = std::move(collected);
            return true;
        }

        bool remove_version(Cloud &cloud, const std::string &game, const std::string &version) { return cloud.remove(version_dir(game, version)); }
    } // namespace layout
} // namespace gss
