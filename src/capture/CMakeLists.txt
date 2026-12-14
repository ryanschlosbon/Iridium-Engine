# iridium_capture: capture image formats, artifacts and comparison.
add_library(iridium_capture STATIC
        TgaImage.cpp
        PfmImage.cpp
        HdrImageWriters.cpp
        CaptureArtifact.cpp
        ImageComparison.cpp
)
target_link_libraries(iridium_capture PUBLIC iridium_core nlohmann_json::nlohmann_json)
if(WIN32)
    # M9c C2: JPEG XR HDR screenshots through the Windows Imaging Component
    # (OS components, not third-party libraries).
    target_link_libraries(iridium_capture PRIVATE windowscodecs ole32)
endif()
iridium_target_pch(iridium_capture ENGINE)
