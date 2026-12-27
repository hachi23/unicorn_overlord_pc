// SPDX-License-Identifier: GPL-2.0-or-later
// The presenter: shows the native renderer's display image in the window (flip thread only).
//
// Per frame: Anime4K (when chosen) restores the game's image and may double its size, FSR 1
// upscales it (EASU, then RCAS) when the window is larger, and the present pass scales it into
// a frame image that fits the window at the game's aspect ratio (area-averaged when shrinking,
// sharpened when RCAS is on). The frame is then blitted letterboxed into the swapchain image,
// the overlay drawn over it, and the image presented. Everything runs on the one queue the
// renderer also submits to (queue_mutex), so the passes need no semaphores between them: the
// renderer's copy into the display image was submitted before the flip that shows it.
#if defined(__ANDROID__) && !defined(VK_USE_PLATFORM_ANDROID_KHR)
#define VK_USE_PLATFORM_ANDROID_KHR
#endif
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <unordered_map>
#include <vector>
#include "../vwgpu.h"
#include "anime4k_models.h"
#include "platform.h"
#include "sdl_window.h"
#ifdef __ANDROID__
#include <SDL3/SDL.h>
#include <android/native_window.h>
#endif
#include "shaders/fsr_easu_comp.h"
#include "shaders/fsr_rcas_comp.h"
#include "shaders/fullscreen_vert.h"
#include "shaders/present_frag.h"
#include "vw_graphics.h"
#include "vw_overlay.h"
#include "vw_settings.h"

#define A_CPU
#include "shaders/ffx_a.h"
#include "shaders/ffx_fsr1.h"

