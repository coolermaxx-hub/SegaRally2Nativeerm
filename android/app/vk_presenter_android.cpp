// Android port: VkPresenter (src/video/vk_presenter.h) over SDL's window, in
// place of vk_presenter.cpp, which is Windows' own. The Vulkan calls follow
// that file; what is different on a phone:
// - the screen's surface comes and goes with the app (surface_lost)
// - preTransform IDENTITY: Android turns the picture, not the program
// - VK_SUBOPTIMAL_KHR is normal and does not rebuild the swapchain
// - the picture may be smaller than the screen, which enlarges it (g_android_output)
// - an image may be recorded while the one before is still drawn (android_wait_image)
// - each image can be meant for one refresh of the screen (android_show_at)
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "../../src/common/clock.h"
#include "../../src/video/vk_presenter.h"
#include "app.h"

// hwnd_ is the SDL_Window
static SDL_Window* window_of(HWND h) { return reinterpret_cast<SDL_Window*>(h); }
std::atomic<bool> g_android_surface_lost{false}, g_android_resize{false};
float g_android_output = 1.0f;

// The other image's command buffer, fence and semaphore: they take turns with VkPresenter's own
static struct { VkCommandBuffer cmd = VK_NULL_HANDLE; VkFence fence = VK_NULL_HANDLE; VkSemaphore acquired = VK_NULL_HANDLE; } g_other;
static VkDevice g_device = VK_NULL_HANDLE;
static VkFence g_next_fence = VK_NULL_HANDLE, g_last_fence = VK_NULL_HANDLE;   // the next image's (used two images ago), the last one's
static bool g_timed = false;       // VK_GOOGLE_display_timing
static double g_show_at = 0;
static uint32_t g_present_id = 0;

double android_wait_image(bool all) {
    const double from = qpc_seconds();
    VkFence fences[2] = {g_next_fence, g_last_fence};
    if (g_device && g_next_fence) vkWaitForFences(g_device, all && g_last_fence ? 2 : 1, fences, VK_TRUE, UINT64_MAX);
    return qpc_seconds() - from;
}
void android_show_at(double seconds) { g_show_at = seconds; }

static VkSwapchainKHR g_timed_swapchain = VK_NULL_HANDLE;
std::vector<AndroidShown> android_shown() {
    VkPastPresentationTimingGOOGLE past[16];
    uint32_t n = 16;
    std::vector<AndroidShown> out;
    if (!g_timed || !g_timed_swapchain) return out;
    if (const VkResult r = vkGetPastPresentationTimingGOOGLE(g_device, g_timed_swapchain, &n, past); r != VK_SUCCESS && r != VK_INCOMPLETE) return out;
    for (uint32_t i = 0; i < n; i++)
        if (past[i].desiredPresentTime && past[i].actualPresentTime)
            out.push_back({double(past[i].desiredPresentTime) * 1e-9, double(past[i].actualPresentTime) * 1e-9, double(past[i].earliestPresentTime) * 1e-9});
    return out;
}

static bool check(VkResult r, const char* what) {
    if (r == VK_SUCCESS) return true;
    printf("[vulkan] %s failed (%d)\n", what, int(r));
    return false;
}

void vk_image_barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
                      VkImageAspectFlags aspect, uint32_t layers) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {aspect, 0, 1, 0, layers};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
}

