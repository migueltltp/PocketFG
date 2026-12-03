#pragma once

#include "ahb_image_bridge.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>

namespace lsfg_android {

template <uint32_t Size>
class PocketFgFingerprintLevel {
public:
    static constexpr uint32_t kSize = Size;
    static constexpr uint32_t kBytes = kSize * kSize * 4;

    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory imageMemory = VK_NULL_HANDLE;

    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory bufferMemory = VK_NULL_HANDLE;

    void *mapped = nullptr;

    bool attempted = false;
    bool available = false;
    bool previousValid = false;
    bool lastComparable = false;
    bool lastIdentical = false;

    uint32_t previousWidth = 0;
    uint32_t previousHeight = 0;

    std::array<uint8_t, kBytes> previous{};

    uint64_t samples = 0;
    uint64_t unique = 0;
    uint64_t duplicates = 0;
    uint64_t skipped = 0;
    uint64_t compareNs = 0;

    explicit PocketFgFingerprintLevel(VulkanSession &session)
        : vk(session) {}

    ~PocketFgFingerprintLevel() {
        reset();
    }

    PocketFgFingerprintLevel(const PocketFgFingerprintLevel &) = delete;

    PocketFgFingerprintLevel &operator=(
        const PocketFgFingerprintLevel &) = delete;

    uint32_t findMemoryType(
            uint32_t bits,
            VkMemoryPropertyFlags required) {

        VkPhysicalDeviceMemoryProperties props{};

        auto fn = reinterpret_cast<
            PFN_vkGetPhysicalDeviceMemoryProperties>(
                vkGetInstanceProcAddr(
                    vk.instance,
                    "vkGetPhysicalDeviceMemoryProperties"));

        if (!fn) return UINT32_MAX;

        fn(vk.physicalDevice, &props);

        for (uint32_t i = 0;
             i < props.memoryTypeCount; ++i) {

            if ((bits & (1u << i)) &&
                (props.memoryTypes[i].propertyFlags &
                 required) == required) {
                return i;
            }
        }

        return UINT32_MAX;
    }