namespace Platform {
namespace {

constexpr u32 InFlight = 2;
// On desktop the frame image is BGRA so frame dumps (tools/uo_raw2png.py) read BGRA.
// On Android/Adreno RGBA8 is universally supported for color attachment + transfer src + blit.
#ifdef __ANDROID__
constexpr VkFormat FrameFormat = VK_FORMAT_R8G8B8A8_UNORM;
#else
constexpr VkFormat FrameFormat = VK_FORMAT_B8G8R8A8_UNORM;
#endif
constexpr VkFormat PassFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr VkImageSubresourceRange Color{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

void Check(VkResult r, const char* what) {
    if (r == VK_SUCCESS) return;
    if (r == VK_ERROR_DEVICE_LOST) {   // as src/native_vk.c: the message and exit code players' tools know
        std::fprintf(stderr, "GPU crash: the graphics device was lost (%s). Attach this run's log to your bug report.\n", what);
        std::fflush(nullptr);
        std::_Exit(23);
    }
    std::printf("Presenter: %s failed (%d)\n", what, int(r));
    std::fflush(stdout);
    std::abort();
}

PFN_vkCmdPushDescriptorSetKHR PushDescriptorSet;
VkDescriptorPool current_desc_pool{};

void BindPassDescriptors(VkCommandBuffer cmd, VkPipelineBindPoint bind_point, VkPipelineLayout layout,
                         VkDescriptorSetLayout set_layout, u32 count, const VkWriteDescriptorSet* writes) {
    if (vk.push_descriptor && PushDescriptorSet) {
        PushDescriptorSet(cmd, bind_point, layout, 0, count, writes);
        return;
    }
    const VkDescriptorSetAllocateInfo alloc{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                            .descriptorPool = current_desc_pool,
                                            .descriptorSetCount = 1,
                                            .pSetLayouts = &set_layout};
    VkDescriptorSet set{};
    Check(vkAllocateDescriptorSets(vk.device, &alloc, &set), "presenter descriptor set");
    std::vector<VkWriteDescriptorSet> patched(writes, writes + count);
    for (auto& w : patched) w.dstSet = set;
    vkUpdateDescriptorSets(vk.device, count, patched.data(), 0, nullptr);
    vkCmdBindDescriptorSets(cmd, bind_point, layout, 0, 1, &set, 0, nullptr);
}

struct Image {
    VkImage image{};
    VkDeviceMemory memory{};
    VkImageView view{};
    u32 width{}, height{};
};

Image CreateImage(u32 width, u32 height, VkFormat format, VkImageUsageFlags usage) {
    Image i{.width = width, .height = height};
    const VkImageCreateInfo info{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                 .imageType = VK_IMAGE_TYPE_2D,
                                 .format = format,
                                 .extent = {width, height, 1},
                                 .mipLevels = 1,
                                 .arrayLayers = 1,
                                 .samples = VK_SAMPLE_COUNT_1_BIT,
                                 .tiling = VK_IMAGE_TILING_OPTIMAL,
                                 .usage = usage};
    Check(vkCreateImage(vk.device, &info, nullptr, &i.image), "image");
    VkMemoryRequirements need;
    vkGetImageMemoryRequirements(vk.device, i.image, &need);
    const VkMemoryAllocateInfo allocate{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                        .allocationSize = need.size,
                                        .memoryTypeIndex = MemoryType(need.memoryTypeBits,
                                                                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    Check(vkAllocateMemory(vk.device, &allocate, nullptr, &i.memory), "image memory");
    Check(vkBindImageMemory(vk.device, i.image, i.memory, 0), "bind image memory");
    const VkImageViewCreateInfo view{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                     .image = i.image,
                                     .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                     .format = format,
                                     .subresourceRange = Color};
    Check(vkCreateImageView(vk.device, &view, nullptr, &i.view), "image view");
    return i;
}

void DestroyImage(Image& i) {
    if (i.view) vkDestroyImageView(vk.device, i.view, nullptr);
    if (i.image) vkDestroyImage(vk.device, i.image, nullptr);
    if (i.memory) vkFreeMemory(vk.device, i.memory, nullptr);
    i = {};
}

void Barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
             VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stage,
             VkAccessFlags2 dst_access) {
    const VkImageMemoryBarrier2 b{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                  .srcStageMask = src_stage,
                                  .srcAccessMask = src_access,
                                  .dstStageMask = dst_stage,
                                  .dstAccessMask = dst_access,
                                  .oldLayout = from,
                                  .newLayout = to,
                                  .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                  .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                  .image = image,
                                  .subresourceRange = Color};
    const VkDependencyInfo d{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1,
                             .pImageMemoryBarriers = &b};
    vkCmdPipelineBarrier2(cmd, &d);
}

void MemoryBarrier(VkCommandBuffer cmd, VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                   VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
    const VkMemoryBarrier2 b{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                             .srcStageMask = src_stage,
                             .srcAccessMask = src_access,
                             .dstStageMask = dst_stage,
                             .dstAccessMask = dst_access};
    const VkDependencyInfo d{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1,
                             .pMemoryBarriers = &b};
    vkCmdPipelineBarrier2(cmd, &d);
}

VkShaderModule Module(std::span<const uint32_t> code) {
    const VkShaderModuleCreateInfo info{.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                        .codeSize = code.size_bytes(),
                                        .pCode = code.data()};
    VkShaderModule m;
    Check(vkCreateShaderModule(vk.device, &info, nullptr, &m), "shader module");
    return m;
}

VkPipeline ComputePipeline(std::span<const uint32_t> code, VkPipelineLayout layout) {
    const VkShaderModule m = Module(code);
    const VkComputePipelineCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                  .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                  .module = m,
                  .pName = "main"},
        .layout = layout};
    VkPipeline p;
    Check(vkCreateComputePipelines(vk.device, VK_NULL_HANDLE, 1, &info, nullptr, &p), "compute pipeline");
    vkDestroyShaderModule(vk.device, m, nullptr);
    return p;
}

VkSampler LinearSampler() {
    const VkSamplerCreateInfo info{.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                   .magFilter = VK_FILTER_LINEAR,
                                   .minFilter = VK_FILTER_LINEAR,
                                   .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                                   .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                   .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                   .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                   .maxAnisotropy = 1.0f,
                                   .minLod = -1000.0f,
                                   .maxLod = 1000.0f};
    VkSampler s;
    Check(vkCreateSampler(vk.device, &info, nullptr, &s), "sampler");
    return s;
}

VkDescriptorImageInfo ImageInfo(VkImageView view, VkImageLayout layout) {
    return {.imageView = view, .imageLayout = layout};
}
VkWriteDescriptorSet Write(u32 binding, VkDescriptorType type, const VkDescriptorImageInfo* info) {
    return {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstBinding = binding,
            .descriptorCount = 1,
            .descriptorType = type,
            .pImageInfo = info};
}

void WaitIdle();

// ---- Anime4K (bloc97, MIT): its restore model, then its x2 upscale when the window is larger ----
class Anime4k {
public:
    void Create() {
        sampler = LinearSampler();
        std::array<VkDescriptorSetLayoutBinding, FirstInput + MaxInputs> bindings{};
        bindings[Output] = {Output, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        bindings[Sampler] = {Sampler, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, &sampler};
        for (u32 i = 0; i < MaxInputs; ++i)
            bindings[FirstInput + i] = {FirstInput + i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1,
                                        VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        const VkDescriptorSetLayoutCreateInfo set_info{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .flags = vk.push_descriptor ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0u,
            .bindingCount = u32(bindings.size()),
            .pBindings = bindings.data()};
        Check(vkCreateDescriptorSetLayout(vk.device, &set_info, nullptr, &set_layout), "anime4k set layout");
        const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(u32)};
        const VkPipelineLayoutCreateInfo layout_info{.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                                     .setLayoutCount = 1,
                                                     .pSetLayouts = &set_layout,
                                                     .pushConstantRangeCount = 1,
                                                     .pPushConstantRanges = &push};
        Check(vkCreatePipelineLayout(vk.device, &layout_info, nullptr, &layout), "anime4k layout");
    }

    /// Runs the preset on input (ShaderReadOnlyOptimal); returns the result in that layout and
    /// sets size to its size, or returns input when off. linear: input samples as linear light.
    VkImageView Render(VkCommandBuffer cmd, VkImageView input, VkExtent2D& size, VkExtent2D output_size,
                       int preset, bool linear) {
        preset = VwGraphics::ParseAnime4k(preset);
        if (preset == VwGraphics::Anime4kOff) {
            ReleaseImages();
            return input;
        }
        const bool quality = preset == VwGraphics::Anime4kQuality;
        const bool upscale = VwGraphics::Anime4kUpscales(int(size.width), int(size.height),
                                                         int(output_size.width), int(output_size.height));
        Model& restore = quality ? restore_m : restore_s;
        Model& enlarge = quality ? upscale_m : upscale_s;
        Prepare(restore, upscale ? &enlarge : nullptr, size);
        VkImageView view = Run(cmd, restore, input, size, linear);
        if (upscale) {
            view = Run(cmd, enlarge, view, size, linear);
            size = {size.width * 2, size.height * 2};
        }
        return view;
    }

private:
    static constexpr u32 Output = 0, Sampler = 1, FirstInput = 2, MaxInputs = sizeof(Anime4kShader::inputs);
    struct Model {
        std::span<const Anime4kShader> shaders;
        std::vector<VkPipeline> pipelines;
        std::vector<size_t> slots;
        Image output;

        // Only the final pass changes scale. Keep its image separate because
        // the next model samples it while reusing the scratch images.
        size_t PlanScratch() {
            std::vector<size_t> last_read(shaders.size());
            for (size_t i = 0; i < shaders.size(); ++i) {
                for (u32 k = 0; k < shaders[i].input_count; ++k) {
                    const int from = shaders[i].inputs[k];
                    if (from >= 0) last_read[from] = i;
                }
            }
            std::vector<size_t> busy_until;
            slots.clear();
            for (size_t i = 0; i + 1 < shaders.size(); ++i) {
                size_t slot = 0;
                while (slot < busy_until.size() && busy_until[slot] >= i) ++slot;
                if (slot == busy_until.size()) busy_until.push_back(0);
                busy_until[slot] = last_read[i];
                slots.push_back(slot);
            }
            return busy_until.size();
        }
    };

    VkImageView Run(VkCommandBuffer cmd, Model& model, VkImageView input, VkExtent2D size, bool linear) {
        const u32 linear_io = linear ? 1 : 0;
        for (size_t i = 0; i < model.shaders.size(); ++i) {
            const Anime4kShader& shader = model.shaders[i];
            const u32 width = size.width * shader.scale, height = size.height * shader.scale;
            std::array<VkDescriptorImageInfo, FirstInput + MaxInputs> infos{};
            std::array<VkWriteDescriptorSet, FirstInput + MaxInputs> writes{};
            u32 n = 0;
            const Image& target = i == model.slots.size() ? model.output : scratch[model.slots[i]];
            // Discard the old contents after earlier dispatches finish reading this slot.
            Barrier(cmd, target.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                    VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT,
                    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
            infos[n] = ImageInfo(target.view, VK_IMAGE_LAYOUT_GENERAL);
            writes[n] = Write(Output, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &infos[n]);
            ++n;
            // The immutable sampler is only used when its binding is pushed (NVIDIA, #56).
            infos[n] = {};
            writes[n] = Write(Sampler, VK_DESCRIPTOR_TYPE_SAMPLER, &infos[n]);
            ++n;
            for (u32 k = 0; k < shader.input_count; ++k) {
                const int from = shader.inputs[k];
                infos[n] = from < 0 ? ImageInfo(input, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
                                    : ImageInfo(scratch[model.slots[from]].view, VK_IMAGE_LAYOUT_GENERAL);
                writes[n] = Write(FirstInput + k, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &infos[n]);
                ++n;
            }
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, model.pipelines[i]);
            BindPassDescriptors(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, set_layout, n, writes.data());
            vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(linear_io), &linear_io);
            vkCmdDispatch(cmd, (width + 7) / 8, (height + 7) / 8, 1);
            MemoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                          VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        }
        Barrier(cmd, model.output.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_READ_BIT);
        return model.output.view;
    }

    void ReleaseImages() {
        if (!active_restore) return;
        WaitIdle();
        for (Image& image : scratch) DestroyImage(image);
        scratch.clear();
        DestroyImage(active_restore->output);
        if (active_upscale) DestroyImage(active_upscale->output);
        active_restore = active_upscale = nullptr;
    }

    void Prepare(Model& restore, Model* upscale, VkExtent2D size) {
        if (active_restore == &restore && active_upscale == upscale &&
            restore.output.width == size.width && restore.output.height == size.height)
            return;
        ReleaseImages();
        active_restore = &restore;
        active_upscale = upscale;
        constexpr auto usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
        size_t count = 0;
        for (Model* model : {active_restore, active_upscale}) {
            if (!model) continue;
            if (model->pipelines.empty())
                for (const Anime4kShader& shader : model->shaders)
                    model->pipelines.push_back(ComputePipeline(shader.code, layout));
            count = std::max(count, model->PlanScratch());
            const u32 scale = model->shaders.back().scale;
            model->output = CreateImage(size.width * scale, size.height * scale, PassFormat, usage);
        }
        while (scratch.size() < count)
            scratch.push_back(CreateImage(size.width, size.height, PassFormat, usage));
    }

    Model* active_restore{};
    Model* active_upscale{};
    std::vector<Image> scratch;
    VkSampler sampler{};
    VkDescriptorSetLayout set_layout{};
    VkPipelineLayout layout{};
    Model restore_s{RESTORE_S}, restore_m{RESTORE_M}, upscale_s{UPSCALE_S}, upscale_m{UPSCALE_M};
};

// ---- FSR 1 (AMD, MIT): EASU upscale, then RCAS sharpening ----
class Fsr {
public:
    struct Constants {
        u32 const0[4], const1[4], const2[4], const3[4], sample[4];
    };

