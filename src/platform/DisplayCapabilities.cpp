#include "platform/DisplayCapabilities.h"

#if defined(_WIN32)
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>

#include <dxgi1_6.h>
#include <wrl/client.h>

#include <vector>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace Iridium::Platform {

    EdidHdrMetadata parseEdidHdrMetadata(const uint8_t* edid, size_t size) {
        EdidHdrMetadata result{};
        if (edid == nullptr || size < 128) return result;
        // Identity (base block): manufacturer id (bytes 8-9, three 5-bit letters,
        // big-endian), product code (10-11, little-endian), serial number (12-15) and
        // the optional serial-number string descriptor (tag 0xFF). The serials are
        // hashed (FNV-1a) so the identity can be logged and stored without them.
        {
            const unsigned manufacturer = (static_cast<unsigned>(edid[8]) << 8) | edid[9];
            char text[32];
            const auto letter = [manufacturer](int shift) {
                const unsigned code = (manufacturer >> shift) & 0x1F;
                return code >= 1 && code <= 26 ? static_cast<char>('A' + code - 1) : '?';
            };
            uint32_t hash = 2166136261u;
            const auto mix = [&hash](uint8_t byte) { hash = (hash ^ byte) * 16777619u; };
            for (size_t i = 12; i < 16; ++i) mix(edid[i]);
            for (size_t offset = 54; offset + 18 <= 126; offset += 18) {
                if (edid[offset] == 0 && edid[offset + 1] == 0 && edid[offset + 3] == 0xFF) {
                    for (size_t i = offset + 5; i < offset + 18 && edid[i] != 0x0A; ++i)
                        mix(edid[i]);
                }
            }
            std::snprintf(text, sizeof(text), "%c%c%c-%02X%02X-%08x", letter(10), letter(5),
                letter(0), static_cast<unsigned>(edid[11]), static_cast<unsigned>(edid[10]),
                static_cast<unsigned>(hash));
            result.displayId = text;
        }
        // Display product name descriptor (tag 0xFC) in the base block.
        for (size_t offset = 54; offset + 18 <= 126; offset += 18) {
            if (edid[offset] == 0 && edid[offset + 1] == 0 && edid[offset + 3] == 0xFC) {
                for (size_t i = offset + 5; i < offset + 18 && edid[i] != 0x0A; ++i)
                    result.monitorName.push_back(static_cast<char>(edid[i]));
                while (!result.monitorName.empty() && result.monitorName.back() == ' ')
                    result.monitorName.pop_back();
            }
        }
        // CTA-861 extension blocks: data block collection from byte 4 to the DTD offset.
        for (size_t block = 128; block + 128 <= size; block += 128) {
            const uint8_t* cta = edid + block;
            if (cta[0] != 0x02) continue;
            const size_t end = (std::min<size_t>)(cta[2], 127);
            for (size_t i = 4; i < end;) {
                const uint8_t tag = cta[i] >> 5;
                const uint8_t length = cta[i] & 0x1F;
                if (i + 1 + length > end) break;
                // Extended tag 0x06: HDR static metadata (CTA-861.3).
                if (tag == 7 && length >= 3 && cta[i + 1] == 0x06) {
                    const uint8_t* data = cta + i + 2;
                    const size_t dataLength = length - 1;
                    result.present = true;
                    if (dataLength > 2 && data[2] != 0)
                        result.maxLuminanceNits = 50.0f * std::exp2(data[2] / 32.0f);
                    if (dataLength > 3 && data[3] != 0)
                        result.maxFrameAverageNits = 50.0f * std::exp2(data[3] / 32.0f);
                    if (dataLength > 4 && result.maxLuminanceNits > 0.0f) {
                        const float ratio = data[4] / 255.0f;
                        result.minLuminanceNits = result.maxLuminanceNits * ratio * ratio / 100.0f;
                    }
                }
                i += 1 + length;
            }
        }
        return result;
    }

