// SHA-256, self-contained so the core needs no crypto library on any platform.
#pragma once
#include <cstddef>
#include <string>

namespace gss
{
    /// @brief Returns the lowercase hex SHA-256 of the data.
    std::string sha256_hex(const std::string &data);

    /// The same hash, fed in pieces, for data too big to hold at once.
    class Sha256
    {
        public:
            Sha256();
            void update(const char *data, size_t size);
            /// Finishes and returns the hex digest. The object cannot be used again after this.
            std::string hex();

        private:
            unsigned state[8];
            unsigned char buffer[64];
            size_t used{0};
            unsigned long long total{0};
    };
} // namespace gss
