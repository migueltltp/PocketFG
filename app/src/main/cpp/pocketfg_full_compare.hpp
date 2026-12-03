#pragma once

#include "ahb_image_bridge.hpp"
#include "pocketfg_compare_spv.hpp"

#include <cstdint>

namespace lsfg_android {

class PocketFgFullCompare {
public:
    explicit PocketFgFullCompare(VulkanSession &session)
        : vk(session) {}

    ~PocketFgFullCompare() {
        reset();
    }

    PocketFgFullCompare(
        const PocketFgFullCompare &) = delete;

    PocketFgFullCompare &operator=(
        const PocketFgFullCompare &) = delete;

    bool available = false;
    bool previousValid = false;
    bool lastComparable = false;
    bool lastIdentical = false;

    uint64_t samples = 0;
    uint64_t identical = 0;
    uint64_t different = 0;
    uint64_t skipped = 0;

    void invalidate() {
        previousValid = false;
        lastComparable = false;
        lastIdentical = false;
    }

    void resetWindow() {
        samples = 0;
        identical = 0;
        different = 0;
        skipped = 0;
    }


    bool record(VkCommandBuffer cb,
                const AhbImage &src) {

        lastComparable = false;
        lastIdentical = false;
        pendingHistory = false;
        pendingComparison = false;

        if (src.image == VK_NULL_HANDLE ||
            src.format != VK_FORMAT_R8G8B8A8_UNORM ||
            !ensureInitialized(
                src.extent.width,
                src.extent.height)) {

            ++skipped;
            invalidate();
            return false;
        }

        const bool compare =
            previousValid && historyInitialized;

        if (compare && !bindCurrentImage(src)) {
            ++skipped;
            invalidate();
            return false;
        }

        const VkImageSubresourceRange range{
            VK_IMAGE_ASPECT_COLOR_BIT,
            0, 1, 0, 1
        };

        if (compare) {
            // Reset the result before shader execution.
            vk.fn.vkCmdFillBuffer(
                cb, resultBuffer,
                0, sizeof(uint32_t), 0u);

            const VkBufferMemoryBarrier resultReady{
                .sType =
                    VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
                .srcAccessMask =
                    VK_ACCESS_TRANSFER_WRITE_BIT,
                .dstAccessMask =
                    VK_ACCESS_SHADER_READ_BIT |
                    VK_ACCESS_SHADER_WRITE_BIT,
                .srcQueueFamilyIndex =
                    VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex =
                    VK_QUEUE_FAMILY_IGNORED,
                .buffer = resultBuffer,
                .offset = 0,
                .size = sizeof(uint32_t),
            };

            const VkImageMemoryBarrier currentReady{
                .sType =
                    VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .srcAccessMask =
                    VK_ACCESS_TRANSFER_READ_BIT,
                .dstAccessMask =
                    VK_ACCESS_SHADER_READ_BIT,
                .oldLayout =
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                .newLayout =
                    VK_IMAGE_LAYOUT_GENERAL,
                .srcQueueFamilyIndex =
                    VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex =
                    VK_QUEUE_FAMILY_IGNORED,
                .image = src.image,
                .subresourceRange = range,
            };

            vk.fn.vkCmdPipelineBarrier(
                cb,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                0, 0, nullptr,
                1, &resultReady,
                1, &currentReady);

            const uint32_t pc[2]{
                width, height
            };

            vk.fn.vkCmdBindPipeline(
                cb,
                VK_PIPELINE_BIND_POINT_COMPUTE,
                pipeline);

            vk.fn.vkCmdBindDescriptorSets(
                cb,
                VK_PIPELINE_BIND_POINT_COMPUTE,
                pipelineLayout,
                0, 1, &descriptorSet,
                0, nullptr);

            vk.fn.vkCmdPushConstants(
                cb,
                pipelineLayout,
                VK_SHADER_STAGE_COMPUTE_BIT,
                0, sizeof(pc), pc);

            vk.fn.vkCmdDispatch(
                cb,
                (width + 15u) / 16u,
                (height + 7u) / 8u,
                1);

            const VkBufferMemoryBarrier hostReady{
                .sType =
                    VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
                .srcAccessMask =
                    VK_ACCESS_SHADER_WRITE_BIT |
                    VK_ACCESS_TRANSFER_WRITE_BIT,
                .dstAccessMask =
                    VK_ACCESS_HOST_READ_BIT,
                .srcQueueFamilyIndex =
                    VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex =
                    VK_QUEUE_FAMILY_IGNORED,
                .buffer = resultBuffer,
                .offset = 0,
                .size = sizeof(uint32_t),
            };

            const VkImageMemoryBarrier restoreCurrent{
                .sType =
                    VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .srcAccessMask =
                    VK_ACCESS_SHADER_READ_BIT,
                .dstAccessMask =
                    VK_ACCESS_TRANSFER_READ_BIT,
                .oldLayout =
                    VK_IMAGE_LAYOUT_GENERAL,
                .newLayout =
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                .srcQueueFamilyIndex =
                    VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex =
                    VK_QUEUE_FAMILY_IGNORED,
                .image = src.image,
                .subresourceRange = range,
            };

            vk.fn.vkCmdPipelineBarrier(
                cb,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT |
                VK_PIPELINE_STAGE_HOST_BIT,
                0, 0, nullptr,
                1, &hostReady,
                1, &restoreCurrent);

            pendingComparison = true;
        }

        // Prepare the private history image for overwrite.
        const VkImageMemoryBarrier historyWrite{
            .sType =
                VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask =
                historyInitialized
                    ? VK_ACCESS_MEMORY_READ_BIT |
                      VK_ACCESS_MEMORY_WRITE_BIT
                    : 0u,
            .dstAccessMask =
                VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout =
                historyInitialized
                    ? VK_IMAGE_LAYOUT_GENERAL
                    : VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout =
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex =
                VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex =
                VK_QUEUE_FAMILY_IGNORED,
            .image = previousImage,
            .subresourceRange = range,
        };

        vk.fn.vkCmdPipelineBarrier(
            cb,
            historyInitialized
                ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT
                : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr,
            0, nullptr,
            1, &historyWrite);

        const VkImageCopy region{
            .srcSubresource = {
                VK_IMAGE_ASPECT_COLOR_BIT,
                0, 0, 1
            },
            .srcOffset = {0, 0, 0},
            .dstSubresource = {
                VK_IMAGE_ASPECT_COLOR_BIT,
                0, 0, 1
            },
            .dstOffset = {0, 0, 0},
            .extent = {width, height, 1},
        };

        vk.fn.vkCmdCopyImage(
            cb,
            src.image,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            previousImage,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1, &region);

        // Make history available to the next comparison.
        const VkImageMemoryBarrier historyReady{
            .sType =
                VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask =
                VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask =
                VK_ACCESS_SHADER_READ_BIT,
            .oldLayout =
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .newLayout =
                VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex =
                VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex =
                VK_QUEUE_FAMILY_IGNORED,
            .image = previousImage,
            .subresourceRange = range,
        };

        vk.fn.vkCmdPipelineBarrier(
            cb,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0, 0, nullptr,
            0, nullptr,
            1, &historyReady);

        pendingHistory = true;
        return true;
    }