#if defined(_WIN32)
    namespace {
        // The EDID of the monitor connected to a GDI source (\\.\DISPLAYn): the
        // display configuration maps the source to its target's monitor device path
        // (\\?\DISPLAY#DELA246#5&...#{guid}), whose Enum registry key holds the EDID.
        std::vector<uint8_t> edidForSource(const wchar_t* gdiDeviceName) {
            UINT32 pathCount = 0, modeCount = 0;
            if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) !=
                ERROR_SUCCESS) return {};
            std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
            std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
            if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount,
                    modes.data(), nullptr) != ERROR_SUCCESS) return {};
            for (UINT32 index = 0; index < pathCount; ++index) {
                DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
                source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
                source.header.size = sizeof(source);
                source.header.adapterId = paths[index].sourceInfo.adapterId;
                source.header.id = paths[index].sourceInfo.id;
                if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
                    wcscmp(source.viewGdiDeviceName, gdiDeviceName) != 0) continue;
                DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
                target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
                target.header.size = sizeof(target);
                target.header.adapterId = paths[index].targetInfo.adapterId;
                target.header.id = paths[index].targetInfo.id;
                if (DisplayConfigGetDeviceInfo(&target.header) != ERROR_SUCCESS) continue;
                // \\?\DISPLAY#<hardware id>#<instance>#{guid} -> DISPLAY\<hw>\<instance>
                std::wstring path = target.monitorDevicePath;
                if (path.rfind(L"\\\\?\\", 0) == 0) path = path.substr(4);
                const size_t guid = path.rfind(L"#{");
                if (guid != std::wstring::npos) path = path.substr(0, guid);
                for (wchar_t& c : path) if (c == L'#') c = L'\\';
                const std::wstring key = L"SYSTEM\\CurrentControlSet\\Enum\\" + path +
                    L"\\Device Parameters";
                DWORD bytes = 0;
                if (RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"EDID", RRF_RT_REG_BINARY,
                        nullptr, nullptr, &bytes) != ERROR_SUCCESS || bytes == 0) return {};
                std::vector<uint8_t> edid(bytes);
                if (RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"EDID", RRF_RT_REG_BINARY,
                        nullptr, edid.data(), &bytes) != ERROR_SUCCESS) return {};
                edid.resize(bytes);
                return edid;
            }
            return {};
        }
    } // namespace

    std::optional<DisplayCapabilities> queryDisplayCapabilities(GLFWwindow* window) {
        if (window == nullptr) return std::nullopt;
        HWND handle = glfwGetWin32Window(window);
        if (handle == nullptr) return std::nullopt;
        const HMONITOR monitor = MonitorFromWindow(handle, MONITOR_DEFAULTTONEAREST);
        using Microsoft::WRL::ComPtr;
        ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return std::nullopt;
        ComPtr<IDXGIAdapter1> adapter;
        for (UINT adapterIndex = 0;
            factory->EnumAdapters1(adapterIndex, &adapter) != DXGI_ERROR_NOT_FOUND;
            ++adapterIndex) {
            ComPtr<IDXGIOutput> output;
            for (UINT outputIndex = 0;
                adapter->EnumOutputs(outputIndex, &output) != DXGI_ERROR_NOT_FOUND;
                ++outputIndex) {
                ComPtr<IDXGIOutput6> output6;
                if (FAILED(output.As(&output6))) continue;
                DXGI_OUTPUT_DESC1 desc{};
                if (FAILED(output6->GetDesc1(&desc)) || desc.Monitor != monitor) continue;
                DisplayCapabilities result{};
                char name[64]{};
                WideCharToMultiByte(CP_UTF8, 0, desc.DeviceName, -1, name,
                    static_cast<int>(sizeof(name)), nullptr, nullptr);
                result.deviceName = name;
                result.maxLuminanceNits = desc.MaxLuminance;
                result.minLuminanceNits = desc.MinLuminance;
                result.maxFullFrameLuminanceNits = desc.MaxFullFrameLuminance;
                result.primariesXy = { desc.RedPrimary[0], desc.RedPrimary[1],
                    desc.GreenPrimary[0], desc.GreenPrimary[1], desc.BluePrimary[0],
                    desc.BluePrimary[1], desc.WhitePoint[0], desc.WhitePoint[1] };
                result.hdrColorSpaceActive =
                    desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
                result.bitsPerColor = desc.BitsPerColor;
                const std::vector<uint8_t> edid = edidForSource(desc.DeviceName);
                const EdidHdrMetadata hdr = parseEdidHdrMetadata(edid.data(), edid.size());
                result.monitorName = hdr.monitorName;
                result.displayId = hdr.displayId.empty() ? "device-" + result.deviceName
                    : hdr.displayId;
                result.edidHdrMetadata = hdr.present;
                result.edidMaxLuminanceNits = hdr.maxLuminanceNits;
                result.edidMaxFrameAverageNits = hdr.maxFrameAverageNits;
                result.edidMinLuminanceNits = hdr.minLuminanceNits;
                return result;
            }
        }
        return std::nullopt;
    }
#else
    std::optional<DisplayCapabilities> queryDisplayCapabilities(GLFWwindow*) {
        return std::nullopt;
    }
#endif

} // namespace Iridium::Platform
