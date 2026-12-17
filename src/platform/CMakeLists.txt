# iridium_platform: native file dialogs, system profile queries, the
# per-user cache directory and precise waits (frame-rate limit).
add_library(iridium_platform STATIC
        DisplayCapabilities.cpp
        PreciseWait.cpp
        SystemProfile.cpp
        UserCacheDirectory.cpp
)
if(APPLE)
    enable_language(OBJCXX)
    target_sources(iridium_platform PRIVATE FileDialogMac.mm)
else()
    target_sources(iridium_platform PRIVATE FileDialog.cpp)
endif()
target_link_libraries(iridium_platform PUBLIC iridium_core glfw ${PLATFORM_LIBS})
if(WIN32)
    # M9c C3: DXGI output HDR capabilities (OS component).
    target_link_libraries(iridium_platform PRIVATE dxgi)
endif()
iridium_target_pch(iridium_platform ENGINE)