    // Call only after successful GPU completion.
    void consume() {
        lastComparable = false;
        lastIdentical = false;

        if (pendingComparison && mappedResult) {
            lastComparable = true;
            lastIdentical = (*mappedResult == 0u);

            ++samples;

            if (lastIdentical)
                ++identical;
            else
                ++different;
        }

        if (pendingHistory) {
            historyInitialized = true;
            previousValid = true;
        }

        pendingHistory = false;
        pendingComparison = false;

        releaseCurrentView();
    }

    // Call only when recorded commands were not submitted
    // and the command buffer has been discarded.
    void cancelUnsubmitted() {
        pendingHistory = false;
        pendingComparison = false;

        invalidate();
        releaseCurrentView();
    }

private:
    VulkanSession &vk;

    VkDescriptorSetLayout descriptorLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    VkDescriptorSet descriptorSet = VK_NULL_HANDLE;

    VkImage previousImage = VK_NULL_HANDLE;
    VkDeviceMemory previousMemory = VK_NULL_HANDLE;
    VkImageView previousView = VK_NULL_HANDLE;
    VkImageView currentView = VK_NULL_HANDLE;

    VkBuffer resultBuffer = VK_NULL_HANDLE;
    VkDeviceMemory resultMemory = VK_NULL_HANDLE;
    uint32_t *mappedResult = nullptr;

