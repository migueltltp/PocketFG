#include "gpu_postprocess.hpp"
#include "gpu_postprocess_spv.hpp"
#include "gpu_cas_fp16_spv.hpp"
#include <android/log.h>
#include <chrono>
#include <sys/system_properties.h>

#include <algorithm>

namespace lsfg_android {

namespace {

using CasClock = std::chrono::steady_clock;

double casMs(CasClock::time_point start,
             CasClock::time_point end) {
    return std::chrono::duration<double, std::milli>(
        end - start).count();
}

struct PushConstants {
    int32_t srcW;
    int32_t srcH;
    int32_t dstW;
    int32_t dstH;
    int32_t method;
    float sharpness;
    float strength;
    float pad0;
};

VkImageView makeImageView(VulkanSession &vk, const AhbImage &img) {
    const VkImageViewCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = img.image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = img.format,
        .components = {
            VK_COMPONENT_SWIZZLE_IDENTITY,
            VK_COMPONENT_SWIZZLE_IDENTITY,
            VK_COMPONENT_SWIZZLE_IDENTITY,
            VK_COMPONENT_SWIZZLE_IDENTITY,
        },
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    VkImageView view = VK_NULL_HANDLE;
    if (vk.fn.vkCreateImageView(vk.device, &info, nullptr, &view) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return view;
}

} // namespace

bool GpuPostProcessor::ensurePipeline(VulkanSession &vk) {
    if (pipeline != VK_NULL_HANDLE) return true;

    VkDescriptorSetLayoutBinding bindings[2]{
        {
            .binding = 0,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
        },
        {
            .binding = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
        },
    };
    const VkDescriptorSetLayoutCreateInfo dslInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 2,
        .pBindings = bindings,
    };
    if (vk.fn.vkCreateDescriptorSetLayout(vk.device, &dslInfo, nullptr,
            &descriptorSetLayout) != VK_SUCCESS) {
        reset(vk);
        return false;
    }

    const VkPushConstantRange pushRange{
        .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
        .offset = 0,
        .size = sizeof(PushConstants),
    };
    const VkPipelineLayoutCreateInfo plInfo{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &descriptorSetLayout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &pushRange,
    };
    if (vk.fn.vkCreatePipelineLayout(vk.device, &plInfo, nullptr,
            &pipelineLayout) != VK_SUCCESS) {
        reset(vk);
        return false;
    }

    const VkShaderModuleCreateInfo smInfo{
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = kGpuPostprocessCompSpvSize,
        .pCode = kGpuPostprocessCompSpv,
    };
    VkShaderModule shader = VK_NULL_HANDLE;
    if (vk.fn.vkCreateShaderModule(vk.device, &smInfo, nullptr, &shader) != VK_SUCCESS) {
        reset(vk);
        return false;
    }
    const VkPipelineShaderStageCreateInfo stage{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_COMPUTE_BIT,
        .module = shader,
        .pName = "main",
    };
    const VkComputePipelineCreateInfo pipeInfo{
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = stage,
        .layout = pipelineLayout,
    };
    const bool pipeOk = vk.fn.vkCreateComputePipelines(
        vk.device, VK_NULL_HANDLE, 1, &pipeInfo, nullptr, &pipeline) == VK_SUCCESS;
    vk.fn.vkDestroyShaderModule(vk.device, shader, nullptr);
    if (!pipeOk) {
        reset(vk);
        return false;
    }


