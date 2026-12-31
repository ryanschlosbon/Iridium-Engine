# Third-party dependencies. Tag-pinned repositories are cloned shallowly; the
# commit-pinned DirectXTex clone stays a full clone because a shallow clone cannot
# check out an arbitrary commit.
include(FetchContent)

# A. GLFW
message(STATUS "Downloading GLFW...")
FetchContent_Declare(
        glfw
        GIT_REPOSITORY https://github.com/glfw/glfw.git
        GIT_TAG 3.3.8
        GIT_SHALLOW TRUE
        SOURCE_DIR ${FETCHCONTENT_BASE_DIR}/glfw
)
set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(glfw)

# B. GLM (header-only). Its 0.9.9.8 CMakeLists declares cmake_minimum_required(3.2),
# which CMake 4 rejects without a policy floor (3.10 also avoids the <3.10
# deprecation warning). It only defines the INTERFACE
# target glm (alias glm::glm); tests are added only when GLM is the top-level
# project, and static/shared libraries only with BUILD_STATIC_LIBS/BUILD_SHARED_LIBS.
message(STATUS "Downloading GLM...")
FetchContent_Declare(
        glm
        GIT_REPOSITORY https://github.com/g-truc/glm.git
        GIT_TAG 0.9.9.8
        GIT_SHALLOW TRUE
        SOURCE_DIR ${FETCHCONTENT_BASE_DIR}/glm
)
set(_iridium_saved_policy_minimum "${CMAKE_POLICY_VERSION_MINIMUM}")
set(CMAKE_POLICY_VERSION_MINIMUM 3.10)
FetchContent_MakeAvailable(glm)
set(CMAKE_POLICY_VERSION_MINIMUM "${_iridium_saved_policy_minimum}")
unset(_iridium_saved_policy_minimum)

# C. VULKAN
find_package(Vulkan REQUIRED)
find_package(Threads REQUIRED)
set(IRIDIUM_VULKAN_SDK_VERSION "${Vulkan_VERSION}")
if(IRIDIUM_VULKAN_SDK_VERSION STREQUAL "")
    set(IRIDIUM_VULKAN_SDK_VERSION "unavailable")
endif()

# C2. Vulkan Memory Allocator (MIT, header-only; M7R R4b). Only the INTERFACE
# target GPUOpen::VulkanMemoryAllocator is used: install, and with it the samples
# and documentation options, stay off. iridium_vulkan compiles the implementation
# in one translation unit (VulkanMemoryAllocatorImpl.cpp). SYSTEM (CMake 3.25+)
# keeps its header's warnings out of engine builds. The short dependency name keeps
# the FetchContent stamp paths under MAX_PATH in nested worktrees.
message(STATUS "Downloading Vulkan Memory Allocator...")
set(_iridium_vma_system)
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.25)
    set(_iridium_vma_system SYSTEM)
