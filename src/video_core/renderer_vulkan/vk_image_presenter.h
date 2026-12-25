// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#pragma once

#include <array>
#include <condition_variable>
#include <mutex>
#include <queue>
#include "common/common_types.h"
#include "common/polyfill_thread.h"
#ifdef HAVE_LIBRETRO
#include "citra_libretro/libretro_vk.h"
#else
#include "video_core/renderer_vulkan/vk_present_window.h"
#endif

namespace Frontend {
class EmuWindow;
}

namespace Vulkan {

class Instance;
class Scheduler;

/**
 * Shows frames in a window without a swapchain: a frame is copied to host memory and given to the
 * window as an image. The presents of two swapchains can hold each other up in the driver, which
 * makes the frame times of the main window uneven.
 */
class ImagePresenter {
    static constexpr std::size_t NumSlots = 3;

    struct Slot {
        Frame frame{};
        vk::Buffer buffer{};
        VmaAllocation allocation{};
        void* mapped{};
        u64 tick{};
        Frontend::EmuWindow* window{};
    };

public:
    explicit ImagePresenter(const Instance& instance, Scheduler& scheduler,
                            PresentWindow& main_window);
    ~ImagePresenter();

    /// Returns a frame of the given size to draw to, or nullptr if all of them are still in use.
    Frame* TryGetFrame(u32 width, u32 height);

    /// Records the copy of the frame TryGetFrame returned, which is then shown in the window. The
    /// caller must flush the scheduler.
    void Present(Frontend::EmuWindow& window);

private:
    void DestroyBuffer(Slot& slot);
    void PresentThread(std::stop_token token);

    const Instance& instance;
    Scheduler& scheduler;
    PresentWindow& main_window;
    std::array<Slot, NumSlots> slots;
    std::queue<Slot*> free_queue;
    std::queue<Slot*> present_queue;
    std::mutex queue_mutex;
    std::condition_variable_any present_cv;
    std::jthread present_thread;
};

} // namespace Vulkan
