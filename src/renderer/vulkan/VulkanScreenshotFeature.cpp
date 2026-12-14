#include "VulkanScreenshotFeature.h"

#include "VulkanCommandList.h"
#include "VulkanFrameScheduler.h"

#include <exception>
#include <limits>

namespace Iridium {

    namespace {
        [[nodiscard]] std::optional<OutputScreenshotPixelFormat> screenshotFormat(
            VkFormat format) noexcept {
            switch (format) {
            case VK_FORMAT_R8G8B8A8_SRGB: return OutputScreenshotPixelFormat::Rgba8Srgb;
            case VK_FORMAT_B8G8R8A8_SRGB: return OutputScreenshotPixelFormat::Bgra8Srgb;
            case VK_FORMAT_R16G16B16A16_SFLOAT:
                return OutputScreenshotPixelFormat::Rgba16Float;
            default: return std::nullopt;
            }
        }
    }

    void VulkanScreenshotFeature::create(const VulkanFeatureContext& context) {
        context_ = &context;
    }

    void VulkanScreenshotFeature::destroy() noexcept {
        freeReadback();
        state_ = State::Idle;
        releaseOnRetire_ = false;
        context_ = nullptr;
    }

    VulkanFinalOutputReader VulkanScreenshotFeature::reader() noexcept {
        return { this, &wanted, &record };
    }

    bool VulkanScreenshotFeature::request(uint64_t requestId, std::string& diagnostic) {
        if (context_ == nullptr) {
            diagnostic = "The renderer is not initialized.";
            return false;
        }
        if (state_ != State::Idle) {
            diagnostic = "A screenshot is already in progress.";
            return false;
        }
        requestId_ = requestId;
        image_ = {};
        state_ = State::Armed;
        return true;
    }

    bool VulkanScreenshotFeature::wanted(const void* owner) {
        return static_cast<const VulkanScreenshotFeature*>(owner)->state_ == State::Armed;
    }

    void VulkanScreenshotFeature::record(void* owner, VkCommandBuffer commandBuffer,
        const VulkanCaptureHookPayload& source) {
        static_cast<VulkanScreenshotFeature*>(owner)->recordCopy(commandBuffer, source);
    }

    void VulkanScreenshotFeature::recordCopy(VkCommandBuffer commandBuffer,
        const VulkanCaptureHookPayload& source) {
        image_ = OutputScreenshotImage{
            .requestId = requestId_,
            .width = source.extent.width,
            .height = source.extent.height,
            .transport = stagedTransport_,
            .paperWhiteNits = stagedPaperWhiteNits_,
            .peakNits = stagedPeakNits_,
        };
        // A failure is reported through take(); the frame continues.
        const auto fail = [this](const char* why) {
            freeReadback();
            image_.failure = why;
            state_ = State::Ready;
        };
        const std::optional<OutputScreenshotPixelFormat> format =
            screenshotFormat(source.format);
        if (source.source == nullptr || !format) {
            fail("The display output format cannot be read back.");
            return;
        }
        image_.format = *format;
        const uint64_t bytes = uint64_t(source.extent.width) * source.extent.height *
            image_.bytesPerPixel();
        if (bytes == 0 || bytes > (std::numeric_limits<size_t>::max)()) {
            fail("The display output has no readable extent.");
            return;
        }
        try {
            // Cached host memory when the device has it: the pixels are read
            // (not written) by the CPU, possibly in large strided passes.
            constexpr VkMemoryPropertyFlags Coherent =
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            try {
                readback_ = context_->allocator.createBuffer(bytes,
                    VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                    Coherent | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, true,
                    ProfileMemoryCategory::CaptureReadback);
            }
            catch (const std::exception&) {
                readback_ = context_->allocator.createBuffer(bytes,
                    VK_BUFFER_USAGE_TRANSFER_DST_BIT, Coherent, true,
                    ProfileMemoryCategory::CaptureReadback);
            }
        }
        catch (const std::exception&) {
            fail("The screenshot readback buffer could not be allocated.");
            return;
        }
        if (readback_.mapped == nullptr) {
            fail("The screenshot readback buffer is not mapped.");
            return;
        }

        VulkanCommandList commands(commandBuffer);
        commands.transition(readback_, ResourceState::CopyDestination);
        VkBufferImageCopy copy{};
        copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        copy.imageExtent = { source.extent.width, source.extent.height, 1 };
        // The pass's barriers left the output in TransferSource.
        commands.copyImageToBuffer(*source.source, readback_, copy);
        // The copy's writes become visible to host reads after the fence.
        VkMemoryBarrier toHost{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
        toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &toHost, 0, nullptr, 0, nullptr);
        slot_ = context_->scheduler.currentFrameIndex();
        state_ = State::Recorded;
    }

    void VulkanScreenshotFeature::onFrameSlotRetired(uint32_t frameIndex) {
        if (state_ != State::Recorded || frameIndex != slot_) return;
        if (releaseOnRetire_) {
            releaseOnRetire_ = false;
            freeReadback();
            image_ = {};
            state_ = State::Idle;
            return;
        }
        image_.pixels = { static_cast<const std::byte*>(readback_.mapped),
            static_cast<size_t>(uint64_t(image_.width) * image_.height *
                image_.bytesPerPixel()) };
        state_ = State::Ready;
    }

    std::optional<OutputScreenshotImage> VulkanScreenshotFeature::take() {
        if (state_ != State::Ready) return std::nullopt;
        state_ = State::Taken;
        return image_;
    }

    void VulkanScreenshotFeature::release(uint64_t requestId) noexcept {
        if (state_ == State::Idle || requestId != requestId_) return;
        // A recorded copy still in flight keeps its buffer until the fence:
        // its release completes at retirement.
        if (state_ == State::Recorded) {
            releaseOnRetire_ = true;
            return;
        }
        freeReadback();
        image_ = {};
        state_ = State::Idle;
    }

    void VulkanScreenshotFeature::freeReadback() noexcept {
        if (readback_.isValid() && context_ != nullptr)
            context_->allocator.destroy(readback_);
        readback_ = {};
    }

} // namespace Iridium
