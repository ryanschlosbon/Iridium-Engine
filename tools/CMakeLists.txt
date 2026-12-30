# Command-line tools and benchmarks. They link the engine module libraries; no
# production source is compiled here.

set(_iridium_psapi)
if(WIN32)
    set(_iridium_psapi Psapi)
endif()

# --- Asset and scene tools -----------------------------------------------------------
foreach(_tool IN ITEMS
        AssetCatalogInspect
        CookAsset
        BakeEnvironment
        CompareEnvironment
        InspectAssetSource
        ImportAsset
        InspectCookedModel
        ObjToGltf
        ClusterDagProbe
        ClusterPageStudy
        InspectCookedScene)
    iridium_add_executable(Iridium${_tool}
            SOURCES ${_tool}.cpp
            LIBS iridium_assets)
endforeach()
# M8b.3: the page study measures meshoptimizer's vertex codec directly.
target_link_libraries(IridiumClusterPageStudy PRIVATE meshoptimizer)

iridium_add_executable(IridiumCookScene
        SOURCES CookScene.cpp
        LIBS iridium_scene_authoring iridium_assets)

iridium_add_executable(IridiumImageCompare
        SOURCES ImageCompare.cpp
        LIBS iridium_capture)

# Temporal image-quality metrics (M9 G6d). The metric math is a standard-C++ static
# library shared with tests/tools/TemporalMetricsTests.cpp; it is never linked into
# the engine.
add_library(iridium_temporal_metrics STATIC
        temporal/TemporalMetrics.cpp
        temporal/TemporalMetrics.h)
target_include_directories(iridium_temporal_metrics PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

iridium_add_executable(IridiumTemporalMetrics
        SOURCES TemporalMetrics.cpp
        LIBS iridium_temporal_metrics nlohmann_json::nlohmann_json)

# Engine ACES 2 against the pinned LUT oracles (M9c C3, L-aces2).
iridium_add_executable(IridiumAces2Oracle
        SOURCES color/CompareAces2Oracle.cpp
        LIBS iridium_color nlohmann_json::nlohmann_json)

# Colour-evaluation set (M9c C2, ADR-0018 decision 4). Qualification-side only: the
# operator-under-test interface lives in tools/color/, never in the engine.
# GPU output pass against the CPU operator on a frame's scene and final captures (M9c C2).
iridium_add_executable(IridiumColorVerify
        SOURCES color/ColorVerifyCapture.cpp
        LIBS iridium_color iridium_capture nlohmann_json::nlohmann_json)
# --generated bakes the engine's display-fitted LUT exactly as the engine does (M9c C3).
if(TARGET iridium_qualification)
    target_link_libraries(IridiumColorVerify PRIVATE iridium_qualification)
    target_compile_definitions(IridiumColorVerify PRIVATE IRIDIUM_COLOR_VERIFY_GENERATED=1)
endif()

# Diagnostic probe of the engine ACES 2 at given LUT nodes (M9c C3).
iridium_add_executable(IridiumAces2Probe
        SOURCES color/Aces2Probe.cpp
        LIBS iridium_color)

# Header-only evaluation helpers (engine ACES 2 LUT bake and on-demand sampler,
# LutPrecision.h) shared with tests/renderer/ColorEvaluationTests.cpp (M9c C3).
add_library(iridium_color_eval_support INTERFACE)
target_include_directories(iridium_color_eval_support INTERFACE
        "${CMAKE_CURRENT_SOURCE_DIR}/color")
target_link_libraries(iridium_color_eval_support INTERFACE iridium_color)

# M9d D2 (owner gate 1): what the black-level lift and the surround setting do, in
# numbers, for both production operators at 100, 460 and 1,000 nits.
iridium_add_executable(IridiumDisplayAdaptationEval
        SOURCES color/DisplayAdaptationEval.cpp
        LIBS iridium_color)

# M9d D5: the thin-film model and the tint it replaces against the spectral reference.
iridium_add_executable(IridiumThinFilmEval
        SOURCES color/ThinFilmEval.cpp
        LIBS iridium_material)

iridium_add_executable(IridiumColorEval
        SOURCES color/ColorEval.cpp color/ColorEvalOperator.h color/LutPrecision.h
                color/LutPrecisionStudy.cpp color/LutPrecisionStudy.h
        LIBS iridium_color_eval_support nlohmann_json::nlohmann_json)

# --- Benchmarks ------------------------------------------------------------------------
iridium_add_executable(IridiumSourceSceneBenchmark
        SOURCES SourceSceneBenchmark.cpp
        LIBS iridium_scene_authoring ${_iridium_psapi}
        ALLOCATION_PROFILE
        BENCHMARK_INFO)

iridium_add_executable(IridiumCookedSceneBenchmark
        SOURCES CookedSceneBenchmark.cpp
        LIBS iridium_scene_authoring iridium_assets ${_iridium_psapi}
        ALLOCATION_PROFILE
        BENCHMARK_SOURCE_INFO)

iridium_add_executable(BakedLightingProductBenchmark
        SOURCES BakedLightingProductBenchmark.cpp
        LIBS iridium_assets)

if(BUILD_TESTING)
    iridium_add_executable(IridiumEcsSceneBenchmark
            SOURCES EcsSceneBenchmark.cpp
            LIBS iridium_editor iridium_scene iridium_assets ${_iridium_psapi}
            ALLOCATION_PROFILE
            BENCHMARK_SOURCE_INFO)

    iridium_add_executable(EditorTransactionBenchmark
            SOURCES EditorTransactionBenchmark.cpp
            LIBS iridium_editor
            ALLOCATION_PROFILE)

    iridium_add_executable(EditorStructuralBenchmark
            SOURCES EditorStructuralBenchmark.cpp
            LIBS iridium_editor
            ALLOCATION_PROFILE)

    iridium_add_executable(LightComponentV2Benchmark
            SOURCES LightComponentV2Benchmark.cpp
            LIBS iridium_scene_authoring iridium_assets
            ALLOCATION_PROFILE
            BENCHMARK_INFO)

    iridium_add_executable(LightExtractorBenchmark
            SOURCES LightExtractorBenchmark.cpp
            LIBS iridium_lighting
            ALLOCATION_PROFILE
            BENCHMARK_INFO)

    iridium_add_executable(ClusteredLightingBenchmark
            SOURCES ClusteredLightingBenchmark.cpp
            LIBS iridium_lighting)

    iridium_add_executable(AssetCatalogBenchmark
            SOURCES AssetCatalogBenchmark.cpp
            LIBS iridium_assets ${_iridium_psapi})

    iridium_add_executable(AssetRuntimePublisherBenchmark
            SOURCES AssetRuntimePublisherBenchmark.cpp
            LIBS iridium_assets)

    iridium_add_executable(IridiumCloneCookedRevisionFixture
            SOURCES CloneCookedRevisionFixture.cpp
            LIBS iridium_assets)

    iridium_add_executable(AssetCookerBenchmark
            SOURCES AssetCookerBenchmark.cpp
            LIBS iridium_assets)

    foreach(_material_benchmark IN ITEMS
            MaterialRuntimeBenchmark
            MaterialCompilerBenchmark
            SourceMaterialBenchmark)
        iridium_add_executable(${_material_benchmark}
                SOURCES ${_material_benchmark}.cpp
                LIBS iridium_material
                ALLOCATION_PROFILE)
    endforeach()
endif()
