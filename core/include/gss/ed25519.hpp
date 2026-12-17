// Ed25519 signatures (RFC 8032), used to check that an update was published by the owner of the private key.
// A small portable implementation after the public-domain TweetNaCl; tested against the RFC test vectors and OpenSSL.
#pragma once
#include <cstdint>
#include <string>

namespace gss
{
    /// SHA-512 of the bytes; 64 raw bytes.
    std::string sha512(const std::string &data);

    /// Public key and 64-byte secret key (seed followed by public key) from a 32-byte seed.
    void ed25519_keypair(const uint8_t seed[32], uint8_t publicKey[32], uint8_t secretKey[64]);
    void ed25519_sign(const uint8_t secretKey[64], const std::string &message, uint8_t signature[64]);
    /// True only if `signature` is a valid signature of `message` under `publicKey`.
    bool ed25519_verify(const uint8_t publicKey[32], const std::string &message, const uint8_t signature[64]);

    std::string to_hex(const uint8_t *data, size_t size);
    /// False if the text is not exactly `bytes` bytes of hex.
    bool from_hex(const std::string &text, uint8_t *out, size_t bytes);
} // namespace gss
