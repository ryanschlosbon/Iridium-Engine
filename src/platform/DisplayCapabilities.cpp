#include "platform/DisplayCapabilities.h"

#if defined(_WIN32)
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>

#include <dxgi1_6.h>
#include <wrl/client.h>
#endif

namespace Iridium::Platform {

#if defined(_WIN32)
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