bool VkPresenter::init(const char* title, int width, int height, bool, int, int, int, bool) {
    SDL_Window* win = SDL_CreateWindow(title, width, height, SDL_WINDOW_VULKAN | SDL_WINDOW_FULLSCREEN);
    if (!win) return printf("[video] SDL_CreateWindow: %s\n", SDL_GetError()), false;
    hwnd_ = reinterpret_cast<HWND>(win);
    if (!SDL_Vulkan_LoadLibrary(nullptr)) return printf("[vulkan] %s\n", SDL_GetError()), false;
    volkInitializeCustom(reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr()));

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = title;
    app.apiVersion = VK_API_VERSION_1_3;
    Uint32 count = 0;
    const char* const* names = SDL_Vulkan_GetInstanceExtensions(&count);
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = count;
    ici.ppEnabledExtensionNames = names;
    if (!check(vkCreateInstance(&ici, nullptr, &instance_), "vkCreateInstance")) return false;
    volkLoadInstance(instance_);
    if (!SDL_Vulkan_CreateSurface(win, instance_, nullptr, &surface_))
        return printf("[vulkan] surface: %s\n", SDL_GetError()), false;

    uint32_t n = 0;
    vkEnumeratePhysicalDevices(instance_, &n, nullptr);
    std::vector<VkPhysicalDevice> gpus(n);
    vkEnumeratePhysicalDevices(instance_, &n, gpus.data());
    for (VkPhysicalDevice g : gpus) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(g, &p);
        if (gpu_ || p.apiVersion < VK_API_VERSION_1_3) continue;
        uint32_t qn = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(g, &qn, nullptr);
        std::vector<VkQueueFamilyProperties> qs(qn);
        vkGetPhysicalDeviceQueueFamilyProperties(g, &qn, qs.data());
        for (uint32_t q = 0; q < qn && !gpu_; q++) {
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(g, q, surface_, &present);
            if (!(qs[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) || !present) continue;
            gpu_ = g;
            queue_family_ = q;
            device_name_ = p.deviceName;
        }
    }
    if (!gpu_) return printf("[vulkan] no GPU with Vulkan 1.3\n"), false;

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = queue_family_;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    VkPhysicalDeviceVulkan12Features have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    query.pNext = &have;
    vkGetPhysicalDeviceFeatures2(gpu_, &query);
    update_after_bind_ = have.descriptorBindingSampledImageUpdateAfterBind;
    independent_blend_ = query.features.independentBlend == VK_TRUE;
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    f12.descriptorBindingPartiallyBound = VK_TRUE;
    f12.descriptorBindingUpdateUnusedWhilePending = VK_TRUE;
    f12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
    f12.runtimeDescriptorArray = have.runtimeDescriptorArray;
    f12.descriptorBindingSampledImageUpdateAfterBind = have.descriptorBindingSampledImageUpdateAfterBind;
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    f13.pNext = &f12;
    f13.dynamicRendering = VK_TRUE;
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    features.pNext = &f13;
    features.features.samplerAnisotropy = VK_TRUE;
    features.features.independentBlend = independent_blend_ ? VK_TRUE : VK_FALSE;
    std::vector<const char*> wanted = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    uint32_t en = 0;
    vkEnumerateDeviceExtensionProperties(gpu_, nullptr, &en, nullptr);
    std::vector<VkExtensionProperties> offered(en);
    vkEnumerateDeviceExtensionProperties(gpu_, nullptr, &en, offered.data());
    for (const VkExtensionProperties& e : offered) g_timed |= strcmp(e.extensionName, VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME) == 0;
    if (g_timed) wanted.push_back(VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME);
    printf("[video] images %s\n", g_timed ? "for a set refresh" : "shown as they come");
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.pNext = &features;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = uint32_t(wanted.size());
    dci.ppEnabledExtensionNames = wanted.data();
    if (!check(vkCreateDevice(gpu_, &dci, nullptr, &device_), "vkCreateDevice")) return false;
    volkLoadDevice(device_);
    vkGetDeviceQueue(device_, queue_family_, 0, &queue_);

    // Pipelines compiled in earlier runs
    std::vector<uint8_t> data;
    if (FILE* f = pipeline_cache_file_.empty() ? nullptr : fopen(pipeline_cache_file_.c_str(), "rb")) {
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (size > 0) {
            data.resize(size_t(size));
            if (fread(data.data(), 1, data.size(), f) != data.size()) data.clear();
        }
        fclose(f);
    }
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(gpu_, &props);
    uint32_t head[4] = {};
    if (data.size() >= 16 + VK_UUID_SIZE) memcpy(head, data.data(), sizeof head);
    if (head[1] != VK_PIPELINE_CACHE_HEADER_VERSION_ONE || head[2] != props.vendorID || head[3] != props.deviceID ||
        memcmp(data.data() + 16, props.pipelineCacheUUID, VK_UUID_SIZE) != 0)
        data.clear();   // from another GPU or driver, or none
    VkPipelineCacheCreateInfo cci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    cci.initialDataSize = data.size();
    cci.pInitialData = data.empty() ? nullptr : data.data();
    if (vkCreatePipelineCache(device_, &cci, nullptr, &pipeline_cache_) == VK_SUCCESS) pipeline_cache_saved_ = data.size();

    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = queue_family_;
    vkCreateCommandPool(device_, &pci, nullptr, &pool_);
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = pool_;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    vkAllocateCommandBuffers(device_, &cai, &cmd_);
    vkAllocateCommandBuffers(device_, &cai, &g_other.cmd);
    VkSemaphoreCreateInfo semi{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    vkCreateSemaphore(device_, &semi, nullptr, &acquired_);
    vkCreateSemaphore(device_, &semi, nullptr, &g_other.acquired);
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    vkCreateFence(device_, &fi, nullptr, &fence_);
    vkCreateFence(device_, &fi, nullptr, &g_other.fence);
    g_device = device_, g_next_fence = fence_, g_last_fence = g_other.fence;
    if (!create_swapchain()) return false;
    show_wait();
    return true;
}