endif()
FetchContent_Declare(
        vma
        GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
        GIT_TAG v3.4.0
        GIT_SHALLOW TRUE
        ${_iridium_vma_system}
)
unset(_iridium_vma_system)
set(VMA_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(VMA_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
set(VMA_BUILD_DOCUMENTATION OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(vma)

# D. JSON
message(STATUS "Downloading nlohmann/json...")
FetchContent_Declare(
        json
        GIT_REPOSITORY https://github.com/nlohmann/json.git
        GIT_TAG v3.11.3
        GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(json)

# D2. enkiTS (zlib; M7R R5b, owner-approved 2026-10-03). The engine task system
# (src/core/tasks, iridium_tasks) is its only production user and keeps every enkiTS
# header inside its own .cpp files. Pinned to the v1.12 commit: GIT_TAG is the hash,
# so this is a full clone (a shallow clone cannot check out a commit). Only the
# static C++ library is built; the C interface, examples, install and sanitizer
# options stay off. ENKITS_TASK_PRIORITIES_NUM is 3 (frame-critical, normal,
# background; ADR-0015). Never vendored into git.
message(STATUS "Downloading enkiTS...")
set(_iridium_enkits_system)
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.25)
    set(_iridium_enkits_system SYSTEM)
endif()
FetchContent_Declare(
        enkits
        GIT_REPOSITORY https://github.com/dougbinks/enkiTS.git
        GIT_TAG 0289cf6ffce86697e1f46cb4eeca1c946bffec71 # v1.12
        ${_iridium_enkits_system}
)
unset(_iridium_enkits_system)
set(ENKITS_BUILD_C_INTERFACE OFF CACHE BOOL "" FORCE)
set(ENKITS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ENKITS_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ENKITS_INSTALL OFF CACHE BOOL "" FORCE)
set(ENKITS_SANITIZE OFF CACHE BOOL "" FORCE)
set(ENKITS_TASK_PRIORITIES_NUM "3" CACHE STRING "" FORCE)
FetchContent_MakeAvailable(enkits)
if(MSVC)
    # Third-party code: no warnings in engine build output (as for vendor code).
    target_compile_options(enkiTS PRIVATE /w)
endif()

# D3. meshoptimizer (MIT; M8.2, owner-approved in the M8 lead prompt 2026-12-20).
# Cook-time only: meshlet building, simplification, spatial partitioning and bounds
# for the cluster DAG, plus the single-header clusterlod.h (demo/clusterlod.h in the
# same repository, MIT) that drives the hierarchy. Pinned to the v1.3 commit, so this
# is a full clone. Only the static library is built: no gltfpack, no demo, no install.
# The cluster cook (iridium_assets) is its only user. Never vendored into git.
message(STATUS "Downloading meshoptimizer...")
set(_iridium_meshopt_system)
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.25)
    set(_iridium_meshopt_system SYSTEM)
endif()
FetchContent_Declare(
        meshoptimizer
        GIT_REPOSITORY https://github.com/zeux/meshoptimizer.git
        GIT_TAG 9e1f07b159d3cb777f1c67ed31fc11fd117986f4 # v1.3
        ${_iridium_meshopt_system}
)
unset(_iridium_meshopt_system)
set(MESHOPT_BUILD_DEMO OFF CACHE BOOL "" FORCE)
set(MESHOPT_BUILD_GLTFPACK OFF CACHE BOOL "" FORCE)
set(MESHOPT_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(MESHOPT_INSTALL OFF CACHE BOOL "" FORCE)
set(MESHOPT_WERROR OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(meshoptimizer)
if(MSVC)
    # The library asks for /W4 itself; replace it (adding /w beside it made the
    # compiler warn D9025 for each of its files).
    get_target_property(_iridium_meshopt_options meshoptimizer COMPILE_OPTIONS)
    if(_iridium_meshopt_options)
        list(REMOVE_ITEM _iridium_meshopt_options /W4)
        set_target_properties(meshoptimizer PROPERTIES
                COMPILE_OPTIONS "${_iridium_meshopt_options}")
    endif()
    target_compile_options(meshoptimizer PRIVATE /w)
endif()
# clusterlod.h lives outside the library's include directory.
# M8b.3 (ADR-0021): a project copy of demo/clusterlod.h with marked changes.
set(IRIDIUM_CLUSTERLOD_INCLUDE_DIR "${CMAKE_SOURCE_DIR}/src/vendor/clusterlod")

# E. M3 production texture codec. CPU-only configuration is part of the
# deterministic cook contract; GPU compression and OpenMP are deliberately disabled.
if(WIN32)
    set(BUILD_TOOLS OFF CACHE BOOL "Build DirectXTex command-line tools" FORCE)
    set(BUILD_SAMPLE OFF CACHE BOOL "Build DirectXTex samples" FORCE)
    set(BUILD_DX11 OFF CACHE BOOL "Build DirectXTex Direct3D 11 support" FORCE)
    set(BUILD_DX12 OFF CACHE BOOL "Build DirectXTex Direct3D 12 support" FORCE)
    set(BC_USE_OPENMP OFF CACHE BOOL "Use OpenMP in DirectXTex" FORCE)
    FetchContent_Declare(
            directxtex
            GIT_REPOSITORY https://github.com/microsoft/DirectXTex.git
            GIT_TAG 4feb3e11a020f35b796fc769a74216a555d4f5ef
    )
    # DirectXTex compiles with /fp:fast, so its BC output depends on the
    # optimizer: an /Od debug build encodes different bytes than /O2 for the
    # same cook key. Build it with the Release optimization flags in every
    # configuration (no /RTC1) so Debug and Release cooks are byte-identical.
    # The variable is directory-scoped; add_subdirectory copies it, and the
    # engine's own value is restored afterwards.
    set(_iridium_saved_cxx_flags_debug "${CMAKE_CXX_FLAGS_DEBUG}")
    set(CMAKE_CXX_FLAGS_DEBUG "/Zi /O2 /Ob2 /DNDEBUG")
    FetchContent_MakeAvailable(directxtex)
    set(CMAKE_CXX_FLAGS_DEBUG "${_iridium_saved_cxx_flags_debug}")
    unset(_iridium_saved_cxx_flags_debug)

    # E2. M7.9.2c BC7 encoder: bc7e.ispc (Binomial, Apache-2.0) compiled by the
    # Intel ISPC compiler (BSD-3, a build tool only; nothing from it ships).
    # Both are pinned by archive hash. Neither archive is a CMake project:
    # SOURCE_SUBDIR names a directory that does not exist, so MakeAvailable
    # only downloads and extracts. src/assets/CMakeLists.txt compiles
    # bc7e.ispc for one ISA target without fast-math (TextureBc7Encoder.h).
    FetchContent_Declare(
            ispc_compiler
            URL https://github.com/ispc/ispc/releases/download/v1.32.0/ispc-v1.32.0-windows.zip
            URL_HASH SHA256=148d5cd96abe7501c730d5fbd00f1f0c893b96bfeada38d1811c9b6251e86a5c
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
            SOURCE_SUBDIR iridium-not-a-cmake-project
    )
    FetchContent_Declare(
            bc7enc_rdo
            URL https://github.com/richgel999/bc7enc_rdo/archive/b9438627eef73a1157e84201b6fa6eb2ffd6d9f0.zip
            URL_HASH SHA256=e4b9328266568c8c345186bc246328b2dc6a248660b8c56d22e0771f00f83090
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
            SOURCE_SUBDIR iridium-not-a-cmake-project
    )
    FetchContent_MakeAvailable(ispc_compiler bc7enc_rdo)
    set(IRIDIUM_ISPC_EXECUTABLE "${ispc_compiler_SOURCE_DIR}/bin/ispc.exe"
        CACHE INTERNAL "Pinned ISPC compiler (v1.32.0)")
    set(IRIDIUM_BC7E_ISPC_SOURCE "${bc7enc_rdo_SOURCE_DIR}/bc7e.ispc"
        CACHE INTERNAL "Pinned bc7e.ispc source")
endif()

# --- PLATFORM DETECTION (MAC vs WINDOWS) ---
if(APPLE)
    message(STATUS "Detected MacOS - Linking Frameworks and MoltenVK")

    # macOS requires these frameworks for windowing and inputs
    find_library(COCOA_FRAMEWORK Cocoa)
    find_library(IOKIT_FRAMEWORK IOKit)
    find_library(COREVIDEO_FRAMEWORK CoreVideo)

    set(PLATFORM_LIBS ${COCOA_FRAMEWORK} ${IOKIT_FRAMEWORK} ${COREVIDEO_FRAMEWORK})

    # MoltenVK definition for Vulkan Portability
    add_compile_definitions(VK_USE_PLATFORM_MACOS_MVK)
elseif(WIN32)
    message(STATUS "Detected Windows")
    set(PLATFORM_LIBS Comdlg32)
endif()
