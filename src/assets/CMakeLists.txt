# iridium_assets: identity/metadata/catalog, cooker and cooked-artifact container,
# texture/environment/model/material products, importers and runtime services.
# The SQLite database is a rebuildable editor index; persistent identity remains in
# source-controlled sidecars.
add_library(iridium_assets STATIC
        AssetBrowserModel.cpp
        AssetActivityTracker.cpp
        AssetCatalogService.cpp
        AssetContentOperations.cpp
        AssetDiscovery.cpp
        AssetImport.cpp
        AssetManager.cpp
        AssetManagerStreaming.cpp
        AssetMetadata.cpp
        MaterialProvenance.cpp
        SqliteAssetCatalog.cpp
        cooker/AssetCooker.cpp
        cooker/CanonicalSettings.cpp
        cooker/CookKey.cpp
        cooker/CookReceipt.cpp
        cooker/CookTypes.cpp
        cooker/CookedArtifact.cpp
        cooker/CookedArtifactResolver.cpp
        cooker/DependencyGraph.cpp
        cooker/ImporterRegistry.cpp
        cooker/LocalDerivedDataCache.cpp
        cooker/TextFixtureImporter.cpp
        color/ColorLutPreparationService.cpp
        color/ColorLutProduct.cpp
        color/CubeLutImporter.cpp
        environment/AssetEnvironmentPreparationService.cpp
        environment/BakedProbeEnvironmentImporter.cpp
        environment/EnvironmentConvolution.cpp
        environment/EnvironmentImporter.cpp
        environment/EnvironmentProduct.cpp
        lighting/BakedLightingProduct.cpp
        material/CompiledMaterialProduct.cpp
        model/AssetModelPreparationService.cpp
        model/GltfEmbeddedTextureViews.cpp
        model/GltfImageColorSpace.cpp
        model/GltfImporterInternal.cpp
        model/GltfModelImporter.cpp
        model/GltfModelImporterParse.cpp
        model/GltfTriangleTopology.cpp
        model/GltfModelLodCache.cpp
        model/GltfParsedIntermediate.cpp
        model/GltfRoughnessVariance.cpp
        model/ModelClusterProduct.cpp
        model/ClusterPageStreamer.cpp
        model/ModelClusterRuntime.cpp
        model/ModelLodGenerator.cpp
        model/ModelProduct.cpp
        model/ModelTextureChildren.cpp
        model/ModelRuntimeProduct.cpp
        runtime/AssetReimportScheduler.cpp
        runtime/AssetRuntimePublisher.cpp
        runtime/AssetRuntimeService.cpp
        runtime/AssetSourceMonitor.cpp
        runtime/SourceChangeTracker.cpp
        runtime/SourceFileWatcher.cpp
        texture/TextureColorGamut.cpp
        texture/TextureImporter.cpp
        texture/TextureMipGenerator.cpp
        texture/TextureRoughnessVariance.cpp
        texture/TextureProduct.cpp
        texture/TextureSourceColor.cpp
        thumbnail/AssetThumbnail.cpp
        thumbnail/AssetThumbnailService.cpp
        thumbnail/AssetThumbnailUploadQueue.cpp
)
# M8.2: meshoptimizer and clusterlod.h stay inside ModelClusterBuilder.cpp; M8b.3: the
# page codec (meshoptimizer's vertex codec) inside ModelClusterProduct.cpp.
target_link_libraries(iridium_assets PRIVATE meshoptimizer)
# The cluster builder is its own target because of its exception model: clodBuild
# is declared extern "C" and the builder cancels by throwing out of its callback,
# and /EHsc would assume a C function cannot throw. The target replaces the
# project-wide /EHsc with /EHs (adding /EHc- to one source instead made the
# compiler warn D9025 on every build).
add_library(iridium_cluster_builder OBJECT model/ModelClusterBuilder.cpp)
target_include_directories(iridium_cluster_builder SYSTEM PRIVATE
        "${IRIDIUM_CLUSTERLOD_INCLUDE_DIR}")
target_link_libraries(iridium_cluster_builder PRIVATE
        meshoptimizer
        iridium_rhi
        iridium_material
        iridium_color
        iridium_core
        iridium_tasks
        nlohmann_json::nlohmann_json)
if(MSVC)
    get_target_property(_iridium_cluster_options iridium_cluster_builder COMPILE_OPTIONS)
    if(NOT _iridium_cluster_options)
        set(_iridium_cluster_options "")
    endif()
    list(REMOVE_ITEM _iridium_cluster_options "$<$<COMPILE_LANGUAGE:CXX>:/EHsc>")
    list(APPEND _iridium_cluster_options "/EHs")
    set_target_properties(iridium_cluster_builder PROPERTIES
            COMPILE_OPTIONS "${_iridium_cluster_options}")
endif()
target_sources(iridium_assets PRIVATE $<TARGET_OBJECTS:iridium_cluster_builder>)
target_link_libraries(iridium_assets PUBLIC
        iridium_rhi
        iridium_material
        iridium_color
        iridium_core
        iridium_tasks
        iridium_vendor_gltf
        iridium_vendor_stb
        nlohmann_json::nlohmann_json
        Threads::Threads)
if(WIN32)
    # M7.9.2c BC7 encoder (texture/TextureBc7Encoder.h). bc7e.ispc compiles for
    # exactly one ISA target and without --opt=fast-math: SSE4 and AVX2 builds
    # encode different bytes, and fast-math emits rcpps/rsqrtps, whose results
    # differ between CPU vendors. The flags are part of the codec identity
    # (kBc7eCodecContentHash); change both together. The ISPC output does not
    # depend on the CMake configuration, so Debug and Release encode the same.
    set(_iridium_bc7e_dir "${CMAKE_BINARY_DIR}/generated/bc7e")
    add_custom_command(
            OUTPUT "${_iridium_bc7e_dir}/bc7e.obj" "${_iridium_bc7e_dir}/bc7e_ispc.h"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_iridium_bc7e_dir}"
            COMMAND "${IRIDIUM_ISPC_EXECUTABLE}" -O2 "${IRIDIUM_BC7E_ISPC_SOURCE}"
                    -o "${_iridium_bc7e_dir}/bc7e.obj" -h "${_iridium_bc7e_dir}/bc7e_ispc.h"
                    --target=avx2-i32x8 --opt=disable-assertions --woff
            DEPENDS "${IRIDIUM_BC7E_ISPC_SOURCE}"
            COMMENT "Compiling bc7e.ispc (avx2-i32x8, no fast-math)"
            VERBATIM)
    add_library(iridium_bc7e STATIC
            texture/TextureBc7Encoder.cpp
            "${_iridium_bc7e_dir}/bc7e.obj")
    target_include_directories(iridium_bc7e PRIVATE "${_iridium_bc7e_dir}")
    target_link_libraries(iridium_bc7e PUBLIC iridium_core)
    target_link_libraries(iridium_assets PRIVATE winsqlite3 Bcrypt DirectXTex ole32
            iridium_bc7e)
else()
    find_package(SQLite3 REQUIRED)
    target_link_libraries(iridium_assets PRIVATE SQLite::SQLite3)
endif()
iridium_target_pch(iridium_assets ENGINE)
