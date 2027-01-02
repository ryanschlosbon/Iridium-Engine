# Compiler settings shared by every target, including FetchContent dependencies
# added after this file is included.

if(MSVC)
    # MSVC 19.52 (toolset 14.52.37025, VS 18 update of 2026-12) miscompiles
    # optimized code: a uint32_t loop index taken from a register-packed
    # {uint32_t, uint32_t} argument is used without zero-extension on the first
    # iteration (TaskRange loops; TransformSystemTests and VirtualShadowMapTests
    # fail in Release, CompilerCodegenCanaryTests reproduces it). The presets and
    # tools/m7r/Enter-DevShell.ps1 pin toolset 14.44. Override only to evaluate
    # a newer 19.52 build against the canary test.
    option(IRIDIUM_ALLOW_KNOWN_BAD_MSVC
        "Configure with an MSVC version known to miscompile Iridium" OFF)
    if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 19.52 AND
            CMAKE_CXX_COMPILER_VERSION VERSION_LESS 19.53 AND
            NOT IRIDIUM_ALLOW_KNOWN_BAD_MSVC)
        message(FATAL_ERROR
            "MSVC ${CMAKE_CXX_COMPILER_VERSION} (toolset 14.52) miscompiles Iridium in "
            "Release. Configure with toolset 14.44 (the CMake presets select it; "
            "tools/m7r/Build.ps1 does too), deleting this build directory's "
            "CMakeCache.txt and CMakeFiles first. To test a newer 14.52 build, set "
            "IRIDIUM_ALLOW_KNOWN_BAD_MSVC=ON and run CompilerCodegenCanaryTests.")
    endif()

    # The exception model is a compile option, not part of CMAKE_CXX_FLAGS (where
    # CMake's MSVC default puts /EHsc), so a target can replace it: the cluster
    # builder needs /EHs (src/assets/CMakeLists.txt). Every other target compiles
    # exactly as before.
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    add_compile_options(
        $<$<COMPILE_LANGUAGE:CXX>:/EHsc>
    )

    # Self-heal stale caches. A build directory first configured without the MSVC
    # developer environment (for example by an IDE, before cl.exe was resolved)
    # can cache *empty* per-configuration flag strings. Cache values win over the
    # platform defaults on every later configure, so such a Debug tree silently
    # compiles without /Zi /Ob0 /Od /RTC1 and links without /debug. A clean
    # configure is unaffected: there the cached values already equal the defaults.
    foreach(_iridium_flags_var IN ITEMS
            CMAKE_CXX_FLAGS
            CMAKE_CXX_FLAGS_DEBUG
            CMAKE_CXX_FLAGS_RELEASE
            CMAKE_CXX_FLAGS_RELWITHDEBINFO
            CMAKE_CXX_FLAGS_MINSIZEREL
            CMAKE_EXE_LINKER_FLAGS_DEBUG
            CMAKE_EXE_LINKER_FLAGS_RELEASE
            CMAKE_EXE_LINKER_FLAGS_RELWITHDEBINFO
            CMAKE_EXE_LINKER_FLAGS_MINSIZEREL)
        string(STRIP "${${_iridium_flags_var}}" _iridium_current)
        string(STRIP "${${_iridium_flags_var}_INIT}" _iridium_default)
        if(_iridium_current STREQUAL "" AND NOT _iridium_default STREQUAL "")
            message(WARNING
                "${_iridium_flags_var} is empty in this build directory's cache "
                "(stale cache); restoring the MSVC default '${_iridium_default}'.")
            get_property(_iridium_doc CACHE ${_iridium_flags_var} PROPERTY HELPSTRING)
            set(${_iridium_flags_var} "${_iridium_default}" CACHE STRING
                "${_iridium_doc}" FORCE)
        endif()
    endforeach()
    unset(_iridium_flags_var)
    unset(_iridium_current)
    unset(_iridium_default)
    unset(_iridium_doc)
endif()
