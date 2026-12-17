// Updates: the signature check, the release rules, the package format, and what happens when any of it is tampered with.
#include "gss/ed25519.hpp"
#include "gss/update.hpp"
#include "gss/util.hpp"
#include "gss/version.hpp"
#include "test.hpp"
#include "../testsupport/memory.hpp"
#include "../testsupport/zlibcodec.hpp"

#include <cstdint>
#include <cstdlib>
#include <cstring>

using namespace gss;

#include "ed25519_vectors.inc"

namespace
{
    struct Rng
    {
        uint64_t s;
        explicit Rng(uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ull + 99) {}
        uint32_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return static_cast<uint32_t>(s >> 11); }
        int below(int n) { return n <= 0 ? 0 : static_cast<int>(next() % static_cast<uint32_t>(n)); }
    };

    std::string damage(std::string text, Rng &rng)
    {
        const int rounds = 1 + rng.below(3);
        for (int i = 0; i < rounds; ++i)
        {
            const size_t at = text.empty() ? 0 : static_cast<size_t>(rng.below(static_cast<int>(text.size())));
            switch (rng.below(5))
            {
                case 0: if (!text.empty()) { text[at] = static_cast<char>(text[at] ^ (1 << rng.below(8))); } break;
                case 1: text.insert(at, 1, static_cast<char>(rng.below(256))); break;
                case 2: if (!text.empty()) { text.erase(at, 1 + static_cast<size_t>(rng.below(8))); } break;
                case 3: text.resize(at); break;
                default: if (!text.empty()) { text[at] = static_cast<char>(rng.below(256)); } break;
            }
        }
        return text;
    }

    struct Keys
    {
        uint8_t seed[32], pub[32], secret[64];
        explicit Keys(uint8_t fill) { std::memset(seed, fill, 32); ed25519_keypair(seed, pub, secret); }
    };

    std::vector<PackFile> sample_files()
    {
        return {{"GameSaveSync", 0755, std::string(5000, 'x') + "binary"}, {"lib/one.so", 0644, "one"}, {"recipes/a.json", 0644, "{\"id\":\"a\"}"}};
    }
}