void VkPresenter::destroy_swapchain() {
    for (uint32_t i = 0; i < image_count_; i++)
        if (views_[i]) vkDestroyImageView(device_, views_[i], nullptr);
    image_count_ = 0;
    if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = g_timed_swapchain = VK_NULL_HANDLE;
}

bool VkPresenter::create_swapchain() {
    if (g_android_surface_lost) {   // back from the background: Android made another surface
        destroy_swapchain();
        if (surface_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
        surface_ = VK_NULL_HANDLE;
        if (!SDL_Vulkan_CreateSurface(window_of(hwnd_), instance_, nullptr, &surface_)) {
            surface_ = VK_NULL_HANDLE;
            return false;
        }
        g_android_surface_lost = false;
    }
    VkSurfaceCapabilitiesKHR caps;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu_, surface_, &caps) != VK_SUCCESS) {
        g_android_surface_lost = true;
        return false;
    }
    VkExtent2D size = caps.currentExtent;
    if (size.width == UINT32_MAX) {
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(window_of(hwnd_), &w, &h);
        size = {uint32_t(w), uint32_t(h)};
    }
    if (!size.width || !size.height) return false;
    auto scaled = [](uint32_t v, uint32_t lo, uint32_t hi) {
        return std::clamp(uint32_t(float(v) * g_android_output + 0.5f), lo, std::max(lo, hi));
    };
    size.width = scaled(size.width, caps.minImageExtent.width, caps.maxImageExtent.width);
    size.height = scaled(size.height, caps.minImageExtent.height, caps.maxImageExtent.height);

    uint32_t fn = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_, surface_, &fn, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(fn);
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_, surface_, &fn, formats.data());
    if (formats.empty()) return false;
    VkSurfaceFormatKHR format = formats[0];
    for (auto& f : formats)
        if (f.format == VK_FORMAT_R8G8B8A8_UNORM && format.format != VK_FORMAT_B8G8R8A8_UNORM) format = f;
        else if (f.format == VK_FORMAT_B8G8R8A8_UNORM) format = f;

    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = surface_;
    ci.minImageCount = std::min(std::max(caps.minImageCount, 3u), caps.maxImageCount ? caps.maxImageCount : 8u);
    ci.imageFormat = format.format;
    ci.imageColorSpace = format.colorSpace;
    ci.imageExtent = size;
    ci.imageArrayLayers = 1;
    ci.imageUsage = caps.supportedUsageFlags & (VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                          ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : caps.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & ci.compositeAlpha))
        ci.compositeAlpha = VkCompositeAlphaFlagBitsKHR(caps.supportedCompositeAlpha & (~caps.supportedCompositeAlpha + 1));
    ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    ci.clipped = VK_TRUE;
    VkSwapchainKHR old = swapchain_, made = VK_NULL_HANDLE;
    ci.oldSwapchain = old;
    VkResult r = vkCreateSwapchainKHR(device_, &ci, nullptr, &made);
    destroy_swapchain();
    if (r != VK_SUCCESS) {
        if (r == VK_ERROR_SURFACE_LOST_KHR || r == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR) g_android_surface_lost = true;
        return check(r, "vkCreateSwapchainKHR");
    }
    swapchain_ = g_timed_swapchain = made;
    format_ = format.format;
    extent_ = size;
    vkGetSwapchainImagesKHR(device_, swapchain_, &image_count_, nullptr);
    images_.assign(image_count_, VK_NULL_HANDLE);
    views_.assign(image_count_, VK_NULL_HANDLE);
    if (!check(vkGetSwapchainImagesKHR(device_, swapchain_, &image_count_, images_.data()), "vkGetSwapchainImagesKHR")) return false;
    if (rendered_.size() < image_count_) rendered_.resize(image_count_, VK_NULL_HANDLE);
    VkSemaphoreCreateInfo semi{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (uint32_t i = 0; i < image_count_; i++) {
        if (!rendered_[i]) vkCreateSemaphore(device_, &semi, nullptr, &rendered_[i]);
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = images_[i];
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = format_;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (!check(vkCreateImageView(device_, &vi, nullptr, &views_[i]), "vkCreateImageView")) return false;
    }
    printf("[video] screen picture %ux%u, format %d, %u images\n", size.width, size.height, int(format_), image_count_);
    return true;
}