    uint32_t width = 0;
    uint32_t height = 0;

    bool attempted = false;
    bool historyInitialized = false;
    bool pendingHistory = false;
    bool pendingComparison = false;


    uint32_t findMemoryType(
        uint32_t bits,
        VkMemoryPropertyFlags required,
        VkMemoryPropertyFlags preferred = 0) {

        const auto getProperties =
            reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
                vkGetInstanceProcAddr(
                    vk.instance,
                    "vkGetPhysicalDeviceMemoryProperties"));

        if (!getProperties)
            return UINT32_MAX;

        VkPhysicalDeviceMemoryProperties props{};
        getProperties(vk.physicalDevice, &props);

        uint32_t fallback = UINT32_MAX;

        for (uint32_t i = 0; i < props.memoryTypeCount; ++i) {
            if (!(bits & (1u << i)))
                continue;

            const auto flags =
                props.memoryTypes[i].propertyFlags;

            if ((flags & required) != required)
                continue;

            if ((flags & preferred) == preferred)
                return i;

            if (fallback == UINT32_MAX)
                fallback = i;
        }

        return fallback;
    }

    bool createHistoryImage(
        uint32_t w, uint32_t h) {

        if (!w || !h)
            return false;

        const auto getFormatProperties =
            reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
                vkGetInstanceProcAddr(
                    vk.instance,
                    "vkGetPhysicalDeviceFormatProperties"));

        if (!getFormatProperties)
            return false;

        VkFormatProperties props{};

        getFormatProperties(
            vk.physicalDevice,
            VK_FORMAT_R8G8B8A8_UNORM,
            &props);

        constexpr VkFormatFeatureFlags required =
            VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
            VK_FORMAT_FEATURE_TRANSFER_DST_BIT;

        if ((props.optimalTilingFeatures & required)
                != required)
            return false;

        const VkImageCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = VK_FORMAT_R8G8B8A8_UNORM,
            .extent = {w, h, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage =
                VK_IMAGE_USAGE_STORAGE_BIT |
                VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        };

        if (vk.fn.vkCreateImage(
                vk.device, &info, nullptr,
                &previousImage) != VK_SUCCESS)
            return false;

        VkMemoryRequirements req{};

        vk.fn.vkGetImageMemoryRequirements(
            vk.device, previousImage, &req);

        const uint32_t type = findMemoryType(
            req.memoryTypeBits,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

        if (type == UINT32_MAX)
            return false;

        const VkMemoryAllocateInfo alloc{
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = req.size,
            .memoryTypeIndex = type,
        };

        if (vk.fn.vkAllocateMemory(
                vk.device, &alloc, nullptr,
                &previousMemory) != VK_SUCCESS)
            return false;

        if (vk.fn.vkBindImageMemory(
                vk.device, previousImage,
                previousMemory, 0) != VK_SUCCESS)
            return false;

        const VkImageViewCreateInfo viewInfo{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = previousImage,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = VK_FORMAT_R8G8B8A8_UNORM,
            .subresourceRange = {
                VK_IMAGE_ASPECT_COLOR_BIT,
                0, 1, 0, 1
            },
        };

        if (vk.fn.vkCreateImageView(
                vk.device, &viewInfo, nullptr,
                &previousView) != VK_SUCCESS)
            return false;

        width = w;
        height = h;

        return true;
    }

    bool createResultBuffer() {
        const VkBufferCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = sizeof(uint32_t),
            .usage =
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        };

        if (vk.fn.vkCreateBuffer(
                vk.device, &info, nullptr,
                &resultBuffer) != VK_SUCCESS)
            return false;

        VkMemoryRequirements req{};

        vk.fn.vkGetBufferMemoryRequirements(
            vk.device, resultBuffer, &req);

        const uint32_t type = findMemoryType(
            req.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
            VK_MEMORY_PROPERTY_HOST_CACHED_BIT);

        if (type == UINT32_MAX)
            return false;

        const VkMemoryAllocateInfo alloc{
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = req.size,
            .memoryTypeIndex = type,
        };

        if (vk.fn.vkAllocateMemory(
                vk.device, &alloc, nullptr,
                &resultMemory) != VK_SUCCESS)
            return false;

        if (vk.fn.vkBindBufferMemory(
                vk.device, resultBuffer,
                resultMemory, 0) != VK_SUCCESS)
            return false;

