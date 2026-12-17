// Self-updating through the user's own cloud. A publisher (the owner's Mac) uploads signed releases into "_updates" next to the game
// folders; every device checks that folder, verifies the signature with the public key built into the app, and installs what is newer.
//
//   _updates/release.json            version, notes, the oldest version still allowed to sync, and each package's file name, size and SHA-256
//   _updates/release.sig             Ed25519 signature (hex) over the exact bytes of release.json
//   _updates/<version>/<key>.gsu     one package per kind of install ("mac", "handheld-arm64", "switch-app", "switch-overlay", "switch-job", "recipes")
//
// Nothing here installs anything: that is the shell's job, with a list of files from unpack_update().
#pragma once
#include "gss/adapters.hpp"
#include "gss/cloud.hpp"

#include <map>
#include <string>
#include <vector>

namespace gss
{
    struct PackageInfo
    {
        std::string key;      // "mac", "handheld-arm64", "switch-app", ...
        std::string file;     // file name inside _updates/<version>/
        std::string sha256;   // of the .gsu file
        uint64_t size{};
    };

    struct Release
    {
        std::string version;
        std::string notes;
        std::string min_version;     // devices older than this must update before they sync (a newer save format may be in use)
        double published{};
        std::map<std::string, PackageInfo> packages;
    };

    /// One file of an update package.
    struct PackFile
    {
        std::string path;   // relative, '/' separators, no ".."
        int mode{0644};
        std::string data;
    };

    std::string pack_update(Codec &codec, const std::vector<PackFile> &files);
    /// Checks every path, caps the number and the total size, and refuses anything damaged. Files come back only if all of it is good.
    bool unpack_update(Codec &codec, const std::string &package, std::vector<PackFile> &out, std::string &error);

    constexpr const char *UPDATE_DIR = "_updates";

    /// Publishing (the owner's machine): packages first, then release.json, then release.sig last, so a device never sees a release whose
    /// files are not there yet.
    bool publish_release(Cloud &cloud, Release release, const std::map<std::string, std::string> &packageBytes, const uint8_t secretKey[64], std::string &error);

    enum class UpdateState { NoChannel, UpToDate, Available, Invalid, Error };
    struct UpdateCheck
    {
        UpdateState state{UpdateState::NoChannel};
        Release release;           // valid for UpToDate and Available
        bool required{false};      // this device is older than the release's min_version: syncing must wait for the update
        std::string message;       // plain words, for the Invalid and Error cases
    };
    /// Reads and verifies the release. Only a release signed by `publicKey` counts; one that is not newer than `currentVersion` is UpToDate.
    UpdateCheck check_for_update(Cloud &cloud, const uint8_t publicKey[32], const std::string &currentVersion);

    /// Downloads one package of a verified release and checks its size and SHA-256 against the release.
    bool fetch_package(Cloud &cloud, const Release &release, const std::string &key, std::string &bytes, std::string &error);

    /// The public key built into this app (all zeros until a key is generated: updates are then off). Returns false if there is none.
    bool built_in_update_key(uint8_t out[32]);
} // namespace gss
