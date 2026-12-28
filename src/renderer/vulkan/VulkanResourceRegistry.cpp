#include "VulkanResourceRegistry.h"

#include "VulkanPipelineLibrary.h"
#include "VulkanUploadContext.h"
#include "VulkanVertexUtils.h"
#include "renderer/rhi/CompactVertex.h"
#include "renderer/rhi/MaterialTableCapacity.h"
#include "renderer/rhi/TextureFilteringSettings.h"
#include "profiling/CpuProfiler.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <vector>
#include <utility>

namespace Iridium {

    void VulkanResourceRegistry::init(const Services& services) {
        device_ = services.device;
        allocator_ = services.allocator;
        uploads_ = services.uploads;
        scheduler_ = services.scheduler;
        pipelines_ = services.pipelines;
        profiler_ = services.profiler;
        frameOpen_ = services.frameOpen;
        maxSamplerAnisotropy_ = services.maxSamplerAnisotropy;
        textureAnisotropy_ = effectiveTextureAnisotropy(
            services.textureAnisotropy, maxSamplerAnisotropy_);
    }

    void VulkanResourceRegistry::bindMaterialDescriptors(
        VkCommandBuffer commandBuffer, uint32_t frameIndex,
        VkPipelineLayout layout) const {
        const auto sets = indexedTextureTable_.descriptorSets(frameIndex);
        if (sets[0] == VK_NULL_HANDLE || sets[1] == VK_NULL_HANDLE) {
            throw std::runtime_error(
                "Indexed material descriptor sets are unavailable");
        }
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
            layout, 1, static_cast<uint32_t>(sets.size()),
            sets.data(), 0, nullptr);
    }

    GeometryHandle VulkanResourceRegistry::allocateGeometry(const GeometryDesc& desc,
        std::span<const std::byte> vertexBytes, std::span<const std::byte> indexBytes) {
        const uint32_t indexSize = indexElementSize(desc.indexFormat);
        if (desc.vertexStride == 0 || indexSize == 0) {
            throw std::invalid_argument("Geometry format must define nonzero element sizes.");
        }
        if (indexBytes.size_bytes() % indexSize != 0) {
            throw std::invalid_argument("Geometry index data is not aligned to its index format.");
        }

        VulkanGeometryPayload payload{};
        payload.indexCount = static_cast<uint32_t>(indexBytes.size_bytes() / indexSize);
        payload.indexFormat = desc.indexFormat;

        const VkBufferUsageFlags shaderRead = geometryShaderReadUsage();
        payload.vertexBuffer = allocator_->createBuffer(vertexBytes.size_bytes(),
            VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                shaderRead,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false,
            ProfileMemoryCategory::GeometryVertex);
        try {
            payload.indexBuffer = allocator_->createBuffer(indexBytes.size_bytes(),
                VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                    shaderRead,
                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false,
                ProfileMemoryCategory::GeometryIndex);
            payload.addresses = {
                .vertices = allocator_->deviceAddress(payload.vertexBuffer, shaderRead),
                .indices = allocator_->deviceAddress(payload.indexBuffer, shaderRead),
            };
            payload.compactVertexBuffer = createCompactVertexBuffer(desc.vertexStride,
                vertexBytes.size_bytes());
            if (payload.compactVertexBuffer.isValid())
                payload.addresses.vertices = compactVertexAddress(payload.compactVertexBuffer);

            uploads_->enqueueBufferUpload(payload.vertexBuffer, vertexBytes,
                ResourceState::VertexBuffer);
            uploads_->enqueueBufferUpload(payload.indexBuffer, indexBytes,
                ResourceState::IndexBuffer);
            uploadCompactVertices(payload, 0, vertexBytes);
        } catch (...) {
            allocator_->destroy(payload.compactVertexBuffer);
            allocator_->destroy(payload.indexBuffer);
            allocator_->destroy(payload.vertexBuffer);
            throw;
        }

        return geometryVault_.allocate(payload);
    }

    VkBufferUsageFlags VulkanResourceRegistry::geometryShaderReadUsage() const noexcept {
        return allocator_->hasBufferDeviceAddress()
            ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
            : 0u;
    }

    VulkanBufferResource VulkanResourceRegistry::createCompactVertexBuffer(
        uint32_t vertexStride, uint64_t vertexBytes) {
        if (!compactVertexStream_ || vertexStride != sizeof(Vertex) ||
            geometryShaderReadUsage() == 0u || vertexBytes < sizeof(Vertex))
            return {};
        return allocator_->createBuffer(
            vertexBytes / sizeof(Vertex) * CompactVertexBytes,
            VK_BUFFER_USAGE_TRANSFER_DST_BIT | geometryShaderReadUsage(),
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false,
            ProfileMemoryCategory::GeometryVertex);
    }

    VkDeviceAddress VulkanResourceRegistry::compactVertexAddress(
        const VulkanBufferResource& buffer) const {
        const VkDeviceAddress address =
            allocator_->deviceAddress(buffer, geometryShaderReadUsage());
        if ((address & 3u) != 0u)
            throw std::runtime_error("Compact vertex stream address is not word aligned");
        return address | 1u;
    }

    void VulkanResourceRegistry::uploadCompactVertices(VulkanGeometryPayload& buffers,
        uint64_t byteOffset, std::span<const std::byte> bytes) {
        if (!buffers.compactVertexBuffer.isValid() || bytes.empty()) return;
        constexpr uint64_t stride = sizeof(Vertex);
        // Parts arrive in stream order: a part that starts inside a vertex
        // continues the one the previous part left in the carry.
        if (byteOffset % stride != buffers.compactCarryBytes)
            throw std::logic_error("Compact vertex stream upload is out of order");
        const uint64_t firstVertex = (byteOffset - buffers.compactCarryBytes) / stride;
        std::vector<uint32_t> words;
        words.reserve((buffers.compactCarryBytes + bytes.size()) / stride *
            CompactVertexWords);
        const auto append = [&](const std::byte* source) {
            Vertex vertex;
            std::memcpy(&vertex, source, sizeof(vertex));
            const auto encoded = encodeCompactVertex(vertex);
            words.insert(words.end(), encoded.begin(), encoded.end());
        };
        size_t cursor = 0;
        if (buffers.compactCarryBytes != 0) {
            const size_t missing = (std::min)(
                static_cast<size_t>(stride - buffers.compactCarryBytes), bytes.size());
            std::memcpy(buffers.compactCarry.data() + buffers.compactCarryBytes,
                bytes.data(), missing);
            buffers.compactCarryBytes += static_cast<uint32_t>(missing);
            cursor = missing;
            if (buffers.compactCarryBytes == stride) {
                append(buffers.compactCarry.data());
                buffers.compactCarryBytes = 0;
            }
        }
        for (; bytes.size() - cursor >= stride; cursor += stride)
            append(bytes.data() + cursor);
        if (cursor < bytes.size()) {
            buffers.compactCarryBytes = static_cast<uint32_t>(bytes.size() - cursor);
            std::memcpy(buffers.compactCarry.data(), bytes.data() + cursor,
                buffers.compactCarryBytes);
        }
        if (words.empty()) return;
        uploads_->enqueueBufferRangeUpload(buffers.compactVertexBuffer,
            static_cast<VkDeviceSize>(firstVertex) * CompactVertexBytes,
            std::as_bytes(std::span(words)), ResourceState::ShaderResource);
    }

    VulkanGeometryAddresses VulkanResourceRegistry::geometryAddresses(
        uint32_t legacyGeometryId) const noexcept {
        const VulkanGeometryPayload* payload =
            geometryVault_.get(GeometryHandle{ legacyGeometryId });
        return payload ? payload->addresses : VulkanGeometryAddresses{};
    }

    VulkanGeometryClusterAddress VulkanResourceRegistry::geometryClusters(
        uint32_t legacyGeometryId) const noexcept {
        const VulkanGeometryPayload* payload =
            geometryVault_.get(GeometryHandle{ legacyGeometryId });
        return payload ? payload->clusters : VulkanGeometryClusterAddress{};
    }

    void VulkanResourceRegistry::freeGeometry(GeometryHandle handle) {
        auto* payload = geometryVault_.get(handle);
        if (payload) {
            if (payload->arenaAllocation) {
                throw std::logic_error(
                    "Geometry-arena primitive handles must be retired together");
            }
            // R4c.1: retired until every frame that can reference them has
            // completed (no stall).
            scheduler_->retire(payload->vertexBuffer);
            scheduler_->retire(payload->indexBuffer);
            if (payload->compactVertexBuffer.isValid())
                scheduler_->retire(payload->compactVertexBuffer);

            geometryVault_.free(handle);
        }
    }

    GeometryArenaAllocation VulkanResourceRegistry::allocateGeometryArena(
        uint32_t vertexStride,
        std::span<const std::byte> vertexBytes,
        const GeometryArenaData& arena) {
        if (vertexStride == 0 ||
            arena.vertexCount != vertexBytes.size_bytes() / vertexStride ||
            arena.vertexCount * vertexStride != vertexBytes.size_bytes()) {
            throw std::invalid_argument(
                "Geometry arena has an unsupported ABI or vertex layout");
        }
        GeometryArenaAllocation allocation =
            reserveGeometryArena(vertexStride, arena);
        VulkanGeometryPayload& buffers =
            *geometryVault_.get(allocation.primitiveGeometry.front());
        try {
            uploads_->enqueueBufferUpload(buffers.vertexBuffer, vertexBytes,
                ResourceState::VertexBuffer);
            uploadCompactVertices(buffers, 0, vertexBytes);
            if (!arena.uint16Indices.empty()) {
                uploads_->enqueueBufferUpload(buffers.arenaUInt16IndexBuffer,
                    std::as_bytes(std::span(arena.uint16Indices)),
                    ResourceState::IndexBuffer);
            }
            if (!arena.uint32Indices.empty()) {
                uploads_->enqueueBufferUpload(buffers.arenaUInt32IndexBuffer,
                    std::as_bytes(std::span(arena.uint32Indices)),
                    ResourceState::IndexBuffer);
            }
        }
        catch (...) {
            destroyGeometryArenaNow(allocation);
            throw;
        }
        return allocation;
    }

    GeometryArenaAllocation VulkanResourceRegistry::reserveGeometryArena(
        uint32_t vertexStride, const GeometryArenaData& arena) {
        if (arena.abiVersion != GeometryArenaAbiVersion || vertexStride == 0 ||
            arena.primitives.empty() || arena.vertexCount == 0) {
            throw std::invalid_argument(
                "Geometry arena has an unsupported ABI or vertex layout");
        }
        for (const GeometryArenaPrimitiveRange& range : arena.primitives) {
            const uint64_t streamSize = range.indexStream ==
                    GeometryArenaIndexStream::UInt16
                ? arena.uint16Indices.size() : arena.uint32Indices.size();
            if (range.indexCount == 0 || range.firstIndex > streamSize ||
                range.indexCount > streamSize - range.firstIndex ||
                range.vertexOffset < 0 ||
                static_cast<uint64_t>(range.vertexOffset) >= arena.vertexCount ||
                (range.clusterCount != 0 &&
                    range.clusterByteOffset >= arena.clusterBytes)) {
                throw std::invalid_argument(
                    "Geometry arena primitive range is out of bounds");
            }
        }

        VulkanBufferResource vertexBuffer;
        VulkanBufferResource uint16Buffer;
        VulkanBufferResource uint32Buffer;
        VulkanBufferResource clusterBuffer;
        VulkanBufferResource compactBuffer;
        GeometryArenaAllocation allocation;
        allocation.primitiveGeometry.reserve(arena.primitives.size());
        const VkBufferUsageFlags shaderRead = geometryShaderReadUsage();
        try {
            vertexBuffer = allocator_->createBuffer(
                geometryArenaStreamBytes(arena, vertexStride, GeometryArenaStream::Vertex),
                VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | shaderRead,
                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false,
                ProfileMemoryCategory::GeometryVertex);
            if (!arena.uint16Indices.empty()) {
                uint16Buffer = allocator_->createBuffer(
                    arena.uint16Indices.size() * sizeof(uint16_t),
                    VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                        VK_BUFFER_USAGE_INDEX_BUFFER_BIT | shaderRead,
                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false,
                    ProfileMemoryCategory::GeometryIndex);
            }
            if (!arena.uint32Indices.empty()) {
                uint32Buffer = allocator_->createBuffer(
                    arena.uint32Indices.size() * sizeof(uint32_t),
                    VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                        VK_BUFFER_USAGE_INDEX_BUFFER_BIT | shaderRead,
                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false,
                    ProfileMemoryCategory::GeometryIndex);
            }
            // M8.3: cluster data is only reachable through device addresses.
            if (arena.clusterBytes != 0 && shaderRead != 0) {
                clusterBuffer = allocator_->createBuffer(arena.clusterBytes,
                    VK_BUFFER_USAGE_TRANSFER_DST_BIT | shaderRead,
                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false,
                    ProfileMemoryCategory::GeometryIndex);
            }
            const VkDeviceAddress clusterAddress =
                allocator_->deviceAddress(clusterBuffer, shaderRead);
            compactBuffer = createCompactVertexBuffer(vertexStride,
                geometryArenaStreamBytes(arena, vertexStride, GeometryArenaStream::Vertex));
            const VkDeviceAddress vertexAddress = compactBuffer.isValid()
                ? compactVertexAddress(compactBuffer)
                : allocator_->deviceAddress(vertexBuffer, shaderRead);
            const VkDeviceAddress uint16Address =
                allocator_->deviceAddress(uint16Buffer, shaderRead);
            const VkDeviceAddress uint32Address =
                allocator_->deviceAddress(uint32Buffer, shaderRead);

            for (size_t index = 0; index < arena.primitives.size(); ++index) {
                const GeometryArenaPrimitiveRange& range =
                    arena.primitives[index];
                VulkanGeometryPayload payload{
                    .vertexBuffer = vertexBuffer,
                    .indexBuffer = range.indexStream ==
                            GeometryArenaIndexStream::UInt16
                        ? uint16Buffer : uint32Buffer,
                    .arenaUInt16IndexBuffer = uint16Buffer,
                    .arenaUInt32IndexBuffer = uint32Buffer,
                    .vertexOffset = static_cast<VkDeviceSize>(
                        range.vertexOffset) * vertexStride,
                    .indexCount = range.indexCount,
                    .indexFormat = range.indexStream ==
                            GeometryArenaIndexStream::UInt16
                        ? IndexFormat::UInt16 : IndexFormat::UInt32,
                    .arenaAllocation = true,
                    .ownsArenaBuffers = index == 0,
                    .addresses = {
                        .vertices = vertexAddress,
                        .indices = range.indexStream ==
                                GeometryArenaIndexStream::UInt16
                            ? uint16Address : uint32Address,
                    },
                    .arenaClusterBuffer = clusterBuffer,
                    .clusters = clusterAddress != 0 && range.clusterCount != 0
                        ? VulkanGeometryClusterAddress{
                            .data = clusterAddress + range.clusterByteOffset,
                            .clusterCount = range.clusterCount }
                        : VulkanGeometryClusterAddress{},
                    .compactVertexBuffer = index == 0 ? compactBuffer : VulkanBufferResource{},
                };
                allocation.primitiveGeometry.push_back(
                    geometryVault_.allocate(std::move(payload)));
            }
        }
        catch (...) {
            for (GeometryHandle handle : allocation.primitiveGeometry)
                geometryVault_.free(handle);
            allocator_->destroy(compactBuffer);
            allocator_->destroy(clusterBuffer);
            allocator_->destroy(uint32Buffer);
            allocator_->destroy(uint16Buffer);
            allocator_->destroy(vertexBuffer);
            throw;
        }
        return allocation;
    }

    void VulkanResourceRegistry::uploadGeometryArenaBytes(
        std::span<const GeometryHandle> primitiveGeometry,
        GeometryArenaStream stream, uint64_t byteOffset,
        std::span<const std::byte> bytes) {
        VulkanGeometryPayload* const buffers = primitiveGeometry.empty()
            ? nullptr : geometryVault_.get(primitiveGeometry.front());
        if (!buffers || !buffers->arenaAllocation || !buffers->ownsArenaBuffers) {
            throw std::invalid_argument(
                "Geometry arena upload requires the arena's live handles");
        }
        VulkanBufferResource* destination = nullptr;
        ResourceState state = ResourceState::IndexBuffer;
        switch (stream) {
        case GeometryArenaStream::Vertex:
            destination = &buffers->vertexBuffer;
            state = ResourceState::VertexBuffer;
            uploadCompactVertices(*buffers, byteOffset, bytes);
            break;
        case GeometryArenaStream::UInt16Index:
            destination = &buffers->arenaUInt16IndexBuffer;
            break;
        case GeometryArenaStream::UInt32Index:
            destination = &buffers->arenaUInt32IndexBuffer;
            break;
        case GeometryArenaStream::Clusters:
            destination = &buffers->arenaClusterBuffer;
            state = ResourceState::ShaderResource;
            break;
        }
        if (destination == nullptr || !destination->isValid()) {
            throw std::invalid_argument(
                "Geometry arena upload names a stream the arena does not have");
        }
        uploads_->enqueueBufferRangeUpload(*destination,
            static_cast<VkDeviceSize>(byteOffset), bytes, state);
    }

    void VulkanResourceRegistry::destroyGeometryArenaNow(
        const GeometryArenaAllocation& allocation) noexcept {
        VulkanGeometryPayload* const buffers = allocation.primitiveGeometry.empty()
            ? nullptr : geometryVault_.get(allocation.primitiveGeometry.front());
        if (buffers == nullptr) return;
        VulkanBufferResource vertexBuffer = buffers->vertexBuffer;
        VulkanBufferResource uint16Buffer = buffers->arenaUInt16IndexBuffer;
        VulkanBufferResource uint32Buffer = buffers->arenaUInt32IndexBuffer;
        VulkanBufferResource clusterBuffer = buffers->arenaClusterBuffer;
        VulkanBufferResource compactBuffer = buffers->compactVertexBuffer;
        for (GeometryHandle handle : allocation.primitiveGeometry)
            geometryVault_.free(handle);
        allocator_->destroy(compactBuffer);
        allocator_->destroy(clusterBuffer);
        allocator_->destroy(uint32Buffer);
        allocator_->destroy(uint16Buffer);
        allocator_->destroy(vertexBuffer);
    }

    void VulkanResourceRegistry::freeGeometryArena(
        std::span<const GeometryHandle> primitiveGeometry) {
        if (primitiveGeometry.empty()) return;
        VulkanGeometryPayload* first = geometryVault_.get(
            primitiveGeometry.front());
        if (!first || !first->arenaAllocation) {
            throw std::invalid_argument(
                "Geometry arena retirement requires live arena handles");
        }
        for (GeometryHandle handle : primitiveGeometry) {
            VulkanGeometryPayload* payload = geometryVault_.get(handle);
            if (!payload || !payload->arenaAllocation ||
                payload->vertexBuffer.buffer != first->vertexBuffer.buffer ||
                payload->arenaUInt16IndexBuffer.buffer !=
                    first->arenaUInt16IndexBuffer.buffer ||
                payload->arenaUInt32IndexBuffer.buffer !=
                    first->arenaUInt32IndexBuffer.buffer) {
                throw std::invalid_argument(
                    "Geometry arena retirement cannot mix allocations");
            }
        }
        // M7.9.4c: a deferred upload into the arena is acquired by the next
        // frame, which the retirement then waits for.
        uploads_->requireDeferredFor(first->vertexBuffer.buffer);
        uploads_->requireDeferredFor(first->arenaUInt16IndexBuffer.buffer);
        uploads_->requireDeferredFor(first->arenaUInt32IndexBuffer.buffer);
        if (first->arenaClusterBuffer.isValid()) {
            uploads_->requireDeferredFor(first->arenaClusterBuffer.buffer);
            scheduler_->retire(first->arenaClusterBuffer);
        }
        if (first->compactVertexBuffer.isValid()) {
            uploads_->requireDeferredFor(first->compactVertexBuffer.buffer);
            scheduler_->retire(first->compactVertexBuffer);
        }
        scheduler_->retire(first->vertexBuffer);
        scheduler_->retire(first->arenaUInt16IndexBuffer);
        scheduler_->retire(first->arenaUInt32IndexBuffer);
        for (GeometryHandle handle : primitiveGeometry)
            geometryVault_.free(handle);
    }

    VulkanTexturePayload VulkanResourceRegistry::createTexturePayload(
        const TextureDesc& desc) {
        VulkanTexturePayload payload{};
        payload.format = desc.format;
        payload.width = desc.width;
        payload.height = desc.height;

        VkFormat format = VK_FORMAT_UNDEFINED;
        switch (desc.format) {
        case TextureFormat::RGBA8_UNorm:
            format = VK_FORMAT_R8G8B8A8_UNORM;
            break;
        case TextureFormat::RGBA8_sRGB:
            format = VK_FORMAT_R8G8B8A8_SRGB;
            break;
        case TextureFormat::RGBA16_SFloat:
            format = VK_FORMAT_R16G16B16A16_SFLOAT;
            break;
        case TextureFormat::RGBA32_SFloat:
            format = VK_FORMAT_R32G32B32A32_SFLOAT;
            break;
        case TextureFormat::RG16_SFloat:
            format = VK_FORMAT_R16G16_SFLOAT;
            break;
        case TextureFormat::BC4_UNorm:
            format = VK_FORMAT_BC4_UNORM_BLOCK;
            break;
        case TextureFormat::BC5_UNorm:
            format = VK_FORMAT_BC5_UNORM_BLOCK;
            break;
        case TextureFormat::BC6H_UFloat:
            format = VK_FORMAT_BC6H_UFLOAT_BLOCK;
            break;
        case TextureFormat::BC7_UNorm:
            format = VK_FORMAT_BC7_UNORM_BLOCK;
            break;
        case TextureFormat::BC7_sRGB:
            format = VK_FORMAT_BC7_SRGB_BLOCK;
            break;
        }

        const bool cube = desc.topology == TextureTopology::Cube;
        const VkImageViewType viewType = cube ? VK_IMAGE_VIEW_TYPE_CUBE :
            desc.topology == TextureTopology::Texture3D ? VK_IMAGE_VIEW_TYPE_3D :
            (desc.topology == TextureTopology::Texture2DArray
                ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D);
        payload.image = allocator_->createImage2D({ desc.width, desc.height }, format,
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT, desc.usageClass == TextureUsageClass::Environment
                ? ProfileMemoryCategory::Environment
                : ProfileMemoryCategory::Texture, desc.mipLevels,
            desc.arrayLayers,
            cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0, viewType, desc.depth);

        try {
            payload.samplerCacheIndex = acquireSampler(desc.sampler);
            payload.sampler =
                samplerCache_[payload.samplerCacheIndex].sampler;
        } catch (...) {
            allocator_->destroy(payload.image);
            throw;
        }

        return payload;
    }

    TextureHandle VulkanResourceRegistry::registerTexture(
        VulkanTexturePayload& payload) {
        const TextureHandle handle = textureVault_.allocate(payload);
        // The indexed material table's shaders sample 2D: a 3D view stays out
        // of it (its slot keeps the fallback).
        if (indexedTextureTable_.active() &&
            payload.image.viewType != VK_IMAGE_VIEW_TYPE_3D) {
            if (handle.getIndex() >= indexedTextureTable_.maximumCapacity()) {
                uploads_->flush();
                textureVault_.free(handle);
                releaseSampler(payload.samplerCacheIndex);
                if (payload.residentView != VK_NULL_HANDLE)
                    vkDestroyImageView(device_, payload.residentView, nullptr);
                allocator_->destroy(payload.image);
                throw std::runtime_error(
                    "Indexed material texture table capacity was exhausted");
            }
            const uint32_t frameIndex = scheduler_->currentFrameIndex();
            if (handle.getIndex() >=
                    indexedTextureTable_.frameCapacity(frameIndex) &&
                frameOpen()) {
                uploads_->flush();
                textureVault_.free(handle);
                releaseSampler(payload.samplerCacheIndex);
                if (payload.residentView != VK_NULL_HANDLE)
                    vkDestroyImageView(device_, payload.residentView, nullptr);
                allocator_->destroy(payload.image);
                throw std::runtime_error(
                    "Indexed material texture-table growth must occur at a "
                    "frame boundary");
            }
            // Between frames the current slot's last submission may still be
            // executing (its wait is in the next beginFrame): growing would
            // destroy a descriptor pool in use. The write below raises the
            // logical capacity, and beginFrame grows the slot after its wait,
            // as it does for the other slot.
            if (!scheduler_->slotInFlight(frameIndex))
                indexedTextureTable_.ensureFrameCapacity(
                    frameIndex, handle.getIndex() + 1);
            writeTextureSlot(handle, payload);
            // Pre-frame publication can batch descriptor synchronization into
            // beginFrame. Mid-frame publication must make the current
            // fence-owned set visible before draw submission.
            if (frameOpen()) {
                indexedTextureTable_.synchronizeFrame(
                    frameIndex);
            }
        }
        return handle;
    }

    TextureHandle VulkanResourceRegistry::allocateTexture(const TextureDesc& desc,
        std::span<const std::byte> pixelBytes) {
        if (!validTextureTopology(desc)) {
            throw std::invalid_argument(
                "Texture dimensions, layers, mips, or topology are invalid");
        }
        if (pixelBytes.empty()) {
            throw std::invalid_argument("Texture pixel data must be nonempty");
        }

        const size_t expectedBytes = static_cast<size_t>(textureDataSize(desc));
        if (bytesPerBlock(desc.format) == 0 || pixelBytes.size() != expectedBytes) {
            throw std::invalid_argument("Texture pixel data size does not match the descriptor");
        }

        VulkanTexturePayload payload = createTexturePayload(desc);

        try {
            CpuScope uploadScheduleScope(
                profiler_, "cpu.texture.upload_schedule");
            uploads_->enqueueImageUpload(
                payload.image, pixelBytes, ResourceState::ShaderResource);
        } catch (...) {
            releaseSampler(payload.samplerCacheIndex);
            allocator_->destroy(payload.image);
            throw;
        }

        return registerTexture(payload);
    }

    VkImageView VulkanResourceRegistry::createLevelView(const VulkanImageResource& image,
        uint32_t firstLevel) const {
        VkImageViewCreateInfo info{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        info.image = image.image;
        info.viewType = image.viewType;
        info.format = image.format;
        info.subresourceRange = { image.aspect, firstLevel, image.mipLevels - firstLevel, 0,
            image.arrayLayers };
        VkImageView view = VK_NULL_HANDLE;
        const VkResult result = vkCreateImageView(device_, &info, nullptr, &view);
        if (result != VK_SUCCESS)
            throw std::runtime_error("vkCreateImageView(texture resident levels) failed");
        return view;
    }

    void VulkanResourceRegistry::writeTextureSlot(TextureHandle handle,
        const VulkanTexturePayload& payload) {
        indexedTextureTable_.write(handle.getIndex(), payload.sampledView(),
            handle.getIndex(), payload.sampler);
    }

    TextureHandle VulkanResourceRegistry::allocateTextureLevels(const TextureDesc& desc,
        uint32_t firstResidentLevel, std::span<const std::byte> levelBytes) {
        if (!progressiveTextureTopology(desc) || firstResidentLevel >= desc.mipLevels) {
            throw std::invalid_argument(
                "Progressive textures need one 2D layer and a resident level range");
        }
        if (firstResidentLevel == 0) return allocateTexture(desc, levelBytes);
        if (bytesPerBlock(desc.format) == 0 || levelBytes.size() != textureLevelRangeDataSize(
                desc, firstResidentLevel, desc.mipLevels - firstResidentLevel)) {
            throw std::invalid_argument("Texture level data size does not match the descriptor");
        }

        VulkanTexturePayload payload = createTexturePayload(desc);
        try {
            CpuScope uploadScheduleScope(profiler_, "cpu.texture.upload_schedule");
            uploads_->enqueueImageLevelUpload(payload.image, firstResidentLevel,
                desc.mipLevels - firstResidentLevel, levelBytes, ResourceState::ShaderResource);
            payload.residentView = createLevelView(payload.image, firstResidentLevel);
        } catch (...) {
            uploads_->flush();
            releaseSampler(payload.samplerCacheIndex);
            allocator_->destroy(payload.image);
            throw;
        }
        payload.firstResidentLevel = firstResidentLevel;
        payload.firstUploadedLevel = firstResidentLevel;
        return registerTexture(payload);
    }

    void VulkanResourceRegistry::uploadTextureLevels(TextureHandle handle,
        uint32_t firstLevel, std::span<const std::byte> levelBytes) {
        VulkanTexturePayload* payload = textureVault_.get(handle);
        if (payload == nullptr || payload->retired ||
            firstLevel >= payload->firstUploadedLevel) {
            throw std::invalid_argument(
                "Texture level upload needs a live texture and levels finer than its resident ones");
        }
        const TextureDesc desc{ .width = payload->width, .height = payload->height,
            .format = payload->format, .mipLevels = payload->image.mipLevels };
        const uint32_t levelCount = payload->firstUploadedLevel - firstLevel;
        if (levelBytes.size() != textureLevelRangeDataSize(desc, firstLevel, levelCount)) {
            throw std::invalid_argument("Texture level data size does not match the range");
        }
        VkImageView view = VK_NULL_HANDLE;
        {
            CpuScope uploadScheduleScope(profiler_, "cpu.texture.upload_schedule");
            if (firstLevel != 0) view = createLevelView(payload->image, firstLevel);
            try {
                uploads_->enqueueImageLevelUpload(payload->image, firstLevel, levelCount,
                    levelBytes, ResourceState::ShaderResource);
            } catch (...) {
                if (view != VK_NULL_HANDLE) vkDestroyImageView(device_, view, nullptr);
                throw;
            }
        }
        payload->firstUploadedLevel = firstLevel;
        pendingResidency_.push_back({ handle, view, firstLevel });
    }

    void VulkanResourceRegistry::sealTextureResidency() {
        sealedResidency_.insert(sealedResidency_.end(), pendingResidency_.begin(),
            pendingResidency_.end());
        pendingResidency_.clear();
    }

    void VulkanResourceRegistry::applyTextureResidency() {
        for (const TextureResidencySwitch& change : sealedResidency_) {
            VulkanTexturePayload* payload = textureVault_.get(change.handle);
            if (payload == nullptr || payload->retired) {
                if (change.view != VK_NULL_HANDLE) scheduler_->retireImageView(change.view);
                continue;
            }
            if (payload->residentView != VK_NULL_HANDLE)
                scheduler_->retireImageView(payload->residentView);
            payload->residentView = change.view;
            payload->firstResidentLevel = change.firstLevel;
            if (indexedTextureTable_.active()) writeTextureSlot(change.handle, *payload);
            // The editor preview samples the old view: release it once the
            // frames that drew it complete; the bridge makes a new one.
            if (payload->editorDescriptor != VK_NULL_HANDLE) {
                scheduler_->retireCallback({ &VulkanResourceRegistry::releaseEditorDescriptor,
                    this, { reinterpret_cast<uint64_t>(payload->editorDescriptor), 0, 0, 0 } });
                payload->editorDescriptor = VK_NULL_HANDLE;
            }
        }
        sealedResidency_.clear();
    }

    void VulkanResourceRegistry::releaseEditorDescriptor(void* user,
        const VulkanDeletionArguments& arguments) {
        auto& self = *static_cast<VulkanResourceRegistry*>(user);
        const auto descriptor = reinterpret_cast<VkDescriptorSet>(arguments[0]);
        if (descriptor != VK_NULL_HANDLE && self.editorRelease_ != nullptr)
            self.editorRelease_(self.editorReleaseOwner_, descriptor);
    }

    void VulkanResourceRegistry::freeTexture(TextureHandle handle) {
        auto* payload = textureVault_.get(handle);
        if (payload && !payload->retired) {
            indexedTextureTable_.writeFallback(
                handle.getIndex(), handle.getIndex());
            if (indexedTextureTable_.active() &&
                frameOpen()) {
                indexedTextureTable_.synchronizeFrame(
                    scheduler_->currentFrameIndex());
            }
            const uint32_t samplerCacheIndex = payload->samplerCacheIndex;
            VkDescriptorSet editorDescriptor = payload->editorDescriptor;
            VulkanImageResource image = payload->image;
            // M7.9.4c: as for arenas, a deferred upload is acquired first.
            uploads_->requireDeferredFor(image.image);
            payload->retired = true;
            ++retiredTextureCount_;
            if (payload->residentView != VK_NULL_HANDLE) {
                scheduler_->retireImageView(payload->residentView);
                payload->residentView = VK_NULL_HANDLE;
            }
            for (auto* switches : { &pendingResidency_, &sealedResidency_ }) {
                std::erase_if(*switches, [&](const TextureResidencySwitch& change) {
                    if (change.handle != handle) return false;
                    if (change.view != VK_NULL_HANDLE) scheduler_->retireImageView(change.view);
                    return true;
                });
            }

            // R4c.1: once the texture's last frame has completed, the editor
            // descriptor and the vault slot are released and the image is
            // destroyed.
            scheduler_->retireCallback({ &VulkanResourceRegistry::releaseRetiredTexture,
                this, { handle.id,
                    reinterpret_cast<uint64_t>(editorDescriptor), 0, 0 } });
            scheduler_->retire(image);

            releaseSampler(samplerCacheIndex);
        }
    }

    void VulkanResourceRegistry::releaseRetiredTexture(void* user,
        const VulkanDeletionArguments& arguments) {
        auto& self = *static_cast<VulkanResourceRegistry*>(user);
        const TextureHandle handle{ static_cast<uint32_t>(arguments[0]) };
        const auto editorDescriptor =
            reinterpret_cast<VkDescriptorSet>(arguments[1]);
        if (editorDescriptor != VK_NULL_HANDLE && self.editorRelease_ != nullptr)
            self.editorRelease_(self.editorReleaseOwner_, editorDescriptor);
        self.textureVault_.free(handle);
        if (self.retiredTextureCount_ != 0) --self.retiredTextureCount_;
    }

    MaterialBinding VulkanResourceRegistry::allocateCanonicalMaterial(
        const CanonicalMaterialAsset& asset) {
        const bool deferred = asset.packed.closureClass ==
                static_cast<uint32_t>(MaterialClosureClass::StandardDeferred) &&
            asset.pipelineState.shaderProgram == ShaderProgram::CanonicalPbrGBuffer &&
            asset.pipelineState.renderPass == RenderPassClass::GBuffer;
        const bool complexProgram =
            asset.pipelineState.shaderProgram ==
                ShaderProgram::CanonicalComplexOpaqueForward ||
            asset.pipelineState.shaderProgram ==
                ShaderProgram::CanonicalComplexForward;
        const bool forward = asset.packed.closureClass !=
                static_cast<uint32_t>(MaterialClosureClass::StandardDeferred) &&
            asset.packed.closureClass !=
                static_cast<uint32_t>(MaterialClosureClass::Invalid) &&
            complexProgram &&
            asset.pipelineState.renderPass == RenderPassClass::Forward;
        const bool transparent = asset.packed.closureClass !=
                static_cast<uint32_t>(MaterialClosureClass::Invalid) &&
            complexProgram &&
            asset.pipelineState.renderPass == RenderPassClass::Transparent;
        if (asset.packed.schemaVersion != PackedGpuMaterial::SchemaVersion ||
            (!deferred && !forward && !transparent))
            throw std::invalid_argument("canonical material asset has an incompatible contract");

        std::array<VulkanTexturePayload*, PackedGpuMaterial::MaxTextureUses> textures{};
        for (size_t index = 0; index < textures.size(); ++index) {
            textures[index] = textureVault_.get(asset.textures[index]);
            if (!textures[index] || textures[index]->retired)
                throw std::invalid_argument("canonical material has an invalid texture handle");
        }

        VulkanMaterialPayload materialPayload{};
        materialPayload.pipeline = pipelines_->getOrCreatePipeline(asset.pipelineState);
        PipelineStateDesc mirroredPipelineState = asset.pipelineState;
        if (mirroredPipelineState.renderPass ==
                RenderPassClass::Transparent &&
            mirroredPipelineState.cullMode != CullMode::None) {
            mirroredPipelineState.frontFace =
                mirroredPipelineState.frontFace == FrontFace::Clockwise
                ? FrontFace::CounterClockwise : FrontFace::Clockwise;
            materialPayload.mirroredPipeline =
                pipelines_->getOrCreatePipeline(mirroredPipelineState);
        }
        else {
            materialPayload.mirroredPipeline = materialPayload.pipeline;
        }
        materialPayload.renderQueue = forward || transparent
            ? (asset.pipelineState.blendMode == BlendMode::Opaque
                ? RenderQueue::ForwardOpaque : RenderQueue::Transparent)
            : RenderQueue::Opaque;
        materialPayload.packed = asset.packed;
        (void)applyMaterialProjectSettings(materialPayload.packed,
            materialProjectSettings_);   // M9d D4, D5
        materialPayload.packedRevision = 1;

        const MaterialHandle material = materialVault_.allocate(materialPayload);
        try {
            ensureCanonicalMaterialCapacity(
                material.getIndex() + 1u);
            for (uint32_t frame = 0; frame <
                VulkanFrameScheduler::FramesInFlight; ++frame) {
                const auto sets = indexedTextureTable_.descriptorSets(frame);
                if (sets[0] == VK_NULL_HANDLE ||
                    sets[1] == VK_NULL_HANDLE) {
                    throw std::runtime_error(
                        "Indexed material descriptor sets are unavailable");
                }
            }
        }
        catch (...) {
            materialVault_.free(material);
            throw;
        }
        ++materialRevision_;
        VulkanMaterialPayload* stored =
            materialVault_.get(material);
        return { material, stored->pipeline, stored->renderQueue,
            makeOpaqueSortKey(stored->pipeline, material) };
    }

    void VulkanResourceRegistry::updateCanonicalMaterial(MaterialHandle handle,
        const PackedGpuMaterial& material) {
        VulkanMaterialPayload* payload = materialVault_.get(handle);
        if (!payload)
            throw std::invalid_argument("canonical material update handle is invalid");
        if (material.schemaVersion != PackedGpuMaterial::SchemaVersion ||
            material.closureClass != payload->packed.closureClass)
            throw std::invalid_argument("canonical material update changes its schema or closure");
        payload->packed = material;
        (void)applyMaterialProjectSettings(payload->packed,
            materialProjectSettings_);   // M9d D4, D5
        ++payload->packedRevision;
        if (payload->packedRevision == 0) payload->packedRevision = 1;
        ++materialRevision_;
    }

    void VulkanResourceRegistry::setMaterialProjectSettings(
        const MaterialProjectSettings& settings) {
        if (settings == materialProjectSettings_) return;
        materialProjectSettings_ = settings;
        bool changed = false;
        materialVault_.forEach([&](VulkanMaterialPayload& material) {
            if (!applyMaterialProjectSettings(material.packed, settings)) return;
            ++material.packedRevision;
            if (material.packedRevision == 0) material.packedRevision = 1;
            changed = true;
        });
        if (changed) ++materialRevision_;
    }

    void VulkanResourceRegistry::freeMaterial(MaterialHandle handle) {
        auto* payload = materialVault_.get(handle);
        if (!payload) {
            return;
        }

        materialVault_.free(handle);
        ++materialRevision_;
    }

    void VulkanResourceRegistry::createCanonicalMaterialBuffers(
        uint32_t capacity) {
        if (capacity == 0 ||
            capacity > canonicalMaterialMaximumCapacity_) {
            throw std::invalid_argument(
                "canonical material buffer capacity is outside the device limit");
        }
        const VkDeviceSize bytes =
            static_cast<VkDeviceSize>(capacity) *
            sizeof(PackedGpuMaterial);
        std::array<VulkanBufferResource,
            VulkanFrameScheduler::FramesInFlight>
            replacement{};
        try {
            for (VulkanBufferResource& buffer :
                replacement) {
                buffer = allocator_->createBuffer(bytes,
                    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                    true,
                    ProfileMemoryCategory::MaterialGpu);
            }
        }
        catch (...) {
            for (VulkanBufferResource& buffer :
                replacement) {
                allocator_->destroy(buffer);
            }
            throw;
        }

        if (canonicalMaterialCapacity_ != 0 && frameOpen()) {
            for (VulkanBufferResource& buffer :
                replacement) {
                allocator_->destroy(buffer);
            }
            throw std::logic_error(
                "canonical material buffers may grow only at a frame boundary");
        }
        // R4c.2: no drain. A slot that is not in flight swaps now; an
        // in-flight slot parks its replacement until its retirement (its
        // next upload follows the swap).
        for (uint32_t frame = 0;
            frame < VulkanFrameScheduler::FramesInFlight;
            ++frame) {
            allocator_->destroy(pendingMaterialBuffers_[frame]);
            pendingMaterialSlots_[frame] = scheduler_->slotInFlight(frame);
            if (pendingMaterialSlots_[frame]) {
                pendingMaterialBuffers_[frame] = replacement[frame];
                continue;
            }
            allocator_->destroy(canonicalMaterialBuffers_[frame]);
            canonicalMaterialBuffers_[frame] = replacement[frame];
            indexedTextureTable_.bindMaterialBuffer(
                frame,
                canonicalMaterialBuffers_[frame].buffer,
                canonicalMaterialBuffers_[frame].size);
        }
        canonicalMaterialCapacity_ = capacity;
        materialVault_.forEach(
            [](VulkanMaterialPayload& material) {
                material.uploadedPackedRevisions.fill(0);
            });
    }

    bool VulkanResourceRegistry::swapRetiredSlot(uint32_t slot) {
        if (!pendingMaterialSlots_[slot]) return false;
        allocator_->destroy(canonicalMaterialBuffers_[slot]);
        canonicalMaterialBuffers_[slot] = pendingMaterialBuffers_[slot];
        pendingMaterialBuffers_[slot] = {};
        pendingMaterialSlots_[slot] = false;
        indexedTextureTable_.bindMaterialBuffer(slot,
            canonicalMaterialBuffers_[slot].buffer,
            canonicalMaterialBuffers_[slot].size);
        return true;
    }

    void VulkanResourceRegistry::ensureCanonicalMaterialCapacity(
        uint32_t requiredCapacity) {
        if (requiredCapacity <=
            canonicalMaterialCapacity_) {
            return;
        }
        if (requiredCapacity >
            canonicalMaterialMaximumCapacity_) {
            throw std::overflow_error(
                "canonical material table exhausted the device storage-buffer limit");
        }
        createCanonicalMaterialBuffers(
            nextMaterialTableCapacity(
                canonicalMaterialCapacity_,
                requiredCapacity,
                canonicalMaterialMaximumCapacity_));
    }

    void VulkanResourceRegistry::uploadCanonicalMaterialsForFrame(uint32_t frameIndex) {
        if (frameIndex >= canonicalMaterialBuffers_.size())
            throw std::out_of_range("canonical material frame index is invalid");
        VulkanBufferResource& buffer = canonicalMaterialBuffers_[frameIndex];
        materialVault_.forEachIndexed([&](MaterialHandle handle,
            VulkanMaterialPayload& material) {
            if (handle.getIndex() >=
                canonicalMaterialCapacity_)
                throw std::overflow_error("canonical material table capacity exceeded");
            uint64_t& uploadedRevision =
                material.uploadedPackedRevisions[frameIndex];
            uint64_t nextUploadedRevision = uploadedRevision;
            if (!consumeMaterialUploadRevision(material.packedRevision,
                nextUploadedRevision)) return;
            allocator_->write(buffer,
                static_cast<VkDeviceSize>(handle.getIndex()) * sizeof(PackedGpuMaterial),
                std::as_bytes(std::span(&material.packed, size_t{ 1 })));
            uploadedRevision = nextUploadedRevision;
        });
    }

    uint32_t VulkanResourceRegistry::acquireSampler(const SamplerDesc& desc) {
        // M7-AF: texture-quality samplers take the current setting; fixed
        // ones their own level. Both are clamped to the device limit.
        const uint32_t anisotropy =
            desc.anisotropy == SamplerAnisotropy::TextureQuality
                ? textureAnisotropy_
                : effectiveTextureAnisotropy(desc.maxAnisotropy, maxSamplerAnisotropy_);
        for (uint32_t index = 0; index < samplerCache_.size(); ++index) {
            CachedSampler& cached = samplerCache_[index];
            if (cached.desc == desc && cached.anisotropy == anisotropy) {
                ++cached.referenceCount;
                return index;
            }
        }

        const auto toVkFilter = [](FilterMode mode) {
            return mode == FilterMode::Nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
        };
        const auto toVkAddressMode = [](SamplerAddressMode mode) {
            switch (mode) {
            case SamplerAddressMode::Repeat: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
            case SamplerAddressMode::MirroredRepeat:
                return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
            case SamplerAddressMode::ClampToEdge:
                return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            }
            return VK_SAMPLER_ADDRESS_MODE_REPEAT;
        };
        const auto toVkCompareOp = [](SamplerCompareOp operation) {
            switch (operation) {
            case SamplerCompareOp::Never: return VK_COMPARE_OP_NEVER;
            case SamplerCompareOp::Less: return VK_COMPARE_OP_LESS;
            case SamplerCompareOp::LessOrEqual: return VK_COMPARE_OP_LESS_OR_EQUAL;
            case SamplerCompareOp::Greater: return VK_COMPARE_OP_GREATER;
            case SamplerCompareOp::GreaterOrEqual:
                return VK_COMPARE_OP_GREATER_OR_EQUAL;
            case SamplerCompareOp::Always: return VK_COMPARE_OP_ALWAYS;
            }
            return VK_COMPARE_OP_NEVER;
        };

        VkSamplerCreateInfo samplerInfo{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        samplerInfo.magFilter = toVkFilter(desc.magFilter);
        samplerInfo.minFilter = toVkFilter(desc.minFilter);
        samplerInfo.mipmapMode = desc.mipmapFilter == MipmapFilterMode::Nearest
            ? VK_SAMPLER_MIPMAP_MODE_NEAREST : VK_SAMPLER_MIPMAP_MODE_LINEAR;
        samplerInfo.addressModeU = toVkAddressMode(desc.addressU);
        samplerInfo.addressModeV = toVkAddressMode(desc.addressV);
        samplerInfo.addressModeW = toVkAddressMode(desc.addressW);
        samplerInfo.minLod = static_cast<float>(desc.minLod);
        samplerInfo.maxLod = static_cast<float>(desc.maxLod);
        samplerInfo.anisotropyEnable = anisotropy > 1 ? VK_TRUE : VK_FALSE;
        samplerInfo.maxAnisotropy = static_cast<float>(anisotropy);
        samplerInfo.compareEnable = desc.compareEnable ? VK_TRUE : VK_FALSE;
        samplerInfo.compareOp = toVkCompareOp(desc.compareOp);

        VkSampler sampler = VK_NULL_HANDLE;
        if (vkCreateSampler(device_, &samplerInfo, nullptr,
                &sampler) != VK_SUCCESS) {
            throw std::runtime_error("Failed to create texture sampler.");
        }
        samplerCache_.push_back(CachedSampler{
            .desc = desc,
            .anisotropy = anisotropy,
            .sampler = sampler,
            .referenceCount = 1,
        });
        return static_cast<uint32_t>(samplerCache_.size() - 1);
    }

    void VulkanResourceRegistry::releaseSampler(uint32_t cacheIndex) noexcept {
        if (cacheIndex >= samplerCache_.size()) {
            return;
        }
        CachedSampler& cached = samplerCache_[cacheIndex];
        if (cached.referenceCount > 0) {
            --cached.referenceCount;
        }
    }

    uint32_t VulkanResourceRegistry::setTextureAnisotropy(uint32_t requested) {
        if (frameOpen())
            throw std::logic_error("Texture anisotropy can only change between frames");
        const uint32_t previousLevel = textureAnisotropy_;
        const uint32_t level = effectiveTextureAnisotropy(requested, maxSamplerAnisotropy_);
        if (level == previousLevel) return level;

        // Create every replacement sampler first, so a failed vkCreateSampler
        // leaves all textures on the previous level.
        textureAnisotropy_ = level;
        std::vector<uint32_t> replacements;
        try {
            for (size_t index = 0; index < samplerCache_.size(); ++index) {
                const CachedSampler cached = samplerCache_[index];
                if (cached.referenceCount == 0 || cached.anisotropy != previousLevel ||
                    cached.desc.anisotropy != SamplerAnisotropy::TextureQuality)
                    continue;
                replacements.push_back(acquireSampler(cached.desc));
            }
        } catch (...) {
            for (const uint32_t replacement : replacements) releaseSampler(replacement);
            textureAnisotropy_ = previousLevel;
            throw;
        }

        textureVault_.forEachIndexed([&](TextureHandle handle, VulkanTexturePayload& payload) {
            if (payload.retired || payload.samplerCacheIndex >= samplerCache_.size()) return;
            const CachedSampler& current = samplerCache_[payload.samplerCacheIndex];
            if (current.desc.anisotropy != SamplerAnisotropy::TextureQuality ||
                current.anisotropy == level)
                return;
            const SamplerDesc desc = current.desc;
            const VkSampler previous = payload.sampler;
            const uint32_t replacement = acquireSampler(desc); // cached above: no creation
            releaseSampler(payload.samplerCacheIndex);
            payload.samplerCacheIndex = replacement;
            payload.sampler = samplerCache_[replacement].sampler;
            if (indexedTextureTable_.active())
                indexedTextureTable_.replaceSampler(handle.getIndex(), previous, payload.sampler);
        });
        for (const uint32_t replacement : replacements) releaseSampler(replacement);
        return level;
    }

    void VulkanResourceRegistry::cleanupSamplerCache() noexcept {
        if (device_ == VK_NULL_HANDLE) {
            samplerCache_.clear();
            return;
        }
        for (CachedSampler& cached : samplerCache_) {
            if (cached.sampler != VK_NULL_HANDLE) {
                vkDestroySampler(device_, cached.sampler, nullptr);
                cached.sampler = VK_NULL_HANDLE;
            }
        }
        samplerCache_.clear();
    }

    uint64_t VulkanResourceRegistry::liveSamplerCount() const noexcept {
        return static_cast<uint64_t>(std::count_if(
            samplerCache_.begin(), samplerCache_.end(),
            [](const CachedSampler& cached) {
                return cached.referenceCount > 0;
            }));
    }

    void VulkanResourceRegistry::destroyResources() noexcept {
        geometryVault_.forEach([this](VulkanGeometryPayload& payload) {
            if (payload.arenaAllocation) {
                if (!payload.ownsArenaBuffers) return;
                allocator_->destroy(payload.vertexBuffer);
                allocator_->destroy(payload.arenaUInt16IndexBuffer);
                allocator_->destroy(payload.arenaUInt32IndexBuffer);
            }
            else {
                allocator_->destroy(payload.vertexBuffer);
                allocator_->destroy(payload.indexBuffer);
            }
            });

        textureVault_.forEach([this](VulkanTexturePayload& payload) {
            if (payload.retired) return;
            if (payload.residentView != VK_NULL_HANDLE)
                vkDestroyImageView(device_, payload.residentView, nullptr);
            allocator_->destroy(payload.image);
            });
        for (auto* switches : { &pendingResidency_, &sealedResidency_ }) {
            for (const TextureResidencySwitch& change : *switches)
                if (change.view != VK_NULL_HANDLE)
                    vkDestroyImageView(device_, change.view, nullptr);
            switches->clear();
        }
        cleanupSamplerCache();
        for (VulkanBufferResource& buffer : canonicalMaterialBuffers_)
            allocator_->destroy(buffer);
        for (VulkanBufferResource& buffer : pendingMaterialBuffers_)
            allocator_->destroy(buffer);
        pendingMaterialSlots_ = {};
    }

    void VulkanResourceRegistry::reset() noexcept {
        canonicalMaterialCapacity_ = 0;
        canonicalMaterialMaximumCapacity_ = 0;
        retiredTextureCount_ = 0;
    }

} // namespace Iridium