    void Create() {
        sampler = LinearSampler();
        const std::array<VkDescriptorSetLayoutBinding, 3> bindings{{
            {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {2, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, &sampler},
        }};
        const VkDescriptorSetLayoutCreateInfo set_info{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .flags = vk.push_descriptor ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0u,
            .bindingCount = u32(bindings.size()),
            .pBindings = bindings.data()};
        Check(vkCreateDescriptorSetLayout(vk.device, &set_info, nullptr, &set_layout), "fsr set layout");
        const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Constants)};
        const VkPipelineLayoutCreateInfo layout_info{.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                                     .setLayoutCount = 1,
                                                     .pSetLayouts = &set_layout,
                                                     .pushConstantRangeCount = 1,
                                                     .pPushConstantRanges = &push};
        Check(vkCreatePipelineLayout(vk.device, &layout_info, nullptr, &layout), "fsr layout");
        easu = ComputePipeline(FSR_EASU_COMP, layout);
        rcas = ComputePipeline(FSR_RCAS_COMP, layout);
    }

    /// FSR 1 when the window is larger than the image, RCAS alone at the same size; else input.
    VkImageView Render(VkCommandBuffer cmd, VkImageView input, VkExtent2D input_size, VkExtent2D output_size,
                       bool fsr1, bool use_rcas, float attenuation) {
        const bool enabled = VwGraphics::FsrPassRuns(fsr1, use_rcas, int(input_size.width), int(input_size.height),
                                                      int(output_size.width), int(output_size.height));
        // At native resolution the input already has the RCAS grid. Skip the
        // EASU upscaler and its full-size RGBA16F intermediate on Android.
#ifdef __ANDROID__
        const bool direct = use_rcas && input_size.width == output_size.width &&
                            input_size.height == output_size.height;
#else
        constexpr bool direct = false;
#endif
        const bool need_intermediate = use_rcas && !direct;
        const bool resize = output.width != output_size.width || output.height != output_size.height;
        if (output.image && (!enabled || resize || (intermediate.image && !need_intermediate))) {
            WaitIdle();
            DestroyImage(intermediate);
            if (!enabled || resize) DestroyImage(output);
        }
        if (!enabled) return input;
        constexpr auto usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
        if (!output.image)
            output = CreateImage(output_size.width, output_size.height, PassFormat, usage);
        if (need_intermediate && !intermediate.image)
            intermediate = CreateImage(output.width, output.height, PassFormat, usage);
        const u32 groups_x = (output.width + 15) / 16, groups_y = (output.height + 15) / 16;
        Constants c{};
        if (!direct) {
            FsrEasuCon(reinterpret_cast<AU1*>(c.const0), reinterpret_cast<AU1*>(c.const1),
                       reinterpret_cast<AU1*>(c.const2), reinterpret_cast<AU1*>(c.const3), AF1(input_size.width),
                       AF1(input_size.height), AF1(input_size.width), AF1(input_size.height), AF1(output.width),
                       AF1(output.height));
            const Image& easu_target = use_rcas ? intermediate : output;
            Barrier(cmd, easu_target.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                    VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_READ_BIT,
                    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
            Dispatch(cmd, easu, input, easu_target.view, c, groups_x, groups_y);
        }
        if (use_rcas) {
            if (!direct) {
                Barrier(cmd, intermediate.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
            }
            Barrier(cmd, output.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                    VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_READ_BIT,
                    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
            c = {};
            FsrRcasCon(reinterpret_cast<AU1*>(c.const0), attenuation);
            Dispatch(cmd, rcas, direct ? input : intermediate.view, output.view, c, groups_x, groups_y);
        }
        Barrier(cmd, output.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_READ_BIT);
        return output.view;
    }

private:
    void Dispatch(VkCommandBuffer cmd, VkPipeline pipeline, VkImageView in, VkImageView out, const Constants& c,
                  u32 x, u32 y) {
        const VkDescriptorImageInfo infos[3] = {ImageInfo(in, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
                                                ImageInfo(out, VK_IMAGE_LAYOUT_GENERAL), {}};
        const VkWriteDescriptorSet writes[3] = {Write(0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &infos[0]),
                                                Write(1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &infos[1]),
                                                Write(2, VK_DESCRIPTOR_TYPE_SAMPLER, &infos[2])};
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        BindPassDescriptors(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, set_layout, 3, writes);
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(c), &c);
        vkCmdDispatch(cmd, x, y, 1);
    }

    VkSampler sampler{};
    VkDescriptorSetLayout set_layout{};
    VkPipelineLayout layout{};
    VkPipeline easu{}, rcas{};
    Image intermediate, output;
};

// ---- The present pass (present.frag): the image into the frame, sRGB encoded ----
class PresentPass {
public:
    struct Settings {
        u32 color_mode; // 0 linear, 1 decode sRGB10, 2 copy encoded texels
        float sharpen;
    };

    void Create() {
        sampler = LinearSampler();
        const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                                   VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        const VkDescriptorSetLayoutCreateInfo set_info{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .flags = vk.push_descriptor ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0u,
            .bindingCount = 1,
            .pBindings = &binding};
        Check(vkCreateDescriptorSetLayout(vk.device, &set_info, nullptr, &set_layout), "present set layout");
        const VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Settings)};
        const VkPipelineLayoutCreateInfo layout_info{.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                                     .setLayoutCount = 1,
                                                     .pSetLayouts = &set_layout,
                                                     .pushConstantRangeCount = 1,
                                                     .pPushConstantRanges = &push};
        Check(vkCreatePipelineLayout(vk.device, &layout_info, nullptr, &layout), "present layout");

        const VkShaderModule vs = Module(FULLSCREEN_VERT), fs = Module(PRESENT_FRAG);
        const VkPipelineShaderStageCreateInfo stages[2] = {
            {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
             .module = vs, .pName = "main"},
            {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
             .module = fs, .pName = "main"}};
        const VkFormat format = FrameFormat;
        const VkPipelineRenderingCreateInfo rendering{.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                                      .colorAttachmentCount = 1,
                                                      .pColorAttachmentFormats = &format};
        const VkPipelineVertexInputStateCreateInfo vertex_input{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        const VkPipelineInputAssemblyStateCreateInfo assembly{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
        const VkPipelineViewportStateCreateInfo viewport{.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                                         .viewportCount = 1,
                                                         .scissorCount = 1};
        const VkPipelineRasterizationStateCreateInfo raster{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = VK_POLYGON_MODE_FILL,
            .cullMode = VK_CULL_MODE_NONE,
            .lineWidth = 1.0f};
        const VkPipelineMultisampleStateCreateInfo multisample{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
        const VkPipelineColorBlendAttachmentState attachment{.colorWriteMask = 0xf};
        const VkPipelineColorBlendStateCreateInfo blend{.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                                        .attachmentCount = 1,
                                                        .pAttachments = &attachment};
        const VkDynamicState dynamic_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamic{.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                                       .dynamicStateCount = 2,
                                                       .pDynamicStates = dynamic_states};
        const VkGraphicsPipelineCreateInfo info{.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                                .pNext = &rendering,
                                                .stageCount = 2,
                                                .pStages = stages,
                                                .pVertexInputState = &vertex_input,
                                                .pInputAssemblyState = &assembly,
                                                .pViewportState = &viewport,
                                                .pRasterizationState = &raster,
                                                .pMultisampleState = &multisample,
                                                .pColorBlendState = &blend,
                                                .pDynamicState = &dynamic,
                                                .layout = layout};
        Check(vkCreateGraphicsPipelines(vk.device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline), "present pipeline");
        vkDestroyShaderModule(vk.device, vs, nullptr);
        vkDestroyShaderModule(vk.device, fs, nullptr);
    }

    /// A swapchain destination includes letterbox bars and goes straight to presentation.
    void Render(VkCommandBuffer cmd, VkImageView input, const Image& frame, Settings settings,
                VkExtent2D screen = {}) {
        const bool direct = screen.width != 0;
        if (!direct) screen = {frame.width, frame.height};
        const VkOffset2D origin{s32((screen.width - frame.width) / 2), s32((screen.height - frame.height) / 2)};
        Barrier(cmd, frame.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        const VkRenderingAttachmentInfo attachment{.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                                   .imageView = frame.view,
                                                   .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                                   .loadOp = direct ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                                   .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                                   .clearValue = {.color = {{0, 0, 0, 1}}}};
        const VkRenderingInfo rendering{.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                        .renderArea = {{0, 0}, screen},
                                        .layerCount = 1,
                                        .colorAttachmentCount = 1,
                                        .pColorAttachments = &attachment};
        const VkDescriptorImageInfo image{.sampler = sampler, .imageView = input,
                                          .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkWriteDescriptorSet write = Write(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &image);
        const VkViewport viewport{float(origin.x), float(origin.y), float(frame.width), float(frame.height), 0, 1};
        const VkRect2D scissor{origin, {frame.width, frame.height}};
        vkCmdBeginRendering(cmd, &rendering);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        BindPassDescriptors(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, set_layout, 1, &write);
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(settings), &settings);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        // Keep touch controls in the same tile pass as the scaled game image.
        if (direct && VwOverlay::Visible()) VwOverlay::Render(cmd, frame.view, screen, true);
        vkCmdEndRendering(cmd);
        if (direct) {
            Barrier(cmd, frame.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0);
            return;
        }
        Barrier(cmd, frame.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    }

private:
    VkSampler sampler{};
    VkDescriptorSetLayout set_layout{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
};

// ---- The swapchain ----
struct Swapchain {
#ifdef __ANDROID__
    bool surface_lost = false;
#endif
    VkSwapchainKHR handle{};
    VkSurfaceFormatKHR format{};
    VkPresentModeKHR mode{};
    bool vsync{};
    bool supports_transfer_dst = true;
    VkExtent2D extent{};
    std::vector<VkImage> images;
    std::vector<VkImageView> views;
    std::vector<VkSemaphore> rendered; // per image: the present waits for it
    u32 width{}, height{};             // the window size it was made for

    void ChooseFormat() {
        u32 count = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(vk.physical, vk.surface, &count, nullptr);
        std::vector<VkSurfaceFormatKHR> formats(count);
        vkGetPhysicalDeviceSurfaceFormatsKHR(vk.physical, vk.surface, &count, formats.data());
        format = {VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
        if (count && formats[0].format == VK_FORMAT_UNDEFINED) return;
        for (const auto& f : formats)
            if ((f.format == VK_FORMAT_R8G8B8A8_UNORM || f.format == VK_FORMAT_B8G8R8A8_UNORM) &&
                f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                format = f;
                return;
            }
        for (const auto& f : formats)
            if (f.format == VK_FORMAT_R8G8B8A8_UNORM || f.format == VK_FORMAT_B8G8R8A8_UNORM) {
                format = f;
                return;
            }
        if (count) format = formats[0];
    }

    void ChooseMode() {
        u32 count = 0;
        vkGetPhysicalDeviceSurfacePresentModesKHR(vk.physical, vk.surface, &count, nullptr);
        std::vector<VkPresentModeKHR> modes(count);
        vkGetPhysicalDeviceSurfacePresentModesKHR(vk.physical, vk.surface, &count, modes.data());
        const auto has = [&](VkPresentModeKHR m) { return std::find(modes.begin(), modes.end(), m) != modes.end(); };
        // VSync on is Fifo (no tearing); off is Mailbox when the driver has it, else Immediate.
        vsync = VwSettings::Get().vsync;
        mode = vsync                                  ? VK_PRESENT_MODE_FIFO_KHR
               : has(VK_PRESENT_MODE_MAILBOX_KHR)     ? VK_PRESENT_MODE_MAILBOX_KHR
               : has(VK_PRESENT_MODE_IMMEDIATE_KHR)   ? VK_PRESENT_MODE_IMMEDIATE_KHR
                                                      : VK_PRESENT_MODE_FIFO_KHR;
        std::printf("Swapchain: VSync %s (%s)\n", vsync ? "on" : "off",
                    mode == VK_PRESENT_MODE_FIFO_KHR      ? "Fifo"
                    : mode == VK_PRESENT_MODE_MAILBOX_KHR ? "Mailbox"
                                                          : "Immediate");
    }

    /// Callers hold no queue work on the old images (the queue is idle).
    bool Create(u32 w, u32 h) {
        width = w;
        height = h;
        VkSurfaceCapabilitiesKHR caps;
        const auto status = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk.physical, vk.surface, &caps);
#ifdef __ANDROID__
        if (status == VK_ERROR_SURFACE_LOST_KHR) {
            surface_lost = true;
            return false;
        }
#endif
        Check(status, "surface capabilities");
        extent = caps.currentExtent;
        if (extent.width == UINT32_MAX) {
            extent.width = std::clamp(w, caps.minImageExtent.width, caps.maxImageExtent.width);
            extent.height = std::clamp(h, caps.minImageExtent.height, caps.maxImageExtent.height);
        }
        if (extent.width == 0 || extent.height == 0) return false;
        VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        for (VkCompositeAlphaFlagBitsKHR candidate : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
                                                      VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
                                                      VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                                                      VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR}) {
            if (caps.supportedCompositeAlpha & candidate) {
                alpha = candidate;
                break;
            }
        }
        supports_transfer_dst = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0;
        const VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                        (supports_transfer_dst ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : 0u);
        u32 count = caps.minImageCount + 1;
        if (caps.maxImageCount) count = std::min(count, caps.maxImageCount);
        const VkSwapchainKHR old = handle;
        const VkSwapchainCreateInfoKHR info{
            .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
            .surface = vk.surface,
            .minImageCount = count,
            .imageFormat = format.format,
            .imageColorSpace = format.colorSpace,
            .imageExtent = extent,
            .imageArrayLayers = 1,
            .imageUsage = usage,
            .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
                                ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                : caps.currentTransform,
            .compositeAlpha = alpha,
            .presentMode = mode,
            .clipped = VK_TRUE,
            .oldSwapchain = old};
        VkSwapchainKHR next = VK_NULL_HANDLE;
        const auto created = vkCreateSwapchainKHR(vk.device, &info, nullptr, &next);
#ifdef __ANDROID__
        if (created == VK_ERROR_SURFACE_LOST_KHR || created == VK_ERROR_OUT_OF_DATE_KHR) {
            surface_lost = true;
            return false;
        }
#endif
        Check(created, "swapchain");
        static bool logged_swapchain = false;
        if (!logged_swapchain) {
            std::printf("Swapchain: %ux%u, fmt=%d, images=%u, usage=0x%x (transfer_dst=%d), preTransform=0x%x, alpha=0x%x\n",
                        extent.width, extent.height, int(format.format), count, unsigned(usage),
                        int(supports_transfer_dst), unsigned(info.preTransform), unsigned(alpha));
            logged_swapchain = true;
        }
        handle = next;
        DestroyViews();
        if (old) vkDestroySwapchainKHR(vk.device, old, nullptr);
        vkGetSwapchainImagesKHR(vk.device, handle, &count, nullptr);
        images.resize(count);
        vkGetSwapchainImagesKHR(vk.device, handle, &count, images.data());
        for (VkImage image : images) {
            const VkImageViewCreateInfo view_info{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                                  .image = image,
                                                  .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                                  .format = format.format,
                                                  .subresourceRange = Color};
            VkImageView view;
            Check(vkCreateImageView(vk.device, &view_info, nullptr, &view), "swapchain view");
            views.push_back(view);
            const VkSemaphoreCreateInfo semaphore_info{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            VkSemaphore semaphore;
            Check(vkCreateSemaphore(vk.device, &semaphore_info, nullptr, &semaphore), "semaphore");
            rendered.push_back(semaphore);
        }
        return true;
    }

    void DestroyViews() {
        for (VkImageView v : views) vkDestroyImageView(vk.device, v, nullptr);
        for (VkSemaphore s : rendered) vkDestroySemaphore(vk.device, s, nullptr);
        views.clear();
        rendered.clear();
    }
};

// ---- State (flip thread) ----
Swapchain swapchain;
Anime4k anime4k;
Fsr fsr;
PresentPass present_pass;
VkCommandPool pool;
struct Slot {
    VkCommandBuffer cmd;
    VkFence done;
    VkSemaphore acquired;
    VkDescriptorPool desc_pool;
};
std::array<Slot, InFlight> slots;
u32 slot_index;
Image frame;          // the last game frame at window aspect (TRANSFER_SRC_OPTIMAL once drawn)
bool frame_valid;     // frame holds a game image
float game_ratio = 16.0f / 9.0f;
std::mutex present_frame_mutex;
std::mutex native_views_mutex;
struct NativeViewKey {
    u64 image;
    bool srgb;
    bool operator==(const NativeViewKey&) const = default;
};
struct NativeViewKeyHash {
    size_t operator()(const NativeViewKey& k) const noexcept {
        return std::hash<u64>{}(k.image) ^ (size_t(k.srgb) << 1);
    }
};
std::unordered_map<NativeViewKey, VkImageView, NativeViewKeyHash> native_views;

void WaitIdle() {
    std::scoped_lock lock{queue_mutex};
    vkQueueWaitIdle(vk.queue);
}

/// The swapchain matches the window and the VSync setting; false while the window has no pixels.
bool UpdateSwapchain(bool force) {
    const u32 w = u32(std::max(window->GetWidth(), 0)), h = u32(std::max(window->GetHeight(), 0));
    if (!w || !h) return false;
#ifdef __ANDROID__
    // Android can replace the SurfaceView while the game is in the background.
    // A swapchain for the old ANativeWindow cannot be reused on the new one.
    if (swapchain.surface_lost) {
        if (vk.surface) {
            WaitIdle();
            swapchain.DestroyViews();
            if (swapchain.handle) vkDestroySwapchainKHR(vk.device, swapchain.handle, nullptr);
            swapchain.handle = VK_NULL_HANDLE;
            vkDestroySurfaceKHR(vk.instance, vk.surface, nullptr);
            vk.surface = VK_NULL_HANDLE;
        }
        const auto props = SDL_GetWindowProperties(window->GetSDLWindow());
        if (!SDL_LockProperties(props)) return false;
        auto* native = static_cast<ANativeWindow*>(
            SDL_GetPointerProperty(props, SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr));
        if (native) ANativeWindow_acquire(native);
        SDL_UnlockProperties(props);
        if (!native) return false;
        const VkAndroidSurfaceCreateInfoKHR info{
            .sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR, .window = native};
        VkSurfaceKHR replacement = VK_NULL_HANDLE;
        const auto result = vkCreateAndroidSurfaceKHR(vk.instance, &info, nullptr, &replacement);
        ANativeWindow_release(native);
        if (result != VK_SUCCESS) return false;
        vk.surface = replacement;
        swapchain.surface_lost = false;
        force = true;
    }
#endif
    const bool vsync_changed = VwSettings::Get().vsync != swapchain.vsync;
    if (force || vsync_changed || w != swapchain.width || h != swapchain.height) {
        WaitIdle();
        if (vsync_changed) swapchain.ChooseMode();
        if (!swapchain.Create(w, h)) return false;
    }
    return swapchain.handle != VK_NULL_HANDLE;
}

/// The frame size for the swapchain according to `screen_fit` (fit or stretch).
VkExtent2D FrameSize(VkExtent2D target, int screen_fit) {
    const VwGraphics::Size s = VwGraphics::FrameSize(int(target.width), int(target.height), game_ratio, screen_fit);
    return {u32(s.w), u32(s.h)};
}

VkImageView NativeView(VkImage image, bool srgb) {
    std::scoped_lock lock{native_views_mutex};
    const NativeViewKey key{reinterpret_cast<u64>(image), srgb};
    VkImageView& view = native_views[key];
    if (!view) {
        const VkImageViewCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM,
            // Alpha is excluded from the output.
            .components = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                           VK_COMPONENT_SWIZZLE_ONE},
            .subresourceRange = Color};
        Check(vkCreateImageView(vk.device, &info, nullptr, &view), "native view");
    }
    return view;
}

/// Records the passes from the game's image into `frame`.
void DrawFrame(VkCommandBuffer cmd, VkImage image, u32 width, u32 height, DisplayFormat format, int fit) {
    const bool srgb = format == DisplayFormat::Srgb;
    VkImageView view = NativeView(image, srgb);
    VkExtent2D size{width, height};
    game_ratio = float(width) / float(height);
    auto& s = VwSettings::Get();
    const VkExtent2D frame_size = FrameSize(swapchain.extent, fit);
    if (frame.width != frame_size.width || frame.height != frame_size.height) {
        if (frame.image) WaitIdle();
        DestroyImage(frame);
        frame = CreateImage(frame_size.width, frame_size.height, FrameFormat,
                            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                VK_IMAGE_USAGE_SAMPLED_BIT);
    }
    const VkExtent2D game_size = size;
    view = anime4k.Render(cmd, view, size, frame_size, s.anime4k, srgb);
    const bool fsr1 = s.fsr1, rcas = s.rcas;
    s.image_width = int(game_size.width);
    s.image_height = int(game_size.height);
    s.anime4k_upscaled = size.width != game_size.width || size.height != game_size.height;
    s.window_width = int(frame.width);
    s.window_height = int(frame.height);
    s.rcas_applied = rcas && VwGraphics::FsrPassRuns(fsr1, true, int(size.width), int(size.height),
                                                     int(frame.width), int(frame.height));
    // A larger image is averaged down in the present pass, which also sharpens it (CAS) when
    // sharpening is on: RCAS only runs at the same size or above.
    const bool downscaling = size.width > frame.width || size.height > frame.height;
    PresentPass::Settings settings{
        .color_mode = format == DisplayFormat::Srgb10 ? 1u : 0u,
        .sharpen = downscaling && rcas ? float(VwGraphics::ParseRcasStrength(s.rcas_strength)) / 100.0f : 0.0f};
    if (settings.sharpen > 0.0f) s.rcas_applied = true;
    view = fsr.Render(cmd, view, size, {frame.width, frame.height}, fsr1, rcas,
                      VwGraphics::RcasAttenuation(s.rcas_strength));
    present_pass.Render(cmd, view, frame, settings);
    frame_valid = true;
}

/// VW_FRAME_DUMP_TRIGGER=<file>: when the file exists it is removed and the presented frame is
/// written to VW_DUMP_DIR (default out/dump) as raw BGRA (output_<n>_<w>x<h>.raw).
struct Dump {
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    void* mapped{};
    u32 width{}, height{};
};

Dump RecordDump(VkCommandBuffer cmd) {
    Dump d{.width = frame.width, .height = frame.height};
    const VkBufferCreateInfo info{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                  .size = VkDeviceSize(d.width) * d.height * 4,
                                  .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    Check(vkCreateBuffer(vk.device, &info, nullptr, &d.buffer), "dump buffer");
    VkMemoryRequirements need;
    vkGetBufferMemoryRequirements(vk.device, d.buffer, &need);
    const VkMemoryAllocateInfo allocate{
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = need.size,
        .memoryTypeIndex = MemoryType(need.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                               VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                                               VK_MEMORY_PROPERTY_HOST_CACHED_BIT)};
    Check(vkAllocateMemory(vk.device, &allocate, nullptr, &d.memory), "dump memory");
    Check(vkBindBufferMemory(vk.device, d.buffer, d.memory, 0), "bind dump memory");
    Check(vkMapMemory(vk.device, d.memory, 0, VK_WHOLE_SIZE, 0, &d.mapped), "map dump");
    const VkBufferImageCopy copy{.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                 .imageExtent = {d.width, d.height, 1}};
    vkCmdCopyImageToBuffer(cmd, frame.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, d.buffer, 1, &copy);
    return d;
}

void WaitFence(VkFence fence) {
    for (;;) {
        const VkResult r = vkWaitForFences(vk.device, 1, &fence, VK_TRUE, UINT64_C(5000000000));
        if (r == VK_SUCCESS) return;
        if (r == VK_TIMEOUT) continue;
        Check(r, "wait fence");
    }
}

void WriteDump(Dump& d, VkFence done) {
    static int index;
    WaitFence(done);
    const char* dir = std::getenv("VW_DUMP_DIR");
    char path[512];
    std::snprintf(path, sizeof(path), "%s/output_%03d_%ux%u.raw", dir && *dir ? dir : "out/dump", index++, d.width,
                  d.height);
    if (FILE* f = std::fopen(path, "wb")) {
        std::fwrite(d.mapped, 1, size_t(d.width) * d.height * 4, f);
        std::fclose(f);
    }
    std::printf("Frame dump: %s\n", path);
    vkDestroyBuffer(vk.device, d.buffer, nullptr);
    vkFreeMemory(vk.device, d.memory, nullptr);
}

/// One presentation: the game's image when given (else the last frame, or black when draw is
/// false), the overlay over it.
void Show(VkImage image, u32 width, u32 height, DisplayFormat format, bool draw, u64 native_address = 0) {
    if (!UpdateSwapchain(false)) return;
    Slot& slot = slots[slot_index];
    slot_index = (slot_index + 1) % InFlight;
    WaitFence(slot.done);

    u32 index = 0;
    VkResult acquired = vkAcquireNextImageKHR(vk.device, swapchain.handle, UINT64_MAX, slot.acquired,
                                              VK_NULL_HANDLE, &index);
#ifdef __ANDROID__
    if (acquired == VK_ERROR_SURFACE_LOST_KHR) {
        swapchain.surface_lost = true;
        return;
    }
#endif
    if (acquired == VK_ERROR_OUT_OF_DATE_KHR || acquired == VK_ERROR_SURFACE_LOST_KHR) {
        if (!UpdateSwapchain(true)) return;
        acquired = vkAcquireNextImageKHR(vk.device, swapchain.handle, UINT64_MAX, slot.acquired, VK_NULL_HANDLE,
                                         &index);
    }
    if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR) {
        // The window changes faster than the swapchain keeps up: skip this frame.
        return;
    }
    vkResetFences(vk.device, 1, &slot.done);

    const VkCommandBuffer cmd = slot.cmd;
    vkResetCommandBuffer(cmd, 0);
    if (slot.desc_pool) {
        vkResetDescriptorPool(vk.device, slot.desc_pool, 0);
        current_desc_pool = slot.desc_pool;
    }
    const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                         .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vkBeginCommandBuffer(cmd, &begin);

    static const char* dump_trigger = std::getenv("VW_FRAME_DUMP_TRIGGER");
    std::unique_lock frame_lock{present_frame_mutex};
#ifdef __ANDROID__
    // PresentAgain can rebuild the cached frame from the last native snapshot.
    static u64 direct_address;
    static DisplayFormat direct_format;
    if (!draw && direct_address) {
        native_address = direct_address;
        format = direct_format;
    }
#endif
    if (native_address) {
        void* native_img = nullptr;
        u32 nw = 0, nh = 0;
        if (native_present_image(native_address, &native_img, &nw, &nh)) {
            image = static_cast<VkImage>(native_img);
            width = nw;
            height = nh;
        }
    }
    const int fit = VwSettings::Get().screen_fit.load();
    const bool dump = image && dump_trigger && std::remove(dump_trigger) == 0;
    VwOverlay::NotePresent();
    const bool overlay = VwOverlay::Visible();
    Dump dumped;
    bool direct = false;
#ifdef __ANDROID__
    auto& settings = VwSettings::Get();
    if (draw && native_address && image && width && height && !dump &&
        swapchain.format.format == FrameFormat && !settings.anime4k && !settings.fsr1) {
        game_ratio = float(width) / float(height);
        const auto size = FrameSize(swapchain.extent, fit);
        const bool native = width == size.width && height == size.height;
        const bool upscale = width < size.width && height < size.height;
        if (upscale || (native && !settings.rcas)) {
            const Image target{swapchain.images[index], {}, swapchain.views[index], size.width, size.height};
            // At 1:1 the snapshot already contains the exact sRGB output bytes.
            // Read them through the UNORM view to avoid decoding and re-encoding.
            const bool copy = native && format == DisplayFormat::Srgb;
            const u32 mode = copy ? 2u : format == DisplayFormat::Srgb10 ? 1u : 0u;
            present_pass.Render(cmd, NativeView(image, !copy && format == DisplayFormat::Srgb),
                                target, {mode, 0.0f}, swapchain.extent);
            settings.image_width = int(width);
            settings.image_height = int(height);
            settings.window_width = int(size.width);
            settings.window_height = int(size.height);
            settings.anime4k_upscaled = false;
            settings.rcas_applied = false;
            static bool noted;
            if (!noted) std::printf("VideoOut: direct Android presentation %ux%u mode %u\n", size.width, size.height, mode);
            noted = true;
            direct_format = format;
            direct_address = native_address;
            frame_valid = false;
            direct = true;
        }
    }
    if (!direct) direct_address = 0;
#endif
    if (!direct) {
        if (image) DrawFrame(cmd, image, width, height, format, fit);
        else if (draw) frame_valid = false;
        if (dump) dumped = RecordDump(cmd);

        const VkImage target = swapchain.images[index];
        if (!swapchain.supports_transfer_dst) {
            if (frame_valid) {
                Barrier(cmd, frame.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
                const Image swap_img{target, {}, swapchain.views[index], frame.width, frame.height};
                present_pass.Render(cmd, frame.view, swap_img, {2u, 0.0f}, swapchain.extent);
                Barrier(cmd, frame.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                        VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
            } else {
                Barrier(cmd, target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
                        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
                const VkRenderingAttachmentInfo att{.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                                    .imageView = swapchain.views[index],
                                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                                    .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                                    .clearValue = {.color = {{0, 0, 0, 1}}}};
                const VkRenderingInfo ri{.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                         .renderArea = {{0, 0}, swapchain.extent},
                                         .layerCount = 1,
                                         .colorAttachmentCount = 1,
                                         .pColorAttachments = &att};
                vkCmdBeginRendering(cmd, &ri);
                if (overlay) VwOverlay::Render(cmd, swapchain.views[index], swapchain.extent, true);
                vkCmdEndRendering(cmd);
                Barrier(cmd, target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                        VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0);
            }
        } else {
        Barrier(cmd, target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                VK_ACCESS_2_TRANSFER_WRITE_BIT);
        const VkClearColorValue black{{0.0f, 0.0f, 0.0f, 1.0f}};
        const VkExtent2D e = swapchain.extent;
        VkImageBlit blit{};
        if (frame_valid) {
            if (fit == VwGraphics::ScreenFitStretch) {
                blit = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                        .srcOffsets = {{0, 0, 0}, {s32(frame.width), s32(frame.height), 1}},
                        .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                        .dstOffsets = {{0, 0, 0}, {s32(e.width), s32(e.height), 1}}};
            } else {
                // Letterboxed at the frame's own aspect ratio.
                const float frame_aspect = float(frame.width) / float(frame.height);
                u32 w = e.width, h = e.height;
                if (frame_aspect > float(e.width) / float(e.height)) h = u32(float(e.width) / frame_aspect);
                else w = u32(float(e.height) * frame_aspect);
                const s32 x = s32(e.width - w) / 2, y = s32(e.height - h) / 2;
                blit = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                        .srcOffsets = {{0, 0, 0}, {s32(frame.width), s32(frame.height), 1}},
                        .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                        .dstOffsets = {{x, y, 0}, {x + s32(w), y + s32(h), 1}}};
            }
        }
        // A full blit overwrites every pixel, including on a newly acquired image.
        const bool clear = !frame_valid || blit.dstOffsets[1].x != s32(e.width) ||
                           blit.dstOffsets[1].y != s32(e.height) ||
                           blit.dstOffsets[0].x != 0 || blit.dstOffsets[0].y != 0;
        if (clear)
            vkCmdClearColorImage(cmd, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &Color);
        if (frame_valid) {
            if (clear)
                MemoryBarrier(cmd, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                              VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
            vkCmdBlitImage(cmd, frame.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
        }
        if (overlay) {
            Barrier(cmd, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                    VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
            VwOverlay::Render(cmd, swapchain.views[index], swapchain.extent);
            Barrier(cmd, target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0);
        } else {
            Barrier(cmd, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                    VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0);
        }
        }
    }
    vkEndCommandBuffer(cmd);

    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    const VkSubmitInfo submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                              .waitSemaphoreCount = 1,
                              .pWaitSemaphores = &slot.acquired,
                              .pWaitDstStageMask = &wait_stage,
                              .commandBufferCount = 1,
                              .pCommandBuffers = &cmd,
                              .signalSemaphoreCount = 1,
                              .pSignalSemaphores = &swapchain.rendered[index]};
    const VkPresentInfoKHR present{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                                   .waitSemaphoreCount = 1,
                                   .pWaitSemaphores = &swapchain.rendered[index],
                                   .swapchainCount = 1,
                                   .pSwapchains = &swapchain.handle,
                                   .pImageIndices = &index};
    VkResult presented;
    {
        std::scoped_lock lock{queue_mutex};
        Check(vkQueueSubmit(vk.queue, 1, &submit, slot.done), "present submit");
        frame_lock.unlock();
        presented = vkQueuePresentKHR(vk.queue, &present);
    }
#ifdef __ANDROID__
    if (presented == VK_ERROR_SURFACE_LOST_KHR) swapchain.surface_lost = true;
#endif
    if (presented == VK_SUCCESS || presented == VK_SUBOPTIMAL_KHR)
        VwSettings::Get().image_stretched = (direct || frame_valid) && fit == VwGraphics::ScreenFitStretch;
#ifdef __ANDROID__
    // A rotated Android surface can report SUBOPTIMAL on every successful
    // identity-transform present. Recreating the same swapchain drains the
    // queue each time. UpdateSwapchain(false) checks size and vsync on entry.
    if (presented == VK_ERROR_OUT_OF_DATE_KHR) UpdateSwapchain(true);
#else
    if (presented == VK_ERROR_OUT_OF_DATE_KHR || presented == VK_SUBOPTIMAL_KHR) UpdateSwapchain(true);
#endif
    if (dump) WriteDump(dumped, slot.done);
}

} // namespace

void PresenterInit() {
    if (vk.push_descriptor) {
        PushDescriptorSet = reinterpret_cast<PFN_vkCmdPushDescriptorSetKHR>(
            vkGetDeviceProcAddr(vk.device, "vkCmdPushDescriptorSetKHR"));
        if (!PushDescriptorSet) {
            std::printf("Vulkan: vkCmdPushDescriptorSetKHR unresolved; using descriptor pool fallback\n");
            vk.push_descriptor = false;
        }
    }
    swapchain.ChooseFormat();
    swapchain.ChooseMode();
    bool sc_ok = swapchain.Create(u32(std::max(window->GetWidth(), 1)), u32(std::max(window->GetHeight(), 1)));
#ifdef __ANDROID__
    // During portrait->landscape startup rotation on Android, the SurfaceView can resize or recreate.
    for (int tries = 0; !sc_ok && tries < 25; ++tries) {
        SDL_Delay(40);
        sc_ok = UpdateSwapchain(true);
    }
#endif
    (void)sc_ok;
    const VkCommandPoolCreateInfo pool_info{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                            .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                            .queueFamilyIndex = vk.family};
    Check(vkCreateCommandPool(vk.device, &pool_info, nullptr, &pool), "command pool");
    for (Slot& slot : slots) {
        const VkCommandBufferAllocateInfo cmd_info{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                                   .commandPool = pool,
                                                   .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                                   .commandBufferCount = 1};
        Check(vkAllocateCommandBuffers(vk.device, &cmd_info, &slot.cmd), "command buffer");
        const VkFenceCreateInfo fence_info{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
                                           .flags = VK_FENCE_CREATE_SIGNALED_BIT};
        Check(vkCreateFence(vk.device, &fence_info, nullptr, &slot.done), "fence");
        const VkSemaphoreCreateInfo semaphore_info{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        Check(vkCreateSemaphore(vk.device, &semaphore_info, nullptr, &slot.acquired), "semaphore");
        if (!vk.push_descriptor) {
            const VkDescriptorPoolSize sizes[] = {
                {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 128},
                {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 64},
                {VK_DESCRIPTOR_TYPE_SAMPLER, 64},
                {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 64},
                {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 32},
            };
            const VkDescriptorPoolCreateInfo dp_info{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                                     .maxSets = 128,
                                                     .poolSizeCount = u32(std::size(sizes)),
                                                     .pPoolSizes = sizes};
            Check(vkCreateDescriptorPool(vk.device, &dp_info, nullptr, &slot.desc_pool), "presenter descriptor pool");
        }
    }
    anime4k.Create();
    fsr.Create();
    present_pass.Create();
    VwOverlay::Init(swapchain.format.format, std::max<u32>(u32(swapchain.images.size()), 2u));
}

void Present(VkImage image, u32 width, u32 height, DisplayFormat format) {
    Show(image, width, height, format, true);
}

void PresentNative(u64 display_address, DisplayFormat format) {
    Show(VK_NULL_HANDLE, 0, 0, format, true, display_address);
}

void PresentAgain() {
    Show(VK_NULL_HANDLE, 0, 0, DisplayFormat::Srgb, false);
}

} // namespace Platform

extern "C" void vwgpu_presenter_drop_image(uint64_t vk_image) {
    if (!vk_image || !Platform::vk.device) return;
    /* Serialize with FlipThread's DrawFrame()+vkQueueSubmit() and drain the shared graphics queue
     * so no in-flight presenter command buffer still samples this image or its view. */
    std::scoped_lock frame_lock{Platform::present_frame_mutex};
    Platform::WaitIdle();
    std::scoped_lock lock{Platform::native_views_mutex};
    for (bool srgb : {false, true}) {
        auto it = Platform::native_views.find(Platform::NativeViewKey{vk_image, srgb});
        if (it != Platform::native_views.end()) {
            vkDestroyImageView(Platform::vk.device, it->second, nullptr);
            Platform::native_views.erase(it);
        }
    }
}