        void *mapped = nullptr;

        if (vk.fn.vkMapMemory(
                vk.device, resultMemory,
                0, sizeof(uint32_t),
                0, &mapped) != VK_SUCCESS)
            return false;

        mappedResult =
            static_cast<uint32_t *>(mapped);

        return true;
    }


    bool createComputePipeline() {
        const VkDescriptorSetLayoutBinding bindings[3]{
            {
                .binding = 0,
                .descriptorType =
                    VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                .descriptorCount = 1,
                .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
            },
            {
                .binding = 1,
                .descriptorType =
                    VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                .descriptorCount = 1,
                .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
            },
            {
                .binding = 2,
                .descriptorType =
                    VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .descriptorCount = 1,
                .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
            },
        };

        const VkDescriptorSetLayoutCreateInfo dslInfo{
            .sType =
                VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = 3,
            .pBindings = bindings,
        };

        if (vk.fn.vkCreateDescriptorSetLayout(
                vk.device, &dslInfo, nullptr,
                &descriptorLayout) != VK_SUCCESS)
            return false;

        const VkPushConstantRange pushRange{
            .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
            .offset = 0,
            .size = 2 * sizeof(uint32_t),
        };

        const VkPipelineLayoutCreateInfo plInfo{
            .sType =
                VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = 1,
            .pSetLayouts = &descriptorLayout,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &pushRange,
        };

        if (vk.fn.vkCreatePipelineLayout(
                vk.device, &plInfo, nullptr,
                &pipelineLayout) != VK_SUCCESS)
            return false;

        const VkShaderModuleCreateInfo shaderInfo{
            .sType =
                VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = kPocketFgCompareSpvSize,
            .pCode = kPocketFgCompareSpv,
        };

        VkShaderModule shader = VK_NULL_HANDLE;

        if (vk.fn.vkCreateShaderModule(
                vk.device, &shaderInfo, nullptr,
                &shader) != VK_SUCCESS)
            return false;

        const VkPipelineShaderStageCreateInfo stage{
            .sType =
                VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = shader,
            .pName = "main",
        };

        const VkComputePipelineCreateInfo pipelineInfo{
            .sType =
                VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = stage,
            .layout = pipelineLayout,
        };

        const VkResult rc =
            vk.fn.vkCreateComputePipelines(
                vk.device,
                VK_NULL_HANDLE,
                1,
                &pipelineInfo,
                nullptr,
                &pipeline);

        vk.fn.vkDestroyShaderModule(
            vk.device, shader, nullptr);

        if (rc != VK_SUCCESS)
            return false;

        const VkDescriptorPoolSize poolSizes[2]{
            {
                .type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                .descriptorCount = 2,
            },
            {
                .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .descriptorCount = 1,
            },
        };

        const VkDescriptorPoolCreateInfo poolInfo{
            .sType =
                VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .maxSets = 1,
            .poolSizeCount = 2,
            .pPoolSizes = poolSizes,
        };

        if (vk.fn.vkCreateDescriptorPool(
                vk.device, &poolInfo, nullptr,
                &descriptorPool) != VK_SUCCESS)
            return false;

        const VkDescriptorSetAllocateInfo allocInfo{
            .sType =
                VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = descriptorPool,
            .descriptorSetCount = 1,
            .pSetLayouts = &descriptorLayout,
        };

        if (vk.fn.vkAllocateDescriptorSets(
                vk.device, &allocInfo,
                &descriptorSet) != VK_SUCCESS)
            return false;

        return true;
    }

    bool ensureInitialized(uint32_t w, uint32_t h) {
        if (!vk.initialized() || !w || !h)
            return false;

        if (available && width == w && height == h)
            return true;

        if (available) {
            // Caller must guarantee that previous GPU work
            // using these resources has completed.
            reset();
            attempted = false;
        }

        if (attempted)
            return false;

        attempted = true;

        if (!createHistoryImage(w, h) ||
            !createResultBuffer() ||
            !createComputePipeline()) {

            reset();
            return false;
        }

        available = true;
        return true;
    }


    void releaseCurrentView() {
        if (currentView != VK_NULL_HANDLE) {
            vk.fn.vkDestroyImageView(
                vk.device, currentView, nullptr);

            currentView = VK_NULL_HANDLE;
        }
    }

    bool bindCurrentImage(const AhbImage &src) {
        if (!available ||
            src.image == VK_NULL_HANDLE ||
            src.format != VK_FORMAT_R8G8B8A8_UNORM ||
            src.extent.width != width ||
            src.extent.height != height ||
            currentView != VK_NULL_HANDLE)
            return false;

        const VkImageViewCreateInfo viewInfo{
            .sType =
                VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = src.image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = src.format,
            .components = {
                VK_COMPONENT_SWIZZLE_IDENTITY,
                VK_COMPONENT_SWIZZLE_IDENTITY,
                VK_COMPONENT_SWIZZLE_IDENTITY,
                VK_COMPONENT_SWIZZLE_IDENTITY,
            },
            .subresourceRange = {
                VK_IMAGE_ASPECT_COLOR_BIT,
                0, 1, 0, 1
            },
        };

        if (vk.fn.vkCreateImageView(
                vk.device, &viewInfo, nullptr,
                &currentView) != VK_SUCCESS)
            return false;

        const VkDescriptorImageInfo previousInfo{
            .imageView = previousView,
            .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        };

        const VkDescriptorImageInfo currentInfo{
            .imageView = currentView,
            .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        };

        const VkDescriptorBufferInfo resultInfo{
            .buffer = resultBuffer,
            .offset = 0,
            .range = sizeof(uint32_t),
        };

        const VkWriteDescriptorSet writes[3]{
            {
                .sType =
                    VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = descriptorSet,
                .dstBinding = 0,
                .descriptorCount = 1,
                .descriptorType =
                    VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                .pImageInfo = &previousInfo,
            },
            {
                .sType =
                    VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = descriptorSet,
                .dstBinding = 1,
                .descriptorCount = 1,
                .descriptorType =
                    VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                .pImageInfo = &currentInfo,
            },
            {
                .sType =
                    VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = descriptorSet,
                .dstBinding = 2,
                .descriptorCount = 1,
                .descriptorType =
                    VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .pBufferInfo = &resultInfo,
            },
        };

        vk.fn.vkUpdateDescriptorSets(
            vk.device, 3, writes, 0, nullptr);

        return true;
    }

    void reset() {
        available = false;
        invalidate();

        if (mappedResult) {
            vk.fn.vkUnmapMemory(
                vk.device, resultMemory);
            mappedResult = nullptr;
        }

        if (descriptorPool)
            vk.fn.vkDestroyDescriptorPool(
                vk.device, descriptorPool, nullptr);

        if (pipeline)
            vk.fn.vkDestroyPipeline(
                vk.device, pipeline, nullptr);

        if (pipelineLayout)
            vk.fn.vkDestroyPipelineLayout(
                vk.device, pipelineLayout, nullptr);

        if (descriptorLayout)
            vk.fn.vkDestroyDescriptorSetLayout(
                vk.device, descriptorLayout, nullptr);

        if (currentView)
            vk.fn.vkDestroyImageView(
                vk.device, currentView, nullptr);

        if (previousView)
            vk.fn.vkDestroyImageView(
                vk.device, previousView, nullptr);

        if (previousImage)
            vk.fn.vkDestroyImage(
                vk.device, previousImage, nullptr);

        if (previousMemory)
            vk.fn.vkFreeMemory(
                vk.device, previousMemory, nullptr);

        if (resultBuffer)
            vk.fn.vkDestroyBuffer(
                vk.device, resultBuffer, nullptr);

        if (resultMemory)
            vk.fn.vkFreeMemory(
                vk.device, resultMemory, nullptr);

        descriptorPool = VK_NULL_HANDLE;
        descriptorSet = VK_NULL_HANDLE;
        pipeline = VK_NULL_HANDLE;
        pipelineLayout = VK_NULL_HANDLE;
        descriptorLayout = VK_NULL_HANDLE;
        currentView = VK_NULL_HANDLE;
        previousView = VK_NULL_HANDLE;
        previousImage = VK_NULL_HANDLE;
        previousMemory = VK_NULL_HANDLE;
        resultBuffer = VK_NULL_HANDLE;
        resultMemory = VK_NULL_HANDLE;

        historyInitialized = false;
        pendingHistory = false;
        pendingComparison = false;
        width = 0;
        height = 0;
    }
};

} // namespace lsfg_android
