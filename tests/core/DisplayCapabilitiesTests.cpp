// M9c C3: EDID HDR static metadata parsing (CTA-861.3). Synthetic EDIDs only (a real
// EDID carries the monitor's serial number); the HDR bytes match the owner's monitor
// over DisplayPort ([5, 1, 138, 79, 2] -> 993.5 / 276.8 / 0.00061 nits).
#include "platform/DisplayCapabilities.h"

#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <vector>

namespace {

#define CHECK(value) do { if (!(value)) { std::cerr << "check failed at " \
    << __LINE__ << ": " #value "\n"; return false; } } while (false)

    [[nodiscard]] bool near(float a, float b, float tolerance) {
        return std::abs(a - b) <= tolerance;
    }

    // A base block with a product-name descriptor and one CTA-861 extension holding
    // the given data blocks.
    std::vector<uint8_t> makeEdid(const std::vector<uint8_t>& dataBlocks) {
        std::vector<uint8_t> edid(256, 0);
        const uint8_t header[8]{ 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
        std::memcpy(edid.data(), header, 8);
        // Descriptor 2 (offset 72): display product name "TEST OLED".
        const char name[] = "TEST OLED\n   ";
        edid[72] = edid[73] = edid[74] = 0;
        edid[75] = 0xFC;
        std::memcpy(edid.data() + 77, name, 13);
        edid[126] = 1;   // one extension
        uint8_t* cta = edid.data() + 128;
        cta[0] = 0x02;
        cta[1] = 0x03;
        cta[2] = static_cast<uint8_t>(4 + dataBlocks.size());   // DTD offset
        std::memcpy(cta + 4, dataBlocks.data(), dataBlocks.size());
        return edid;
    }

    bool parsesHdrStaticMetadata() {
        // A video block (tag 2, 2 bytes) before the HDR block exercises the walk.
        const std::vector<uint8_t> blocks{ 0x42, 0x10, 0x04,
            0xE6, 0x06, 0x05, 0x01, 138, 79, 2 };   // tag 7, length 6, ext tag 6
        const auto edid = makeEdid(blocks);
        const auto hdr = Iridium::Platform::parseEdidHdrMetadata(edid.data(), edid.size());
        CHECK(hdr.present);
        CHECK(hdr.monitorName == "TEST OLED");
        CHECK(near(hdr.maxLuminanceNits, 993.5f, 0.1f));
        CHECK(near(hdr.maxFrameAverageNits, 276.8f, 0.1f));
        CHECK(near(hdr.minLuminanceNits, 0.000611f, 0.00001f));
        return true;
    }

    bool handlesMissingAndShortBlocks() {
        // No HDR block.
        const auto plain = makeEdid({ 0x42, 0x10, 0x04 });
        CHECK(!Iridium::Platform::parseEdidHdrMetadata(plain.data(), plain.size()).present);
        // HDR block with only the EOTF and descriptor bytes: present, no luminance.
        const auto bare = makeEdid({ 0xE3, 0x06, 0x05, 0x01 });
        const auto hdr = Iridium::Platform::parseEdidHdrMetadata(bare.data(), bare.size());
        CHECK(hdr.present && hdr.maxLuminanceNits == 0.0f && hdr.minLuminanceNits == 0.0f);
        // A block claiming to run past the data-block collection is not read.
        auto broken = makeEdid({ 0xE6, 0x06, 0x05, 0x01, 138 });
        CHECK(!Iridium::Platform::parseEdidHdrMetadata(broken.data(), broken.size()).present);
        // Too short.
        CHECK(!Iridium::Platform::parseEdidHdrMetadata(plain.data(), 100).present);
        CHECK(!Iridium::Platform::parseEdidHdrMetadata(nullptr, 256).present);
        return true;
    }

} // namespace

int main() {
    const std::array tests{
        std::pair{ "parses HDR static metadata", parsesHdrStaticMetadata },
        std::pair{ "handles missing and short blocks", handlesMissingAndShortBlocks },
    };
    for (const auto& [name, run] : tests) {
        if (!run()) { std::cerr << "[FAIL] " << name << '\n'; return 1; }
        std::cout << "[PASS] " << name << '\n';
    }
    return 0;
}