void VkPresenter::frame(const RecordFn& record) {
    if (!device_ || lost_) return;
    if (g_android_resize.exchange(false)) resized_ = true;
    if (resized_ || g_android_surface_lost || !swapchain_) {
        vkDeviceWaitIdle(device_);
        if (!create_swapchain()) {
            SDL_Delay(50);
            return;
        }
        resized_ = false;
    }
    double t0 = qpc_seconds();
    lost_ |= vkWaitForFences(device_, 1, &fence_, VK_TRUE, UINT64_MAX) == VK_ERROR_DEVICE_LOST;
    double t_fence = qpc_seconds();
    uint32_t index = 0;
    VkResult r = vkAcquireNextImageKHR(device_, swapchain_, 1'000'000'000, acquired_, VK_NULL_HANDLE, &index);
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
        if (r == VK_ERROR_SURFACE_LOST_KHR) g_android_surface_lost = true;
        if (r == VK_ERROR_DEVICE_LOST) lost_ = true;
        if (r != VK_TIMEOUT) resized_ = true;
        return;
    }
    vkResetFences(device_, 1, &fence_);
    double t1 = qpc_seconds();
    vkResetCommandBuffer(cmd_, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd_, &bi);
    vk_image_barrier(cmd_, images_[index], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    current_image_ = images_[index];
    record(cmd_, views_[index], extent_);
    double t2 = qpc_seconds();
    vk_image_barrier(cmd_, images_[index], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    vkEndCommandBuffer(cmd_);
    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &acquired_;
    si.pWaitDstStageMask = &wait_stage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd_;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &rendered_[index];
    r = vkQueueSubmit(queue_, 1, &si, fence_);
    if (!check(r, "vkQueueSubmit")) {
        lost_ = true;
        return;
    }
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &rendered_[index];
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain_;
    pi.pImageIndices = &index;
    const VkPresentTimeGOOGLE when{++g_present_id, uint64_t(g_show_at * 1e9)};   // (CLOCK_MONOTONIC, as qpc_seconds)
    const VkPresentTimesInfoGOOGLE times{VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE, nullptr, 1, &when};
    if (g_timed && g_show_at > 0) pi.pNext = &times;
    g_show_at = 0;
    r = vkQueuePresentKHR(queue_, &pi);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) resized_ = true;
    if (r == VK_ERROR_SURFACE_LOST_KHR) g_android_surface_lost = true;
    double t3 = qpc_seconds();
    timing_.gpu_wait += t1 - t0;
    timing_.record += t2 - t1;
    timing_.present += t3 - t2;
    timing_.frames++;
    last_ = {t_fence - t0, t1 - t_fence, t2 - t1, t3 - t2, 0};
    std::swap(cmd_, g_other.cmd);
    std::swap(fence_, g_other.fence);
    std::swap(acquired_, g_other.acquired);
    g_next_fence = fence_, g_last_fence = g_other.fence;
}

// The loading picture: a dark ground and a bar (0 to 1; negative: none), in clears alone
void VkPresenter::show_wait(const char*, float done) {
    if (!device_ || !swapchain_) return;
    pump();
    frame([&](VkCommandBuffer cmd, VkImageView view, VkExtent2D extent) {
        VkRenderingAttachmentInfo at{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        at.imageView = view;
        at.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        at.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        at.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        at.clearValue.color = {{0.03f, 0.04f, 0.07f, 1}};
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea.extent = extent;
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &at;
        vkCmdBeginRendering(cmd, &ri);
        if (done >= 0) {
            const uint32_t w = extent.width / 2, h = std::max(4u, extent.height / 60), x = extent.width / 4,
                           y = extent.height / 2;
            auto bar = [&](uint32_t length, float r, float g, float b) {
                if (!length) return;
                VkClearAttachment c{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
                c.clearValue.color = {{r, g, b, 1}};
                VkClearRect rect{{{int32_t(x), int32_t(y)}, {length, h}}, 0, 1};
                vkCmdClearAttachments(cmd, 1, &c, 1, &rect);
            };
            bar(w, 0.12f, 0.15f, 0.22f);
            bar(uint32_t(float(w) * std::clamp(done, 0.0f, 1.0f)), 0.25f, 0.6f, 1.0f);
        }
        vkCmdEndRendering(cmd);
    });
}

nico::WaitSpinner::~WaitSpinner() = default;   // (Windows' own; never shown here)

bool VkPresenter::pump() {
    android_events();
    return !quit_;
}
bool VkPresenter::pump_loading() { return pump(); }

bool VkPresenter::run_once(const std::function<void(VkCommandBuffer)>& fn) {
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = pool_;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkCommandBuffer cmd;
    if (!check(vkAllocateCommandBuffers(device_, &cai, &cmd), "vkAllocateCommandBuffers")) return false;
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
    fn(cmd);
    vkEndCommandBuffer(cmd);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    VkResult r = vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE);
    if (r == VK_SUCCESS) r = vkQueueWaitIdle(queue_);
    lost_ |= r == VK_ERROR_DEVICE_LOST;
    vkFreeCommandBuffers(device_, pool_, 1, &cmd);
    return check(r, "one-off GPU work");
}

VkShaderModule VkPresenter::shader_module(const uint32_t* code, size_t bytes) const {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes;
    ci.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    vkCreateShaderModule(device_, &ci, nullptr, &m);
    return m;
}

uint32_t VkPresenter::find_memory(uint32_t type_bits, VkMemoryPropertyFlags flags) const {
    VkPhysicalDeviceMemoryProperties props;
    vkGetPhysicalDeviceMemoryProperties(gpu_, &props);
    for (uint32_t i = 0; i < props.memoryTypeCount; i++)
        if ((type_bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & flags) == flags) return i;
    return UINT32_MAX;
}

void VkPresenter::save_pipeline_cache() {
    size_t size = 0;
    if (!pipeline_cache_ || pipeline_cache_file_.empty()) return;
    if (vkGetPipelineCacheData(device_, pipeline_cache_, &size, nullptr) != VK_SUCCESS || !size || size == pipeline_cache_saved_)
        return;
    std::vector<uint8_t> data(size);
    if (vkGetPipelineCacheData(device_, pipeline_cache_, &size, data.data()) != VK_SUCCESS) return;
    const std::string tmp = pipeline_cache_file_ + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) return;
    bool ok = fwrite(data.data(), 1, size, f) == size;
    ok = fclose(f) == 0 && ok;
    if (ok && rename(tmp.c_str(), pipeline_cache_file_.c_str()) == 0) pipeline_cache_saved_ = size;
}

bool VkPresenter::pipelines_kept(uint64_t) { return pipeline_cache_saved_ > 0; }

void VkPresenter::shutdown() {
    if (device_) {
        vkDeviceWaitIdle(device_);
        destroy_swapchain();
        save_pipeline_cache();
        vkDestroyDevice(device_, nullptr);
        device_ = VK_NULL_HANDLE;
    }
}