    bool initialize() {
        if (attempted) return available;
        attempted = true;

        auto getFormatProperties = reinterpret_cast<
            PFN_vkGetPhysicalDeviceFormatProperties>(
                vkGetInstanceProcAddr(
                    vk.instance,
                    "vkGetPhysicalDeviceFormatProperties"));

        if (!getFormatProperties) return false;

        VkFormatProperties formatProps{};

        getFormatProperties(
            vk.physicalDevice,
            VK_FORMAT_R8G8B8A8_UNORM,
            &formatProps);

        const VkFormatFeatureFlags required =
            VK_FORMAT_FEATURE_BLIT_SRC_BIT |
            VK_FORMAT_FEATURE_BLIT_DST_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;

        if ((formatProps.optimalTilingFeatures &
             required) != required) {
            return false;
        }

        VkImageCreateInfo imageInfo{};
        imageInfo.sType =
            VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        imageInfo.imageType = VK_IMAGE_TYPE_2D;
        imageInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
        imageInfo.extent = {kSize, kSize, 1};
        imageInfo.mipLevels = 1;
        imageInfo.arrayLayers = 1;
        imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageInfo.usage =
            VK_IMAGE_USAGE_TRANSFER_DST_BIT |
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

        if (vk.fn.vkCreateImage(
                vk.device, &imageInfo, nullptr,
                &image) != VK_SUCCESS) {
            return false;
        }

        VkMemoryRequirements imageReq{};

        vk.fn.vkGetImageMemoryRequirements(
            vk.device, image, &imageReq);

        uint32_t type = findMemoryType(
            imageReq.memoryTypeBits,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

        if (type == UINT32_MAX) return false;

        VkMemoryAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc.allocationSize = imageReq.size;
        alloc.memoryTypeIndex = type;

        if (vk.fn.vkAllocateMemory(
                vk.device, &alloc, nullptr,
                &imageMemory) != VK_SUCCESS) {
            return false;
        }

        if (vk.fn.vkBindImageMemory(
                vk.device, image,
                imageMemory, 0) != VK_SUCCESS) {
            return false;
        }

        VkBufferCreateInfo bufferInfo{};
        bufferInfo.sType =
            VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = kBytes;
        bufferInfo.usage =
            VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bufferInfo.sharingMode =
            VK_SHARING_MODE_EXCLUSIVE;

        if (vk.fn.vkCreateBuffer(
                vk.device, &bufferInfo, nullptr,
                &buffer) != VK_SUCCESS) {
            return false;
        }

        VkMemoryRequirements bufferReq{};

        vk.fn.vkGetBufferMemoryRequirements(
            vk.device, buffer, &bufferReq);

        const VkMemoryPropertyFlags hostFlags =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

        type = findMemoryType(
            bufferReq.memoryTypeBits,
            hostFlags |
            VK_MEMORY_PROPERTY_HOST_CACHED_BIT);

        if (type == UINT32_MAX) {
            type = findMemoryType(
                bufferReq.memoryTypeBits,
                hostFlags);
        }

        if (type == UINT32_MAX) return false;

        alloc.allocationSize = bufferReq.size;
        alloc.memoryTypeIndex = type;

        if (vk.fn.vkAllocateMemory(
                vk.device, &alloc, nullptr,
                &bufferMemory) != VK_SUCCESS) {
            return false;
        }

        if (vk.fn.vkBindBufferMemory(
                vk.device, buffer,
                bufferMemory, 0) != VK_SUCCESS) {
            return false;
        }

        if (vk.fn.vkMapMemory(
                vk.device, bufferMemory, 0,
                VK_WHOLE_SIZE, 0,
                &mapped) != VK_SUCCESS) {
            mapped = nullptr;
            return false;
        }

        available = true;
        return true;
    }

    // The source must already be in TRANSFER_SRC_OPTIMAL
    // and owned by this session's queue.
    bool record(VkCommandBuffer cb, const AhbImage &src) {

        if (src.format != VK_FORMAT_R8G8B8A8_UNORM ||
            src.extent.width == 0 ||
            src.extent.height == 0 ||
            !initialize()) {

            ++skipped;
            previousValid = false;
            return false;
        }

        VkImageMemoryBarrier barrier{};

        barrier.sType =
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.dstAccessMask =
            VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout =
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.srcQueueFamilyIndex =
            VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex =
            VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image;
        barrier.subresourceRange =
            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

        vk.fn.vkCmdPipelineBarrier(
            cb,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &barrier);

        VkImageBlit region{};

        region.srcSubresource =
            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};

        region.srcOffsets[1] = {
            static_cast<int32_t>(src.extent.width),
            static_cast<int32_t>(src.extent.height),
            1
        };

        region.dstSubresource =
            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};

        region.dstOffsets[1] = {
            static_cast<int32_t>(kSize),
            static_cast<int32_t>(kSize),
            1
        };

        vk.fn.vkCmdBlitImage(
            cb,
            src.image,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1, &region, VK_FILTER_LINEAR);

        barrier.srcAccessMask =
            VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask =
            VK_ACCESS_TRANSFER_READ_BIT;
        barrier.oldLayout =
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout =
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

        vk.fn.vkCmdPipelineBarrier(
            cb,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &barrier);

        VkBufferImageCopy copy{};

        copy.imageSubresource =
            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {kSize, kSize, 1};

        vk.fn.vkCmdCopyImageToBuffer(
            cb, image,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            buffer, 1, &copy);

        VkBufferMemoryBarrier hostBarrier{};

        hostBarrier.sType =
            VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        hostBarrier.srcAccessMask =
            VK_ACCESS_TRANSFER_WRITE_BIT;
        hostBarrier.dstAccessMask =
            VK_ACCESS_HOST_READ_BIT;
        hostBarrier.srcQueueFamilyIndex =
            VK_QUEUE_FAMILY_IGNORED;
        hostBarrier.dstQueueFamilyIndex =
            VK_QUEUE_FAMILY_IGNORED;
        hostBarrier.buffer = buffer;
        hostBarrier.offset = 0;
        hostBarrier.size = kBytes;

        vk.fn.vkCmdPipelineBarrier(
            cb,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_HOST_BIT,
            0, 0, nullptr, 1, &hostBarrier, 0, nullptr);

        return true;
    }