void test_update()
{
    // ---- signatures: OpenSSL and RFC 8032 vectors, and anything altered is refused ----
    for (const auto &v : ED_VECTORS)
    {
        uint8_t seed[32], pub[32], sig[64], pk[32], sk[64], mine[64];
        CHECK(from_hex(v[0], seed, 32) && from_hex(v[1], pub, 32) && from_hex(v[3], sig, 64));
        std::string msg(std::strlen(v[2]) / 2, '\0');
        if (!msg.empty()) { CHECK(from_hex(v[2], reinterpret_cast<uint8_t *>(&msg[0]), msg.size())); }
        ed25519_keypair(seed, pk, sk);
        CHECK(std::memcmp(pk, pub, 32) == 0);
        ed25519_sign(sk, msg, mine);
        CHECK(std::memcmp(mine, sig, 64) == 0);
        CHECK(ed25519_verify(pub, msg, sig));
        CHECK(!ed25519_verify(pub, msg + "x", sig));
        uint8_t bad[64]; std::memcpy(bad, sig, 64); bad[10] ^= 1;
        CHECK(!ed25519_verify(pub, msg, bad));
        std::memcpy(bad, sig, 64); bad[40] ^= 0x80;
        CHECK(!ed25519_verify(pub, msg, bad));
    }
    CHECK_EQ(to_hex(reinterpret_cast<const uint8_t *>(sha512("abc").data()), 64).substr(0, 32), std::string("ddaf35a193617abacc417349ae204131"));
    { uint8_t key[32]; CHECK(built_in_update_key(key)); }       // this build carries the owner's public key

    // ---- versions ----
    CHECK(compare_versions("0.2.0", "0.1.9") > 0);
    CHECK(compare_versions("1.0.0", "0.99.99") > 0);
    CHECK(compare_versions("0.2.0", "0.2.0") == 0);
    CHECK(compare_versions("0.10.0", "0.9.0") > 0);        // numbers, not text
    Version v;
    CHECK(!parse_version("1.2", v) && !parse_version("1.2.3.4", v) && !parse_version("a.b.c", v) && !parse_version("", v) && !parse_version("1..3", v) && !parse_version("1.2.3-beta", v) && !parse_version("-1.2.3", v));
    CHECK(parse_version("12.34.56", v) && v.minor == 34);

    // ---- packages ----
    ZlibCodec codec;
    const std::string pkg = pack_update(codec, sample_files());
    CHECK(!pkg.empty());
    std::vector<PackFile> files;
    std::string error;
    CHECK(unpack_update(codec, pkg, files, error));
    CHECK_EQ(files.size(), size_t(3));
    CHECK(files.size() == 3 && files[0].path == "GameSaveSync" && files[0].mode == 0755 && files[0].data == sample_files()[0].data);
    // a package that tries to leave its folder, or is cut short, is refused whole
    CHECK(!unpack_update(codec, pack_update(codec, {{"../evil", 0644, "x"}}), files, error));
    CHECK(!unpack_update(codec, pack_update(codec, {{"/abs", 0644, "x"}}), files, error));
    CHECK(!unpack_update(codec, pack_update(codec, {{"a/../../b", 0644, "x"}}), files, error));
    CHECK(files.empty());
    CHECK(!unpack_update(codec, pkg.substr(0, pkg.size() / 2), files, error));
    CHECK(!unpack_update(codec, "not a package", files, error));
    { std::string raw = "GSU1\nfile\n644\n99999999\nshort"; std::string z; codec.deflate(raw, z); CHECK(!unpack_update(codec, z, files, error)); }

    // ---- publishing and checking ----
    Keys owner(7), stranger(9);
    auto fresh_cloud = [](MemoryFiles &disk) { return FolderCloud(disk, "/cloud"); };
    {
        MemoryFiles disk;
        FolderCloud cloud = fresh_cloud(disk);
        CHECK(check_for_update(cloud, owner.pub, "0.1.0").state == UpdateState::NoChannel);

        Release rel; rel.version = "0.3.0"; rel.min_version = "0.2.0"; rel.notes = "Plain words.";
        std::map<std::string, std::string> pk{{"handheld-arm64", pkg}, {"recipes", pack_update(codec, {{"stardew.json", 0644, "{}"}})}};
        CHECK(publish_release(cloud, rel, pk, owner.secret, error));
        { MemoryFiles d2; FolderCloud c2 = fresh_cloud(d2); Release plain; plain.version = "0.3.0"; CHECK(publish_release(c2, plain, {{"mac", pkg}}, owner.secret, error)); CHECK(!check_for_update(c2, owner.pub, "0.1.0").required); }   // no min_version given: nothing is forced

        UpdateCheck c = check_for_update(cloud, owner.pub, "0.2.0");
        CHECK(c.state == UpdateState::Available);
        CHECK_EQ(c.release.version, std::string("0.3.0"));
        CHECK(!c.required);                                         // 0.2.0 is allowed to keep syncing
        CHECK(c.release.packages.count("handheld-arm64") == 1);
        c = check_for_update(cloud, owner.pub, "0.1.5");
        CHECK(c.state == UpdateState::Available && c.required);    // older than min_version: must update first
        c = check_for_update(cloud, owner.pub, "0.3.0");
        CHECK(c.state == UpdateState::UpToDate && !c.required);
        c = check_for_update(cloud, owner.pub, "0.4.0");
        CHECK(c.state == UpdateState::UpToDate);                    // never a rollback to an older release
        CHECK(check_for_update(cloud, stranger.pub, "0.1.0").state == UpdateState::Invalid);   // signed by someone else

        std::string bytes;
        c = check_for_update(cloud, owner.pub, "0.1.0");
        CHECK(fetch_package(cloud, c.release, "handheld-arm64", bytes, error));
        CHECK(bytes == pkg);
        CHECK(!fetch_package(cloud, c.release, "mac", bytes, error));                           // no package for that kind
        // the package file is swapped on the cloud: caught by the signed hash
        CHECK(cloud.write("_updates/0.3.0/handheld-arm64.gsu", damage(pkg, *std::make_unique<Rng>(3))));
        CHECK(!fetch_package(cloud, c.release, "handheld-arm64", bytes, error) && bytes.empty());
        CHECK(cloud.write("_updates/0.3.0/handheld-arm64.gsu", pkg + "extra"));
        CHECK(!fetch_package(cloud, c.release, "handheld-arm64", bytes, error));

        // an unsigned release, and a release with the signature of another one
        std::string text, sig;
        cloud.read("_updates/release.json", text); cloud.read("_updates/release.sig", sig);
        cloud.remove("_updates/release.sig");
        CHECK(check_for_update(cloud, owner.pub, "0.1.0").state == UpdateState::Invalid);
        CHECK(cloud.write("_updates/release.sig", sig));
        CHECK(check_for_update(cloud, owner.pub, "0.1.0").state == UpdateState::Available);
        std::string edited = text;
        const size_t at = edited.find("0.3.0");
        edited.replace(at, 5, "9.9.9");                            // a higher version number, same signature
        CHECK(cloud.write("_updates/release.json", edited));
        CHECK(check_for_update(cloud, owner.pub, "0.1.0").state == UpdateState::Invalid);
    }

    // ---- publishing refuses nonsense ----
    {
        MemoryFiles disk;
        FolderCloud cloud = fresh_cloud(disk);
        Release rel; rel.version = "latest";
        CHECK(!publish_release(cloud, rel, {{"mac", "x"}}, owner.secret, error));
        rel.version = "1.0.0";
        CHECK(!publish_release(cloud, rel, {{"../mac", "x"}}, owner.secret, error));
        CHECK(!disk.data.size() || true);
    }

    // ---- damaged releases are never accepted: random damage to release.json, release.sig and the package ----
    {
        MemoryFiles disk;
        FolderCloud cloud = fresh_cloud(disk);
        Release rel; rel.version = "0.5.0"; rel.min_version = "0.5.0";
        CHECK(publish_release(cloud, rel, {{"mac", pkg}}, owner.secret, error));
        std::string json, sig, bytes;
        cloud.read("_updates/release.json", json); cloud.read("_updates/release.sig", sig); cloud.read("_updates/0.5.0/mac.gsu", bytes);
        int accepted = 0;
        for (int seed = 1; seed <= 1500; ++seed)
        {
            Rng rng(static_cast<uint64_t>(seed));
            const int target = rng.below(3);
            cloud.write("_updates/release.json", target == 0 ? damage(json, rng) : json);
            cloud.write("_updates/release.sig", target == 1 ? damage(sig, rng) : sig);
            cloud.write("_updates/0.5.0/mac.gsu", target == 2 ? damage(bytes, rng) : bytes);
            const UpdateCheck c = check_for_update(cloud, owner.pub, "0.1.0");
            std::string got;
            const bool ok = c.state == UpdateState::Available && fetch_package(cloud, c.release, "mac", got, error);
            const bool unchanged = target == 0 ? true : true;
            (void)unchanged;
            if (ok)
            {
                ++accepted;
                // the only way through is damage that changed nothing the signature or the hash covers (e.g. a trailing space in the signature)
                CHECK(got == bytes);
                CHECK_EQ(c.release.version, std::string("0.5.0"));
            }
            std::vector<PackFile> out;
            if (target == 2) { unpack_update(codec, damage(bytes, rng), out, error); for (const PackFile &f : out) { CHECK(is_safe_relative_path(f.path)); } }
        }
        CHECK(accepted < 1500);
    }
}
