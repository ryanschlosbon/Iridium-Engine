#include "utils/Sha256.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <bcrypt.h>
#endif

// M7.9.2b: SHA-256 is on every cook's serial path (section checksums, the
// payload and artifact hashes, DDC stores, receipts and verification). On
// Windows it runs through CNG, which uses the CPU's SHA extensions where
// present; elsewhere a portable implementation hashes in place. SHA-256 is
// exactly specified, so the digests never depend on the path taken. Files are
// hashed in fixed-size reads instead of being loaded whole.

namespace Iridium {

    namespace {

        using Digest = std::array<uint8_t, 32>;

#if defined(_WIN32)

        void checkStatus(NTSTATUS status, const char* call) {
            if (!BCRYPT_SUCCESS(status)) {
                throw std::runtime_error(std::string("SHA-256: ") + call +
                    " failed.");
            }
        }

        // One provider for the process. CNG algorithm handles are safe to share
        // across threads for creating hash objects.
        BCRYPT_ALG_HANDLE sha256Provider() {
            static const BCRYPT_ALG_HANDLE provider = [] {
                BCRYPT_ALG_HANDLE handle = nullptr;
                checkStatus(BCryptOpenAlgorithmProvider(&handle,
                    BCRYPT_SHA256_ALGORITHM, nullptr, 0),
                    "BCryptOpenAlgorithmProvider");
                return handle;
            }();
            return provider;
        }

        class Sha256Stream {
        public:
            Sha256Stream() {
                checkStatus(BCryptCreateHash(sha256Provider(), &hash_,
                    nullptr, 0, nullptr, 0, 0), "BCryptCreateHash");
            }
            ~Sha256Stream() {
                if (hash_ != nullptr) BCryptDestroyHash(hash_);
            }
            Sha256Stream(const Sha256Stream&) = delete;
            Sha256Stream& operator=(const Sha256Stream&) = delete;

            void update(const std::byte* data, size_t size) {
                // CNG takes ULONG lengths.
                constexpr size_t MaxChunk = size_t{ 1 } << 30;
                while (size > 0) {
                    const size_t chunk = (std::min)(size, MaxChunk);
                    checkStatus(BCryptHashData(hash_,
                        reinterpret_cast<PUCHAR>(const_cast<std::byte*>(data)),
                        static_cast<ULONG>(chunk), 0), "BCryptHashData");
                    data += chunk;
                    size -= chunk;
                }
            }

            Digest finish() {
                Digest digest{};
                checkStatus(BCryptFinishHash(hash_, digest.data(),
                    static_cast<ULONG>(digest.size()), 0), "BCryptFinishHash");
                return digest;
            }

        private:
            BCRYPT_HASH_HANDLE hash_ = nullptr;
        };

#else

        constexpr std::array<uint32_t, 64> RoundConstants{
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
            0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
            0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
            0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
            0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
            0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
            0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
            0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
            0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
        };

        uint32_t loadBigEndian(const uint8_t* bytes) noexcept {
            return (static_cast<uint32_t>(bytes[0]) << 24) |
                (static_cast<uint32_t>(bytes[1]) << 16) |
                (static_cast<uint32_t>(bytes[2]) << 8) |
                static_cast<uint32_t>(bytes[3]);
        }

        void compressBlock(std::array<uint32_t, 8>& state,
            const uint8_t* block) noexcept {
            std::array<uint32_t, 64> words{};
            for (size_t index = 0; index < 16; ++index) {
                words[index] = loadBigEndian(block + index * 4);
            }
            for (size_t index = 16; index < words.size(); ++index) {
                const uint32_t s0 = std::rotr(words[index - 15], 7) ^
                    std::rotr(words[index - 15], 18) ^ (words[index - 15] >> 3);
                const uint32_t s1 = std::rotr(words[index - 2], 17) ^
                    std::rotr(words[index - 2], 19) ^ (words[index - 2] >> 10);
                words[index] = words[index - 16] + s0 + words[index - 7] + s1;
            }
            uint32_t a = state[0];
            uint32_t b = state[1];
            uint32_t c = state[2];
            uint32_t d = state[3];
            uint32_t e = state[4];
            uint32_t f = state[5];
            uint32_t g = state[6];
            uint32_t h = state[7];
            for (size_t index = 0; index < words.size(); ++index) {
                const uint32_t sum1 = std::rotr(e, 6) ^ std::rotr(e, 11) ^
                    std::rotr(e, 25);
                const uint32_t choice = (e & f) ^ (~e & g);
                const uint32_t temporary1 = h + sum1 + choice +
                    RoundConstants[index] + words[index];
                const uint32_t sum0 = std::rotr(a, 2) ^ std::rotr(a, 13) ^
                    std::rotr(a, 22);
                const uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
                const uint32_t temporary2 = sum0 + majority;
                h = g;
                g = f;
                f = e;
                e = d + temporary1;
                d = c;
                c = b;
                b = a;
                a = temporary1 + temporary2;
            }
            state[0] += a;
            state[1] += b;
            state[2] += c;
            state[3] += d;
            state[4] += e;
            state[5] += f;
            state[6] += g;
            state[7] += h;
        }