    // Call only after successful GPU completion.
    void consume(uint32_t width, uint32_t height) {
        lastComparable = false;
        lastIdentical = false;
        if (!available || !mapped) return;

        const auto start =
            std::chrono::steady_clock::now();

        const auto *pixels =
            static_cast<const uint8_t *>(mapped);

        bool identical =
            previousValid &&
            width == previousWidth &&
            height == previousHeight;

        lastComparable = identical;

        if (identical) {
            for (uint32_t i = 0; i < kBytes; i += 4) {
                if (pixels[i] != previous[i] ||
                    pixels[i + 1] != previous[i + 1] ||
                    pixels[i + 2] != previous[i + 2]) {
                    identical = false;
                    break;
                }
            }
        }

        lastIdentical = identical;

        if (identical) {
            ++duplicates;
        } else {
            ++unique;
        }

        std::memcpy(previous.data(), pixels, kBytes);

        previousValid = true;
        previousWidth = width;
        previousHeight = height;

        ++samples;

        compareNs +=
            std::chrono::duration_cast<
                std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() -
                    start).count();
    }

    void resetWindow() {
        samples = 0;
        unique = 0;
        duplicates = 0;
        skipped = 0;
        compareNs = 0;
    }

    void reset() {
        available = false;
        previousValid = false;

        if (vk.device == VK_NULL_HANDLE) return;

        if (mapped) {
            vk.fn.vkUnmapMemory(vk.device, bufferMemory);
            mapped = nullptr;
        }

        if (buffer != VK_NULL_HANDLE) {
            vk.fn.vkDestroyBuffer(
                vk.device, buffer, nullptr);
            buffer = VK_NULL_HANDLE;
        }

        if (bufferMemory != VK_NULL_HANDLE) {
            vk.fn.vkFreeMemory(
                vk.device, bufferMemory, nullptr);
            bufferMemory = VK_NULL_HANDLE;
        }

        if (image != VK_NULL_HANDLE) {
            vk.fn.vkDestroyImage(
                vk.device, image, nullptr);
            image = VK_NULL_HANDLE;
        }

        if (imageMemory != VK_NULL_HANDLE) {
            vk.fn.vkFreeMemory(
                vk.device, imageMemory, nullptr);
            imageMemory = VK_NULL_HANDLE;
        }
    }

private:
    VulkanSession &vk;
};


// PocketFG v0.1.18: dual-resolution verification.
// Diagnostics only: no capture or framegen rejection.
class PocketFgFingerprint
    : public PocketFgFingerprintLevel<64> {
public:
    using Base = PocketFgFingerprintLevel<64>;

    PocketFgFingerprintLevel<128> fine;

    bool coarseRecorded = false;
    bool fineRecorded = false;

    uint64_t bothDifferent = 0;
    uint64_t coarseMatchFineDifferent = 0;
    uint64_t coarseDifferentFineMatch = 0;
    uint64_t bothMatch = 0;
    uint64_t unverified = 0;

    explicit PocketFgFingerprint(VulkanSession &session)
        : Base(session), fine(session) {}

    void invalidate() {
        previousValid = false;
        fine.previousValid = false;
    }

    bool record(VkCommandBuffer cb, const AhbImage &src) {
        // Respect invalidation from the existing copy path.
        if (!previousValid) {
            fine.previousValid = false;
        }

        coarseRecorded = Base::record(cb, src);
        fineRecorded = fine.record(cb, src);

        if (!coarseRecorded || !fineRecorded) {
            invalidate();
        }

        return coarseRecorded || fineRecorded;
    }

    void consume(uint32_t width, uint32_t height) {
        if (coarseRecorded) {
            Base::consume(width, height);
        }

        if (fineRecorded) {
            fine.consume(width, height);
        }

        if (!coarseRecorded || !fineRecorded ||
            !lastComparable || !fine.lastComparable) {
            ++unverified;
        } else if (lastIdentical && fine.lastIdentical) {
            ++bothMatch;
        } else if (lastIdentical) {
            ++coarseMatchFineDifferent;
        } else if (fine.lastIdentical) {
            ++coarseDifferentFineMatch;
        } else {
            ++bothDifferent;
        }

        if (!coarseRecorded || !fineRecorded) {
            invalidate();
        }
    }

    void resetWindow() {
        Base::resetWindow();
        fine.resetWindow();

        bothDifferent = 0;
        coarseMatchFineDifferent = 0;
        coarseDifferentFineMatch = 0;
        bothMatch = 0;
        unverified = 0;
    }
};

} // namespace lsfg_android
