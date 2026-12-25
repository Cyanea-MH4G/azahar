// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#include "common/assert.h"
#include "common/logging/log.h"
#include "common/thread.h"
#include "core/frontend/emu_window.h"
#include "video_core/renderer_vulkan/vk_image_presenter.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

#include <vk_mem_alloc.h>

namespace Vulkan {

ImagePresenter::ImagePresenter(const Instance& instance_, Scheduler& scheduler_,
                               PresentWindow& main_window_)
    : instance{instance_}, scheduler{scheduler_}, main_window{main_window_} {
    for (Slot& slot : slots) {
        free_queue.push(&slot);
    }
    present_thread = std::jthread([this](std::stop_token token) { PresentThread(token); });
}

ImagePresenter::~ImagePresenter() {
    // Everything that was recorded must reach the GPU, the thread may be waiting for it
    scheduler.Finish();
    present_thread.request_stop();
    present_thread.join();

    const vk::Device device = instance.GetDevice();
    for (Slot& slot : slots) {
        DestroyBuffer(slot);
        if (slot.frame.image) {
            device.destroyFramebuffer(slot.frame.framebuffer);
            device.destroyImageView(slot.frame.image_view);
            vmaDestroyImage(instance.GetAllocator(), slot.frame.image, slot.frame.allocation);
        }
    }
}

void ImagePresenter::DestroyBuffer(Slot& slot) {
    if (slot.buffer) {
        vmaDestroyBuffer(instance.GetAllocator(), slot.buffer, slot.allocation);
        slot.buffer = vk::Buffer{};
    }
}

Frame* ImagePresenter::TryGetFrame(u32 width, u32 height) {
    if (width == 0 || height == 0) {
        return nullptr;
    }

    Slot* slot{};
    {
        std::scoped_lock lock{queue_mutex};
        if (free_queue.empty()) {
            return nullptr;
        }
        slot = free_queue.front();
    }

    // The GPU is done with a free slot, so it can be changed right away
    if (slot->frame.width == width && slot->frame.height == height) {
        return &slot->frame;
    }

    main_window.RecreateFrame(&slot->frame, width, height);
    DestroyBuffer(*slot);

    const VkBufferCreateInfo buffer_info = static_cast<VkBufferCreateInfo>(vk::BufferCreateInfo{
        .size = static_cast<vk::DeviceSize>(width) * height * 4,
        .usage = vk::BufferUsageFlagBits::eTransferDst,
    });
    const VmaAllocationCreateInfo alloc_create_info = {
        .flags = VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT |
                 VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
        .requiredFlags = 0,
        .preferredFlags = 0,
        .pool = VK_NULL_HANDLE,
        .pUserData = nullptr,
    };
    VkBuffer unsafe_buffer{};
    VmaAllocationInfo alloc_info{};
    const VkResult result =
        vmaCreateBuffer(instance.GetAllocator(), &buffer_info, &alloc_create_info, &unsafe_buffer,
                        &slot->allocation, &alloc_info);
    if (result != VK_SUCCESS) [[unlikely]] {
        LOG_CRITICAL(Render_Vulkan, "Failed allocating image buffer with error {}",
                     static_cast<int>(result));
        UNREACHABLE();
    }
    slot->buffer = vk::Buffer{unsafe_buffer};
    slot->mapped = alloc_info.pMappedData;
    return &slot->frame;
}

void ImagePresenter::Present(Frontend::EmuWindow& window) {
    Slot* slot{};
    {
        std::scoped_lock lock{queue_mutex};
        slot = free_queue.front();
        free_queue.pop();
    }

    scheduler.Record([image = slot->frame.image, buffer = slot->buffer, width = slot->frame.width,
                      height = slot->frame.height](vk::CommandBuffer cmdbuf) {
        const vk::ImageMemoryBarrier read_barrier = {
            .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
            .dstAccessMask = vk::AccessFlagBits::eTransferRead,
            .oldLayout = vk::ImageLayout::eTransferSrcOptimal,
            .newLayout = vk::ImageLayout::eTransferSrcOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange{
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
        };
        const vk::MemoryBarrier host_barrier = {
            .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
            .dstAccessMask = vk::AccessFlagBits::eHostRead,
        };
        const vk::BufferImageCopy copy = {
            .bufferOffset = 0,
            .bufferRowLength = 0,
            .bufferImageHeight = 0,
            .imageSubresource{
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
            .imageOffset = {0, 0, 0},
            .imageExtent = {width, height, 1},
        };
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput,
                               vk::PipelineStageFlagBits::eTransfer, vk::DependencyFlags{}, {}, {},
                               read_barrier);
        cmdbuf.copyImageToBuffer(image, vk::ImageLayout::eTransferSrcOptimal, buffer, copy);
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
                               vk::PipelineStageFlagBits::eHost, vk::DependencyFlags{},
                               host_barrier, {}, {});
    });

    slot->tick = scheduler.CurrentTick();
    slot->window = &window;
    std::scoped_lock lock{queue_mutex};
    present_queue.push(slot);
    present_cv.notify_one();
}

void ImagePresenter::PresentThread(std::stop_token token) {
    Common::SetCurrentThreadName("ImagePresent");
    const bool is_rgba = main_window.GetSurfaceFormat() == vk::Format::eR8G8B8A8Unorm;
    while (!token.stop_requested()) {
        Slot* slot{};
        {
            std::unique_lock lock{queue_mutex};
            Common::CondvarWait(present_cv, lock, token, [this] { return !present_queue.empty(); });
            if (token.stop_requested()) {
                return;
            }
            slot = present_queue.front();
            present_queue.pop();
        }

        scheduler.GetMasterSemaphore()->Wait(slot->tick);
        vmaInvalidateAllocation(instance.GetAllocator(), slot->allocation, 0, VK_WHOLE_SIZE);
        slot->window->PresentImage(static_cast<const u8*>(slot->mapped), slot->frame.width,
                                   slot->frame.height, is_rgba);

        std::scoped_lock lock{queue_mutex};
        free_queue.push(slot);
    }
}

} // namespace Vulkan
