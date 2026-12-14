// Unit tests for Iridium::sha256 / sha256File (iridium_core). M7.9.2b moved the
// shipped path to CNG on Windows (streaming, no input copy). Digests are pinned
// by the FIPS 180-2 vectors and, for every length around the block and padding
// boundaries, by the pre-M7.9.2b implementation kept here as the reference.
#include "utils/Sha256.h"

#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <exception>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

    using namespace Iridium;

    #define CHECK(condition) \
        do { \
            if (!(condition)) { \
                std::cerr << "  check failed: " #condition " (line " << __LINE__ << ")\n"; \
                return false; \
            } \
        } while (false)

    // The implementation Iridium shipped before M7.9.2b, unchanged in logic.
    std::string referenceSha256(std::span<const std::byte> bytes) {
        constexpr std::array<uint32_t, 64> K{
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
            0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
            0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
            0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
            0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
            0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
            0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
            0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
            0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
        };
        std::vector<uint8_t> message;
        for (const std::byte value : bytes) message.push_back(std::to_integer<uint8_t>(value));
        const uint64_t bitLength = static_cast<uint64_t>(message.size()) * 8;
        message.push_back(0x80);
        while ((message.size() % 64) != 56) message.push_back(0);
        for (int shift = 56; shift >= 0; shift -= 8) {
            message.push_back(static_cast<uint8_t>(bitLength >> shift));
        }
        std::array<uint32_t, 8> state{
            0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
            0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
        };
        std::array<uint32_t, 64> w{};
        for (size_t block = 0; block < message.size(); block += 64) {
            for (size_t i = 0; i < 16; ++i) {
                const uint8_t* p = message.data() + block + i * 4;
                w[i] = (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
                    (uint32_t(p[2]) << 8) | uint32_t(p[3]);
            }
            for (size_t i = 16; i < 64; ++i) {
                const uint32_t s0 = std::rotr(w[i - 15], 7) ^ std::rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
                const uint32_t s1 = std::rotr(w[i - 2], 17) ^ std::rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
                w[i] = w[i - 16] + s0 + w[i - 7] + s1;
            }
            uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
            uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
            for (size_t i = 0; i < 64; ++i) {
                const uint32_t t1 = h + (std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25)) +
                    ((e & f) ^ (~e & g)) + K[i] + w[i];
                const uint32_t t2 = (std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22)) +
                    ((a & b) ^ (a & c) ^ (b & c));
                h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
            }
            state[0] += a; state[1] += b; state[2] += c; state[3] += d;
            state[4] += e; state[5] += f; state[6] += g; state[7] += h;
        }
        std::ostringstream result;
        result << std::hex << std::setfill('0');
        for (const uint32_t value : state) result << std::setw(8) << value;
        return result.str();
    }

    std::span<const std::byte> asBytes(std::string_view text) {
        return { reinterpret_cast<const std::byte*>(text.data()), text.size() };
    }

    std::vector<std::byte> patternBytes(size_t size, uint32_t seed) {
        std::vector<std::byte> bytes(size);
        uint32_t x = seed * 2654435761u + 1u;
        for (std::byte& value : bytes) {
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            value = static_cast<std::byte>(x >> 24);
        }
        return bytes;
    }

    bool testKnownVectors() {
        CHECK(sha256({}) ==
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
        CHECK(sha256(asBytes("abc")) ==
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        CHECK(sha256(asBytes("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")) ==
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
        const std::string million(1'000'000, 'a');
        CHECK(sha256(asBytes(million)) ==
            "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
        return true;
    }

    bool testMatchesReferenceAtEveryBoundary() {
        // Every length through four blocks covers the one- and two-block
        // padding cases and every partial-block tail.
        for (size_t size = 0; size <= 256; ++size) {
            const std::vector<std::byte> bytes = patternBytes(size, static_cast<uint32_t>(size));
            if (sha256(bytes) != referenceSha256(bytes)) {
                std::cerr << "  mismatch at length " << size << '\n';
                return false;
            }
        }
        for (const size_t size : { size_t{ 4095 }, size_t{ 65536 }, size_t{ 1'000'003 } }) {
            const std::vector<std::byte> bytes = patternBytes(size, 7u);
            CHECK(sha256(bytes) == referenceSha256(bytes));
        }
        return true;
    }

    bool testFileMatchesBytes() {
        static std::atomic<uint32_t> counter{ 0 };
        const std::filesystem::path path = std::filesystem::temp_directory_path() /
            ("iridium-sha256-" + std::to_string(std::chrono::steady_clock::now()
                .time_since_epoch().count()) + "-" + std::to_string(counter++) + ".bin");
        // Larger than one read so the streaming file path crosses a chunk edge.
        const std::vector<std::byte> bytes = patternBytes((size_t{ 9 } << 20) + 13, 11u);
        {
            std::ofstream output(path, std::ios::binary);
            output.write(reinterpret_cast<const char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
        }
        const std::string fileHash = sha256File(path);
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
        CHECK(fileHash == sha256(bytes));
        CHECK(fileHash == referenceSha256(bytes));
        bool threw = false;
        try {
            (void)sha256File(path);
        }
        catch (const std::exception&) {
            threw = true;
        }
        CHECK(threw);
        return true;
    }

} // namespace

int main() {
    struct TestCase {
        const char* name;
        bool (*run)();
    };

    constexpr TestCase tests[] = {
        { "FIPS 180-2 vectors", testKnownVectors },
        { "Matches the reference at every block boundary", testMatchesReferenceAtEveryBoundary },
        { "File hashing streams to the same digest", testFileMatchesBytes },
    };

    size_t failures = 0;
    for (const TestCase& test : tests) {
        try {
            if (test.run()) {
                std::cout << "[PASS] " << test.name << '\n';
            }
            else {
                ++failures;
                std::cerr << "[FAIL] " << test.name << '\n';
            }
        }
        catch (const std::exception& exception) {
            ++failures;
            std::cerr << "[FAIL] " << test.name << ": " << exception.what() << '\n';
        }
    }

    constexpr size_t testCount = sizeof(tests) / sizeof(tests[0]);
    std::cout << testCount - failures << '/' << testCount << " tests passed\n";
    return failures == 0 ? 0 : 1;
}