    if (vk.hasPackedCas) {
        const VkShaderModuleCreateInfo casInfo{
            .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = kGpuCasFp16SpvSize,
            .pCode = kGpuCasFp16Spv,
        };

        VkShaderModule casShader = VK_NULL_HANDLE;

        if (vk.fn.vkCreateShaderModule(
                vk.device, &casInfo, nullptr,
                &casShader) == VK_SUCCESS) {

            VkComputePipelineCreateInfo casPipeInfo = pipeInfo;
            casPipeInfo.stage.module = casShader;

            const VkResult result =
                vk.fn.vkCreateComputePipelines(
                    vk.device, VK_NULL_HANDLE, 1,
                    &casPipeInfo, nullptr,
                    &packedCasPipeline);

            vk.fn.vkDestroyShaderModule(
                vk.device, casShader, nullptr);

            if (result != VK_SUCCESS) {
                if (packedCasPipeline != VK_NULL_HANDLE) {
                    vk.fn.vkDestroyPipeline(
                        vk.device, packedCasPipeline, nullptr);
                }
                packedCasPipeline = VK_NULL_HANDLE;
            }
        }

        __android_log_print(
            ANDROID_LOG_INFO, "PocketFG-CAS",
            "Packed pipeline: %s",
            packedCasPipeline != VK_NULL_HANDLE
                ? "READY" : "FP32 FALLBACK");
    }


    if (vk.casTimestampValidBits > 0 &&
        vk.casTimestampValidBits <= 64 &&
        vk.casTimestampPeriod > 0.0f &&
        vk.fn.vkCreateQueryPool &&
        vk.fn.vkDestroyQueryPool &&
        vk.fn.vkCmdResetQueryPool &&
        vk.fn.vkCmdWriteTimestamp &&
        vk.fn.vkGetQueryPoolResults) {

        const VkQueryPoolCreateInfo queryInfo{
            .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_TIMESTAMP,
            .queryCount = 2,
        };

        if (vk.fn.vkCreateQueryPool(
                vk.device, &queryInfo, nullptr,
                &casQueryPool) != VK_SUCCESS) {
            casQueryPool = VK_NULL_HANDLE;
        }
    }

    __android_log_print(
        ANDROID_LOG_INFO, "PocketFG-CAS-PROFILE",
        "GPU timestamps: %s bits=%u period=%.3fns",
        casQueryPool != VK_NULL_HANDLE
            ? "READY" : "UNAVAILABLE",
        vk.casTimestampValidBits,
        vk.casTimestampPeriod);

    const VkDescriptorPoolSize poolSize{
        .type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
        .descriptorCount = 2,
    };
    const VkDescriptorPoolCreateInfo poolInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1,
        .poolSizeCount = 1,
        .pPoolSizes = &poolSize,
    };
    if (vk.fn.vkCreateDescriptorPool(vk.device, &poolInfo, nullptr,
            &descriptorPool) != VK_SUCCESS) {
        reset(vk);
        return false;
    }

    const VkDescriptorSetAllocateInfo allocInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = descriptorPool,
        .descriptorSetCount = 1,
        .pSetLayouts = &descriptorSetLayout,
    };
    if (vk.fn.vkAllocateDescriptorSets(vk.device, &allocInfo, &descriptorSet) != VK_SUCCESS) {
        reset(vk);
        return false;
    }
    return true;
}