        class Sha256Stream {
        public:
            void update(const std::byte* data, size_t size) {
                const auto* bytes = reinterpret_cast<const uint8_t*>(data);
                length_ += size;
                if (buffered_ != 0) {
                    const size_t take = (std::min)(size, buffer_.size() - buffered_);
                    std::memcpy(buffer_.data() + buffered_, bytes, take);
                    buffered_ += take;
                    bytes += take;
                    size -= take;
                    if (buffered_ < buffer_.size()) return;
                    compressBlock(state_, buffer_.data());
                    buffered_ = 0;
                }
                for (; size >= buffer_.size(); bytes += buffer_.size(),
                        size -= buffer_.size()) {
                    compressBlock(state_, bytes);
                }
                std::memcpy(buffer_.data(), bytes, size);
                buffered_ = size;
            }

            Digest finish() {
                const uint64_t bitLength = length_ * 8u;
                buffer_[buffered_++] = 0x80;
                if (buffered_ > 56) {
                    std::fill(buffer_.begin() + buffered_, buffer_.end(), uint8_t{ 0 });
                    compressBlock(state_, buffer_.data());
                    buffered_ = 0;
                }
                std::fill(buffer_.begin() + buffered_, buffer_.begin() + 56, uint8_t{ 0 });
                for (size_t index = 0; index < 8; ++index) {
                    buffer_[56 + index] =
                        static_cast<uint8_t>(bitLength >> (56 - index * 8));
                }
                compressBlock(state_, buffer_.data());
                Digest digest{};
                for (size_t word = 0; word < state_.size(); ++word) {
                    for (size_t index = 0; index < 4; ++index) {
                        digest[word * 4 + index] =
                            static_cast<uint8_t>(state_[word] >> (24 - index * 8));
                    }
                }
                return digest;
            }

        private:
            std::array<uint32_t, 8> state_{
                0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
            };
            std::array<uint8_t, 64> buffer_{};
            size_t buffered_ = 0;
            uint64_t length_ = 0;
        };

#endif

        std::string hexDigest(const Digest& digest) {
            constexpr char Hex[] = "0123456789abcdef";
            std::string text(digest.size() * 2, '0');
            for (size_t index = 0; index < digest.size(); ++index) {
                text[index * 2] = Hex[digest[index] >> 4];
                text[index * 2 + 1] = Hex[digest[index] & 0x0f];
            }
            return text;
        }

    } // namespace

    std::string sha256(std::span<const std::byte> bytes) {
        Sha256Stream stream;
        stream.update(bytes.data(), bytes.size());
        return hexDigest(stream.finish());
    }

    std::string sha256File(const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary);
        if (!input) throw std::runtime_error("Failed to open file for hashing: " + path.string());
        Sha256Stream stream;
        std::vector<std::byte> buffer(size_t{ 4 } << 20);
        while (input) {
            input.read(reinterpret_cast<char*>(buffer.data()),
                static_cast<std::streamsize>(buffer.size()));
            const std::streamsize read = input.gcount();
            if (read > 0) stream.update(buffer.data(), static_cast<size_t>(read));
        }
        if (input.bad()) {
            throw std::runtime_error("Failed to read file for hashing: " + path.string());
        }
        return hexDigest(stream.finish());
    }

} // namespace Iridium
