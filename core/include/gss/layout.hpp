// How a game is stored on the cloud. Matches the Python prototype's layout exactly:
//   <game>/latest.json                       pointer to the newest version
//   <game>/protected.json                    versions kept out of pruning (the losing side of a conflict, restores)
//   <game>/versions/<device>__<stamp>/       one folder per upload: the save files plus manifest.json
#pragma once
#include "gss/cloud.hpp"
#include "gss/json.hpp"

#include <map>
#include <string>
#include <vector>

namespace gss
{
    struct Pointer
    {
        std::string version;
        std::string device;
        std::string tree;     // fingerprint of the version's files
        double time{};
        int count{};
        bool restored{};
        std::string summary_text;     // how far the save has got ("Espresso, Winter, day 6, year 1, 32.3 h"), "" if the recipe has no summary
        double summary_progress{-1};
        uint64_t bytes{}, stored{};   // Carryover's layout only: the size of the files, and what they take in the cloud (0 if that is the same)
    };

    constexpr int FORMAT_KNOWN = 2;

    struct Manifest
    {
        std::string version;
        std::string game;
        std::string device;
        std::string location;   // recipe location id the files came from (their native format); "" for older versions
        std::string tree;
        double time{};
        std::map<std::string, std::string> files;  // path -> sha256
        std::string summary_text;
        double summary_progress{-1};
        int format{0};          // 0 = written before versioning, 1 = one file per save file, 2 = bundled; newer than FORMAT_KNOWN means a newer app wrote it
        std::string bundle;     // name of the one compressed file holding every save file; "" = one cloud file per save file (older versions)
    };

    struct ProtectedEntry
    {
        std::string reason;
        double time{};
    };

    namespace layout
    {
        std::string game_dir(const std::string &game);
        std::string version_dir(const std::string &game, const std::string &version);

        Result read_pointer(Cloud &cloud, const std::string &game, Pointer &out);
        bool write_pointer(Cloud &cloud, const std::string &game, const Pointer &pointer);

        Result read_protected(Cloud &cloud, const std::string &game, std::map<std::string, ProtectedEntry> &out);
        bool protect(Cloud &cloud, const std::string &game, const std::string &version, const std::string &reason, double now);

        /// Version folder names, oldest first within a device because the stamp sorts as time.
        std::vector<std::string> list_versions(Cloud &cloud, const std::string &game);

        Result read_manifest(Cloud &cloud, const std::string &game, const std::string &version, Manifest &out);
        /// Writes a version whose files are already packed into one compressed bundle (see pack_bundle).
        bool write_version_packed(Cloud &cloud, const std::string &game, const Manifest &manifest, const std::string &compressedBundle);
        bool write_version(Cloud &cloud, const std::string &game, const Manifest &manifest, const std::map<std::string, std::string> &contents, Codec *codec = nullptr);
        /// Reads every file of a version and checks its hash against the manifest. Nothing is returned if any check fails.
        bool read_version_files(Cloud &cloud, const std::string &game, const Manifest &manifest, std::map<std::string, std::string> &out, std::string &error, Codec *codec = nullptr);
        bool remove_version(Cloud &cloud, const std::string &game, const std::string &version);
    } // namespace layout
} // namespace gss