bool GpuPostProcessor::process(VulkanSession &vk,
                               const AhbImage &src,
                               const AhbImage &dst,
                               const GpuPostProcessConfig &config) {
    if (src.image == VK_NULL_HANDLE || dst.image == VK_NULL_HANDLE) return false;
    if (!ensurePipeline(vk)) return false;

    const bool isCas =
        config.method == 1 &&
        src.extent.width == dst.extent.width &&
        src.extent.height == dst.extent.height;

    char precisionOverride[PROP_VALUE_MAX] = {};
    __system_property_get(
        "debug.pocketfg.cas.fp32",
        precisionOverride);

    const bool forceFp32 =
        precisionOverride[0] == '1';

    const bool usePackedCas =
        !forceFp32 &&
        isCas &&
        src.format == VK_FORMAT_R8G8B8A8_UNORM &&
        dst.format == VK_FORMAT_R8G8B8A8_UNORM &&
        src.extent.width <= 32760 &&
        src.extent.height <= 32760 &&
        packedCasPipeline != VK_NULL_HANDLE;

    const auto casStart = CasClock::now();

    const bool profileCas =
        isCas && (casCompleted % 30 == 0);

    const bool timestampCas =
        profileCas &&
        casQueryPool != VK_NULL_HANDLE;

    VkImageView srcView = makeImageView(vk, src);
    VkImageView dstView = makeImageView(vk, dst);
    if (srcView == VK_NULL_HANDLE || dstView == VK_NULL_HANDLE) {
        if (srcView != VK_NULL_HANDLE) vk.fn.vkDestroyImageView(vk.device, srcView, nullptr);
        if (dstView != VK_NULL_HANDLE) vk.fn.vkDestroyImageView(vk.device, dstView, nullptr);
        return false;
    }

    const VkDescriptorImageInfo srcInfo{
        .imageView = srcView,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
    };
    const VkDescriptorImageInfo dstInfo{
        .imageView = dstView,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
    };
    VkWriteDescriptorSet writes[2]{
        {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = descriptorSet,
            .dstBinding = 0,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
            .pImageInfo = &srcInfo,
        },
        {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = descriptorSet,
            .dstBinding = 1,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
            .pImageInfo = &dstInfo,
        },
    };
    vk.fn.vkUpdateDescriptorSets(vk.device, 2, writes, 0, nullptr);

    // Adreno's transient allocator is in-pool bump-allocation; field testing
    // showed alloc+free per call beats vkResetCommandBuffer+vkWaitForFences
    // here. Keeping the original transient pattern.
    VkCommandBufferAllocateInfo cbai{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = vk.commandPool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    VkCommandBuffer cb = VK_NULL_HANDLE;
    if (vk.fn.vkAllocateCommandBuffers(vk.device, &cbai, &cb) != VK_SUCCESS) {
        vk.fn.vkDestroyImageView(vk.device, srcView, nullptr);
        vk.fn.vkDestroyImageView(vk.device, dstView, nullptr);
        return false;
    }

    const VkCommandBufferBeginInfo bi{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    vk.fn.vkBeginCommandBuffer(cb, &bi);

    if (timestampCas) {
        vk.fn.vkCmdResetQueryPool(
            cb, casQueryPool, 0, 2);
    }

    const uint32_t foreign = VK_QUEUE_FAMILY_EXTERNAL;
    VkImageMemoryBarrier toSrc{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = 0,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = foreign,
        .dstQueueFamilyIndex = vk.computeFamilyIdx,
        .image = src.image,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    VkImageMemoryBarrier toDst{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = 0,
        .dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = foreign,
        .dstQueueFamilyIndex = vk.computeFamilyIdx,
        .image = dst.image,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    VkImageMemoryBarrier pre[2] = {toSrc, toDst};
    vk.fn.vkCmdPipelineBarrier(cb,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0, 0, nullptr, 0, nullptr, 2, pre);

    const PushConstants pc{
        .srcW = static_cast<int32_t>(src.extent.width),
        .srcH = static_cast<int32_t>(src.extent.height),
        .dstW = static_cast<int32_t>(dst.extent.width),
        .dstH = static_cast<int32_t>(dst.extent.height),
        .method = std::clamp(config.method, 0, 15),
        .sharpness = std::clamp(config.sharpness, 0.0f, 1.0f),
        .strength = std::clamp(config.strength, 0.0f, 1.0f),
        .pad0 = 0.0f,
    };
    vk.fn.vkCmdBindPipeline(
        cb, VK_PIPELINE_BIND_POINT_COMPUTE,
        usePackedCas ? packedCasPipeline : pipeline);
    vk.fn.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout,
                                  0, 1, &descriptorSet, 0, nullptr);
    vk.fn.vkCmdPushConstants(cb, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT,
                             0, sizeof(PushConstants), &pc);
    // Workgroup is 16x8 (see gpu_postprocess.comp). Round up so any pixels
    // past the last full workgroup still get covered; the shader's bounds
    // check (dst.x >= pc.dstW) drops the excess threads.

    if (timestampCas) {
        vk.fn.vkCmdWriteTimestamp(
            cb,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            casQueryPool, 0);
    }

    vk.fn.vkCmdDispatch(cb,
        (dst.extent.width  + 15) / 16,
        (dst.extent.height +  7) /  8,
        1);


    if (timestampCas) {
        vk.fn.vkCmdWriteTimestamp(
            cb,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            casQueryPool, 1);
    }

    VkImageMemoryBarrier releaseSrc{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_SHADER_READ_BIT,
        .dstAccessMask = 0,
        .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = vk.computeFamilyIdx,
        .dstQueueFamilyIndex = foreign,
        .image = src.image,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    VkImageMemoryBarrier releaseDst{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = vk.computeFamilyIdx,
        .dstQueueFamilyIndex = foreign,
        .image = dst.image,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    VkImageMemoryBarrier post[2] = {releaseSrc, releaseDst};
    vk.fn.vkCmdPipelineBarrier(cb,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        0, 0, nullptr, 0, nullptr, 2, post);

    vk.fn.vkEndCommandBuffer(cb);
    const VkSubmitInfo si{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1,
        .pCommandBuffers = &cb,
    };
    const auto submitStart = CasClock::now();

    const bool ok = vk.fn.vkQueueSubmit(
        vk.computeQueue, 1, &si,
        VK_NULL_HANDLE) == VK_SUCCESS;

    const auto submitEnd = CasClock::now();
    const VkResult waitResult = ok
        ? vk.fn.vkQueueWaitIdle(vk.computeQueue)
        : VK_ERROR_INITIALIZATION_FAILED;

    const auto waitEnd = CasClock::now();

    bool gpuTimeValid = false;
    double gpuTimeMs = 0.0;

    if (timestampCas && ok && waitResult == VK_SUCCESS) {
        uint64_t ticks[2] = {};

        const VkResult qr = vk.fn.vkGetQueryPoolResults(
            vk.device, casQueryPool,
            0, 2, sizeof(ticks), ticks,
            sizeof(uint64_t),
            VK_QUERY_RESULT_64_BIT);

        if (qr == VK_SUCCESS) {
            const uint32_t bits =
                vk.casTimestampValidBits;

            const uint64_t mask =
                bits == 64
                ? ~uint64_t{0}
                : ((uint64_t{1} << bits) - 1);

            const uint64_t delta =
                (ticks[1] - ticks[0]) & mask;

            gpuTimeMs =
                static_cast<double>(delta) *
                vk.casTimestampPeriod / 1000000.0;

            gpuTimeValid = true;
        }
    }

    if (isCas && ok && waitResult == VK_SUCCESS) {
        const double elapsed =
            std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - casStart
            ).count();

        ++casCompleted;
        casElapsedMs += elapsed;

        if (casCompleted == 1 ||
            casCompleted % 120 == 0) {

            __android_log_print(
                ANDROID_LOG_INFO, "PocketFG-CAS",
                "completed=%llu precision=%s size=%ux%u "
                "sharp=%.2f strength=%.2f avgWall=%.3fms",
                (unsigned long long)casCompleted,
                usePackedCas ? "PACKED_FP16" : "FP32",
                dst.extent.width, dst.extent.height,
                config.sharpness, config.strength,
                casElapsedMs / casCompleted);
        }
    }
    const auto cleanupStart = CasClock::now();

    vk.fn.vkFreeCommandBuffers(vk.device, vk.commandPool, 1, &cb);
    vk.fn.vkDestroyImageView(vk.device, srcView, nullptr);
    vk.fn.vkDestroyImageView(vk.device, dstView, nullptr);

    const auto cleanupEnd = CasClock::now();

    if (profileCas && ok && waitResult == VK_SUCCESS) {
        ++casProfileSamples;

        casSetupTotalMs += casMs(casStart, submitStart);
        casSubmitTotalMs += casMs(submitStart, submitEnd);
        casWaitTotalMs += casMs(submitEnd, waitEnd);
        casCleanupTotalMs += casMs(cleanupStart, cleanupEnd);

        casProfileTotalMs +=
            casMs(casStart, waitEnd) +
            casMs(cleanupStart, cleanupEnd);

        if (gpuTimeValid) {
            ++casGpuSamples;
            casGpuTotalMs += gpuTimeMs;
        }

        if (casProfileSamples == 1 ||
            casProfileSamples >= 4) {

            const double n =
                static_cast<double>(casProfileSamples);

            const double gpuAvg =
                casGpuSamples > 0
                ? casGpuTotalMs / casGpuSamples
                : -1.0;

            __android_log_print(
                ANDROID_LOG_INFO,
                "PocketFG-CAS-PROFILE",
                "precision=%s samples=%llu gpuSamples=%llu "
                "gpu=%.3fms setup=%.3fms submit=%.3fms "
                "wait=%.3fms cleanup=%.3fms total=%.3fms",
                usePackedCas ? "PACKED_FP16" : "FP32",
                (unsigned long long)casProfileSamples,
                (unsigned long long)casGpuSamples,
                gpuAvg,
                casSetupTotalMs / n,
                casSubmitTotalMs / n,
                casWaitTotalMs / n,
                casCleanupTotalMs / n,
                casProfileTotalMs / n);

            casProfileSamples = 0;
            casGpuSamples = 0;
            casGpuTotalMs = 0.0;
            casSetupTotalMs = 0.0;
            casSubmitTotalMs = 0.0;
            casWaitTotalMs = 0.0;
            casCleanupTotalMs = 0.0;
            casProfileTotalMs = 0.0;
        }
    }

    return ok && waitResult == VK_SUCCESS;
}

void GpuPostProcessor::reset(VulkanSession &vk) {
    if (vk.device != VK_NULL_HANDLE &&
        casQueryPool != VK_NULL_HANDLE &&
        vk.fn.vkDestroyQueryPool) {
        vk.fn.vkDestroyQueryPool(
            vk.device, casQueryPool, nullptr);
    }

    casQueryPool = VK_NULL_HANDLE;
    casProfileSamples = 0;
    casGpuSamples = 0;
    casGpuTotalMs = 0.0;
    casSetupTotalMs = 0.0;
    casSubmitTotalMs = 0.0;
    casWaitTotalMs = 0.0;
    casCleanupTotalMs = 0.0;
    casProfileTotalMs = 0.0;
    if (vk.device != VK_NULL_HANDLE &&
        packedCasPipeline != VK_NULL_HANDLE &&
        vk.fn.vkDestroyPipeline != nullptr) {
        vk.fn.vkDestroyPipeline(
            vk.device, packedCasPipeline, nullptr);
    }

    packedCasPipeline = VK_NULL_HANDLE;
    casCompleted = 0;
    casElapsedMs = 0.0;
    if (vk.device == VK_NULL_HANDLE) {
        descriptorSetLayout = VK_NULL_HANDLE;
        pipelineLayout = VK_NULL_HANDLE;
        pipeline = VK_NULL_HANDLE;
        descriptorPool = VK_NULL_HANDLE;
        descriptorSet = VK_NULL_HANDLE;
        return;
    }
    if (descriptorPool != VK_NULL_HANDLE && vk.fn.vkDestroyDescriptorPool != nullptr) {
        vk.fn.vkDestroyDescriptorPool(vk.device, descriptorPool, nullptr);
    }
    descriptorPool = VK_NULL_HANDLE;
    descriptorSet = VK_NULL_HANDLE;
    if (pipeline != VK_NULL_HANDLE && vk.fn.vkDestroyPipeline != nullptr) {
        vk.fn.vkDestroyPipeline(vk.device, pipeline, nullptr);
    }
    pipeline = VK_NULL_HANDLE;
    if (pipelineLayout != VK_NULL_HANDLE && vk.fn.vkDestroyPipelineLayout != nullptr) {
        vk.fn.vkDestroyPipelineLayout(vk.device, pipelineLayout, nullptr);
    }
    pipelineLayout = VK_NULL_HANDLE;
    if (descriptorSetLayout != VK_NULL_HANDLE && vk.fn.vkDestroyDescriptorSetLayout != nullptr) {
        vk.fn.vkDestroyDescriptorSetLayout(vk.device, descriptorSetLayout, nullptr);
    }
    descriptorSetLayout = VK_NULL_HANDLE;
}

} // namespace lsfg_android
