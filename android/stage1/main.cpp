// Android port, stage 1: a test of the phone, not the game.
//
// It makes the same Vulkan device, features, descriptor arrays and pipelines
// as src/video/vk_presenter.cpp and src/video/r3d_renderer.cpp (their code,
// shortened: keep the two alike), runs the game's own shaders with ray
// tracing off over a made-up scene, and shows the speed and any error on the
// screen. No game code or data is in it.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "volk.h"

#include "alpha_taa.frag.h"
#include "ao.frag.h"
#include "ao_apply.frag.h"
#include "bloom.frag.h"
#include "car_probe.frag.h"
#include "compose.frag.h"
#include "compose.vert.h"
#include "r3d.frag.h"
#include "shadow.frag.h"
#include "shadow.vert.h"
#include "r3d.vert.h"

namespace {

// ---- The report: on the screen, in the system log and in a file ----------------

std::vector<std::string> g_log;
std::string g_dir;          // the app's own folder
int g_problems = 0;

void save_text(const char* name, const std::string& text) {
    if (FILE* f = fopen((g_dir + name).c_str(), "wb")) {
        fwrite(text.data(), 1, text.size(), f);
        fclose(f);
    }
}

std::string load_text(const char* name) {
    std::string s;
    if (FILE* f = fopen((g_dir + name).c_str(), "rb")) {
        char buf[4096];
        for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;) s.append(buf, n);
        fclose(f);
    }
    return s;
}

std::string joined() {
    std::string s;
    for (auto& l : g_log) s += l + "\n";
    return s;
}

std::string format_text(const char* fmt, va_list ap) {
    char buf[1024];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    return buf;
}

// Written out at once: if the driver crashes, the last line says where
void say(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    g_log.push_back(format_text(fmt, ap));
    va_end(ap);
    SDL_Log("%s", g_log.back().c_str());
    save_text("report.txt", joined());
}

void problem(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::string s = format_text(fmt, ap);
    va_end(ap);
    g_problems++;
    say("PROBLEM: %s", s.c_str());
}

// "starting" while something that may crash the driver runs, "ok" once pictures come out
void set_state(const char* state) { save_text("state.txt", state); }

const char* result_name(VkResult r) {
    switch (r) {
#define N(x) case x: return #x;
        N(VK_SUCCESS) N(VK_NOT_READY) N(VK_TIMEOUT) N(VK_INCOMPLETE) N(VK_SUBOPTIMAL_KHR)
        N(VK_ERROR_OUT_OF_HOST_MEMORY) N(VK_ERROR_OUT_OF_DEVICE_MEMORY) N(VK_ERROR_INITIALIZATION_FAILED)
        N(VK_ERROR_DEVICE_LOST) N(VK_ERROR_MEMORY_MAP_FAILED) N(VK_ERROR_LAYER_NOT_PRESENT)
        N(VK_ERROR_EXTENSION_NOT_PRESENT) N(VK_ERROR_FEATURE_NOT_PRESENT) N(VK_ERROR_INCOMPATIBLE_DRIVER)
        N(VK_ERROR_TOO_MANY_OBJECTS) N(VK_ERROR_FORMAT_NOT_SUPPORTED) N(VK_ERROR_FRAGMENTED_POOL)
        N(VK_ERROR_OUT_OF_POOL_MEMORY) N(VK_ERROR_SURFACE_LOST_KHR) N(VK_ERROR_NATIVE_WINDOW_IN_USE_KHR)
        N(VK_ERROR_OUT_OF_DATE_KHR) N(VK_ERROR_UNKNOWN)
#undef N
        default: return "another error";
    }
}

[[noreturn]] void fail(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::string s = format_text(fmt, ap);
    va_end(ap);
    throw std::runtime_error(s);
}

void need(VkResult r, const char* what) {
    if (r != VK_SUCCESS) fail("%s: %s (%d)", what, result_name(r), int(r));
}

double seconds() { return double(SDL_GetTicksNS()) * 1e-9; }

// ---- What the shaders are given (r3d_renderer.cpp, r3d_scene.h) ----------------

constexpr uint32_t SCREEN_W = 496, SCREEN_H = 384, BACK_MARGIN = 440, BACK_W = SCREEN_W + 2 * BACK_MARGIN;   // tilegen.h
constexpr uint32_t SKY_W = BACK_W, SKY_H = SCREEN_H + 2;     // TileGen::SKY_COORDS_W, _H
constexpr uint32_t CELLS_W = SCREEN_W / 8 * 4, CELLS_H = 49; // TextHD::ROW_TEXELS, ROWS
constexpr uint32_t PICTURE_SLOTS = 256;                      // Pack2D::MAX_SLOTS
constexpr uint32_t TEXTURE_SLOTS = 4096;                     // TexturePack::MAX_SLOTS
constexpr uint32_t SHADOW_SIZE = 4096;                       // the game's; a preset can ask for less
constexpr VkFormat DEPTH_STENCIL = VK_FORMAT_D32_SFLOAT_S8_UINT;
constexpr VkFormat HDR = VK_FORMAT_R16G16B16A16_SFLOAT, RGBA8 = VK_FORMAT_R8G8B8A8_UNORM, BGRA8 = VK_FORMAT_B8G8R8A8_UNORM;

struct Vertex {   // R3DVertex
    float pos[3], nrm[3], uv[2];
    uint32_t color, tex, flags;
    float shade, fog, spec;
    uint32_t replace;
    float prev[3];
};
static_assert(sizeof(Vertex) == 72, "vertex layout is shared with the shaders");

enum : uint32_t { TEXTURED = 1, ALPHA_TEST = 2, SMOOTH_UV = 48, LUMINOUS = 64, SPECULAR = 256, TEX_ALPHA = 512, WORLD = 65536, ACTOR = 262144, DUST = 8388608 };
constexpr float SHADOW_CEILING = 35.0f;   // what is higher over the eye casts no shadow

struct ViewportPush { float proj[16], sun[4], fog_color[4], params[4], quality[4]; };
static_assert(sizeof(ViewportPush) == 128, "push constant budget");

struct AtmosphereUniform {
    float axes[12], camera[4], sun[4], view[4], haze[4], range[4], backdrop[4], scroll_fog[4], scroll_rect[4], shadow_matrix[16],
        shadow[4], soft[4], mist[4], sunlight[4], spot[4], spot_color[4], spot_fog[4], gi[4], mirror[4], rt[4], dust_mv[4],
        car_probe[4], car_box[48], car_shadow[4], cam0[4], cam1[4];
};

struct ComposePush { float scale[2], offset[2], sharpen[2], window[2], layer2d[2], filter2d[2], hud[4], sky[4], effects[4], motion[4]; };
static_assert(sizeof(ComposePush) == 112, "push constant budget");

struct Buffer { VkBuffer buffer = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE; void* mapped = nullptr; size_t size = 0; };
struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE, alpha_view = VK_NULL_HANDLE, attach_view = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;   // of its layout changes
    uint32_t w = 0, h = 0;
};

// What is drawn, from the game's defaults to a light version
// output: the size of the swapchain's images, which Android enlarges to the screen; scale: of the 3D in them;
// quick: the shadow map without the lighting shader (sort_shadows)
struct Preset { const char* name; int msaa; float scale; bool ao, bloom; float aniso; uint32_t shadow; float output; bool quick; };
const Preset PRESETS[] = {
    {"67% size, OLD SHADOWS", 1, 1.0f, false, false, 1, 2048, 0.67f, false},   // "4 LIGHT" of version 2
    {"67% size, new shadows", 1, 1.0f, false, false, 1, 2048, 0.67f, true},
    {"100% size, new shadows", 1, 1.0f, false, false, 1, 2048, 1.0f, true},
    {"80% size, new shadows", 1, 1.0f, false, false, 1, 2048, 0.8f, true},
    {"50% size, new shadows", 1, 1.0f, false, false, 1, 2048, 0.5f, true},
};
// The demo takes the first of these that reached GOOD_FPS, or the last
const int BEST_FIRST[] = {2, 3, 1, 4};
constexpr double GOOD_FPS = 60;
// The parts of a frame timed on their own (Device::mark, at the end of each)
enum Stage { T_TEXT, T_SHADOWS, T_WORLD, T_AO, T_GLASS, T_BLOOM, T_EXPOSURE, T_FINAL, STAGES };
const char* const STAGE_NAMES[STAGES] = {"text", "shadows", "world", "AO", "glass", "bloom", "exposure", "final"};
constexpr int PRESET_COUNT = int(std::size(PRESETS));

// ---- The device (vk_presenter.cpp) ----------------------------------------------

struct Device {
    SDL_Window* window = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkQueue queue = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties props{};
    std::string driver;
    bool update_after_bind = false, independent_blend = false, present_wait = false;
    uint32_t timestamp_bits = 0;
    VkPipelineCache cache = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkSemaphore acquired = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkQueryPool queries = VK_NULL_HANDLE;
    bool queries_pending = false;
    double gpu_ms = -1, stage_ms[STAGES] = {};
    float output = 1;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent{};
    std::vector<VkImage> images;
    std::vector<VkImageView> views;
    std::vector<VkSemaphore> rendered;
    bool stale = false, surface_lost = false, told_swapchain = false;

    void init(SDL_Window* w);
    void mark(VkCommandBuffer c, Stage s) {
        if (queries) vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, uint32_t(s) + 1);
    }
    void choose_gpu();
    void make_device();
    bool make_surface();
    bool make_swapchain();
    void drop_swapchain();
    void run_once(const std::function<void(VkCommandBuffer)>& fn);
    bool frame(const std::function<void(VkCommandBuffer, VkImageView)>& record);
    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags flags) const;
    void shutdown();
};

void barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to, VkImageAspectFlags aspect) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {aspect, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
}

void Device::init(SDL_Window* w) {
    window = w;
    say("Step: load Vulkan");
    if (!SDL_Vulkan_LoadLibrary(nullptr)) fail("SDL_Vulkan_LoadLibrary: %s", SDL_GetError());
    volkInitializeCustom(reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr()));
    Uint32 count = 0;
    const char* const* names = SDL_Vulkan_GetInstanceExtensions(&count);
    if (!names) fail("SDL_Vulkan_GetInstanceExtensions: %s", SDL_GetError());
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "SR2 phone test";
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = count;
    ici.ppEnabledExtensionNames = names;
    need(vkCreateInstance(&ici, nullptr, &instance), "vkCreateInstance");
    volkLoadInstance(instance);
    if (!make_surface()) fail("SDL_Vulkan_CreateSurface: %s", SDL_GetError());
    choose_gpu();
    make_device();

    VkPipelineCacheCreateInfo cci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    need(vkCreatePipelineCache(dev, &cci, nullptr, &cache), "vkCreatePipelineCache");
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = family;
    need(vkCreateCommandPool(dev, &pci, nullptr, &pool), "vkCreateCommandPool");
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    need(vkAllocateCommandBuffers(dev, &cai, &cmd), "vkAllocateCommandBuffers");
    VkSemaphoreCreateInfo semi{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    need(vkCreateSemaphore(dev, &semi, nullptr, &acquired), "vkCreateSemaphore");
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    need(vkCreateFence(dev, &fi, nullptr, &fence), "vkCreateFence");
    if (timestamp_bits) {
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = STAGES + 1;
        need(vkCreateQueryPool(dev, &qi, nullptr, &queries), "vkCreateQueryPool");
    }
    say("Step: swapchain");
    for (int i = 0; i < 100 && !make_swapchain(); i++) {   // (the window may take a moment to get its size)
        SDL_PumpEvents();
        SDL_Delay(20);
    }
    if (!swapchain) fail("the window has no size to draw in");
}

bool Device::make_surface() {
    surface_lost = false;
    return SDL_Vulkan_CreateSurface(window, instance, nullptr, &surface);
}

void Device::choose_gpu() {
    say("Step: choose the GPU");
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(instance, &n, nullptr);
    std::vector<VkPhysicalDevice> gpus(n);
    vkEnumeratePhysicalDevices(instance, &n, gpus.data());
    std::string seen;
    for (auto g : gpus) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(g, &p);
        char line[400];
        snprintf(line, sizeof(line), "%s, Vulkan %u.%u.%u", p.deviceName, VK_API_VERSION_MAJOR(p.apiVersion),
                 VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion));
        seen += std::string(" [") + line + "]";
        if (gpu || p.apiVersion < VK_API_VERSION_1_3) continue;
        uint32_t qn = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(g, &qn, nullptr);
        std::vector<VkQueueFamilyProperties> qs(qn);
        vkGetPhysicalDeviceQueueFamilyProperties(g, &qn, qs.data());
        for (uint32_t q = 0; q < qn; q++) {
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(g, q, surface, &present);
            if (!(qs[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) || !present) continue;
            gpu = g;
            family = q;
            props = p;
            timestamp_bits = qs[q].timestampValidBits;
            say("GPU: %s", line);
            break;
        }
    }
    if (!gpu) fail("no GPU with Vulkan 1.3 that can draw to the window. Found:%s", seen.empty() ? " none" : seen.c_str());
}

void Device::make_device() {
    uint32_t count = 0;
    vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> avail(count);
    vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, avail.data());
    auto has = [&](const char* e) {
        return std::any_of(avail.begin(), avail.end(), [&](const VkExtensionProperties& a) { return !strcmp(a.extensionName, e); });
    };
    std::vector<const char*> ext = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};

    VkPhysicalDevicePresentWaitFeaturesKHR fwait{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};
    VkPhysicalDevicePresentIdFeaturesKHR fid{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};
    const bool ids = has(VK_KHR_PRESENT_ID_EXTENSION_NAME) && has(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
    fid.pNext = &fwait;

    VkPhysicalDeviceVulkan12Features h12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan13Features h13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceFeatures2 have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    have.pNext = &h13;
    h13.pNext = &h12;
    if (ids) h12.pNext = &fid;
    vkGetPhysicalDeviceFeatures2(gpu, &have);
    present_wait = ids && fid.presentId && fwait.presentWait;

    // What the game asks for without a way round
    struct { const char* name; VkBool32 on; } must[] = {
        {"dynamicRendering", h13.dynamicRendering},
        {"descriptorBindingPartiallyBound", h12.descriptorBindingPartiallyBound},
        {"descriptorBindingUpdateUnusedWhilePending", h12.descriptorBindingUpdateUnusedWhilePending},
        {"shaderSampledImageArrayNonUniformIndexing", h12.shaderSampledImageArrayNonUniformIndexing},
        {"runtimeDescriptorArray", h12.runtimeDescriptorArray},
        {"samplerAnisotropy", have.features.samplerAnisotropy},
    };
    std::string missing;
    for (auto& m : must) {
        say("  %-42s %s", m.name, m.on ? "yes" : "NO");
        if (!m.on) missing += std::string(missing.empty() ? "" : ", ") + m.name;
    }
    update_after_bind = h12.descriptorBindingSampledImageUpdateAfterBind;
    independent_blend = have.features.independentBlend;
    say("  optional: update-after-bind %s, independentBlend %s, present wait %s, shaderInt64 %s", update_after_bind ? "yes" : "no",
        independent_blend ? "yes" : "no", present_wait ? "yes" : "no", have.features.shaderInt64 ? "yes" : "no (not needed)");
    if (!missing.empty()) fail("this GPU driver lacks what the game needs: %s", missing.c_str());

    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    f12.descriptorBindingPartiallyBound = VK_TRUE;
    f12.descriptorBindingUpdateUnusedWhilePending = VK_TRUE;
    f12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
    f12.runtimeDescriptorArray = VK_TRUE;
    f12.descriptorBindingSampledImageUpdateAfterBind = update_after_bind;
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    f13.pNext = &f12;
    f13.dynamicRendering = VK_TRUE;
    if (present_wait) {
        ext.push_back(VK_KHR_PRESENT_ID_EXTENSION_NAME);
        ext.push_back(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
        fwait.pNext = f13.pNext;
        f13.pNext = &fid;
    }
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    features.pNext = &f13;
    features.features.samplerAnisotropy = VK_TRUE;
    features.features.independentBlend = independent_blend;
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.pNext = &features;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = uint32_t(ext.size());
    dci.ppEnabledExtensionNames = ext.data();
    say("Step: create the device");
    need(vkCreateDevice(gpu, &dci, nullptr, &dev), "vkCreateDevice");
    volkLoadDevice(dev);
    vkGetDeviceQueue(dev, family, 0, &queue);

    VkPhysicalDeviceVulkan12Properties p12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
    VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    p2.pNext = &p12;
    vkGetPhysicalDeviceProperties2(gpu, &p2);
    driver = std::string(p12.driverName) + " " + p12.driverInfo;
    say("Driver: %s", driver.c_str());
    if (!(p12.supportedDepthResolveModes & VK_RESOLVE_MODE_SAMPLE_ZERO_BIT)) problem("no sample-zero depth resolve (4x MSAA needs it)");

    // The image formats, with what each is used for
    struct { const char* name; VkFormat format; VkFormatFeatureFlags use; } formats[] = {
        {"RGBA16F", HDR, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT},
        {"RGBA8", RGBA8, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                             VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT},
        {"BGRA8", BGRA8, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT},
        {"R16_UINT", VK_FORMAT_R16_UINT, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT},
        {"R16F", VK_FORMAT_R16_SFLOAT, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
        {"D32F", VK_FORMAT_D32_SFLOAT, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
        {"D32F_S8", DEPTH_STENCIL, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                       VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT},
    };
    int good = 0;
    for (auto& f : formats) {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(gpu, f.format, &fp);
        VkFormatFeatureFlags lacks = f.use & ~fp.optimalTilingFeatures;
        if (lacks) problem("image format %s cannot do all the game asks (0x%x)", f.name, lacks);
        else good++;
    }
    say("Image formats: %d of %d fine", good, int(std::size(formats)));
}

// Differences from vk_presenter.cpp that the port needs too (stage 2):
// - preTransform IDENTITY: with the phone's own transform (currentTransform, as on
//   Windows) the program would have to turn the picture itself; here Android does it
// - VK_SUBOPTIMAL_KHR is then normal, and must not rebuild the swapchain every frame
// - the opaque composite mode is not always offered, nor BGRA
bool Device::make_swapchain() {
    VkSurfaceCapabilitiesKHR caps;
    VkResult r = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps);
    if (r == VK_ERROR_SURFACE_LOST_KHR) {
        surface_lost = true;
        return false;
    }
    need(r, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    VkExtent2D size = caps.currentExtent;
    if (size.width == UINT32_MAX) {
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(window, &w, &h);
        size = {uint32_t(w), uint32_t(h)};
    }
    if (!size.width || !size.height) return false;
    // Android takes images smaller than the screen and enlarges them; elsewhere the limits below stop it
    size.width = std::clamp(uint32_t(float(size.width) * output + 0.5f), caps.minImageExtent.width, std::max(caps.minImageExtent.width, caps.maxImageExtent.width));
    size.height = std::clamp(uint32_t(float(size.height) * output + 0.5f), caps.minImageExtent.height, std::max(caps.minImageExtent.height, caps.maxImageExtent.height));
    uint32_t fn = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &fn, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(fn);
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &fn, formats.data());
    if (formats.empty()) fail("the screen offers no image format");
    VkSurfaceFormatKHR chosen = formats[0];
    for (auto& f : formats)
        if (f.format == RGBA8 && chosen.format != BGRA8) chosen = f;
        else if (f.format == BGRA8) chosen = f;

    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = surface;
    ci.minImageCount = std::min(std::max(caps.minImageCount, 3u), caps.maxImageCount ? caps.maxImageCount : 8u);
    ci.imageFormat = chosen.format;
    ci.imageColorSpace = chosen.colorSpace;
    ci.imageExtent = size;
    ci.imageArrayLayers = 1;
    const VkImageUsageFlags wanted =
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ci.imageUsage = wanted & caps.supportedUsageFlags;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                                                                       : caps.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & ci.compositeAlpha))
        ci.compositeAlpha = VkCompositeAlphaFlagBitsKHR(caps.supportedCompositeAlpha & (~caps.supportedCompositeAlpha + 1));
    ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    ci.clipped = VK_TRUE;
    vkDeviceWaitIdle(dev);
    VkSwapchainKHR old = swapchain;
    ci.oldSwapchain = old;
    VkSwapchainKHR made = VK_NULL_HANDLE;
    r = vkCreateSwapchainKHR(dev, &ci, nullptr, &made);
    drop_swapchain();
    if (r == VK_ERROR_SURFACE_LOST_KHR || r == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR) {
        surface_lost = true;
        return false;
    }
    need(r, "vkCreateSwapchainKHR");
    swapchain = made;
    extent = size;
    format = chosen.format;
    uint32_t n = 0;
    need(vkGetSwapchainImagesKHR(dev, swapchain, &n, nullptr), "vkGetSwapchainImagesKHR");
    images.resize(n);
    need(vkGetSwapchainImagesKHR(dev, swapchain, &n, images.data()), "vkGetSwapchainImagesKHR");
    views.assign(n, VK_NULL_HANDLE);
    VkSemaphoreCreateInfo semi{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    while (rendered.size() < n) {
        VkSemaphore s = VK_NULL_HANDLE;
        need(vkCreateSemaphore(dev, &semi, nullptr, &s), "vkCreateSemaphore");
        rendered.push_back(s);
    }
    for (uint32_t i = 0; i < n; i++) {
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = images[i];
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        need(vkCreateImageView(dev, &vi, nullptr, &views[i]), "vkCreateImageView");
    }
    stale = false;
    if (!told_swapchain) {
        told_swapchain = true;
        const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
        say("Screen: %ux%u, %u images, format %d, transform %d, alpha %d, usage %s, %.0f Hz", extent.width, extent.height, n, int(format),
            int(caps.currentTransform), int(ci.compositeAlpha), ci.imageUsage == wanted ? "full" : "PARTIAL",
            mode ? double(mode->refresh_rate) : 0.0);
    }
    return true;
}

void Device::drop_swapchain() {
    for (auto v : views)
        if (v) vkDestroyImageView(dev, v, nullptr);
    views.clear();
    images.clear();
    if (swapchain) vkDestroySwapchainKHR(dev, swapchain, nullptr);
    swapchain = VK_NULL_HANDLE;
}

void Device::run_once(const std::function<void(VkCommandBuffer)>& fn) {
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkCommandBuffer c;
    need(vkAllocateCommandBuffers(dev, &cai, &c), "vkAllocateCommandBuffers");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    need(vkBeginCommandBuffer(c, &bi), "vkBeginCommandBuffer");
    fn(c);
    need(vkEndCommandBuffer(c), "vkEndCommandBuffer");
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &c;
    need(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE), "vkQueueSubmit (upload)");
    need(vkQueueWaitIdle(queue), "vkQueueWaitIdle (upload)");
    vkFreeCommandBuffers(dev, pool, 1, &c);
}

// False: nothing was drawn (the window is away or changing)
bool Device::frame(const std::function<void(VkCommandBuffer, VkImageView)>& record) {
    if (surface_lost) {   // back from another app: Android has given the window a new surface
        vkDeviceWaitIdle(dev);
        drop_swapchain();
        if (surface) vkDestroySurfaceKHR(instance, surface, nullptr);
        surface = VK_NULL_HANDLE;
        if (!make_surface()) {
            surface_lost = true;
            SDL_Delay(50);
            return false;
        }
        stale = true;
    }
    if ((stale || !swapchain) && !make_swapchain()) {
        SDL_Delay(16);
        return false;
    }
    need(vkWaitForFences(dev, 1, &fence, VK_TRUE, 5'000'000'000ull), "the GPU did not finish a frame in 5 s: vkWaitForFences");
    if (queries_pending) {
        uint64_t t[STAGES + 1] = {};
        if (vkGetQueryPoolResults(dev, queries, 0, STAGES + 1, sizeof(t), t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            uint64_t mask = timestamp_bits >= 64 ? ~0ull : (1ull << timestamp_bits) - 1;
            gpu_ms = double((t[STAGES] - t[0]) & mask) * props.limits.timestampPeriod * 1e-6;
            for (int i = 0; i < STAGES; i++) stage_ms[i] = t[i + 1] > t[i] ? double(t[i + 1] - t[i]) * props.limits.timestampPeriod * 1e-6 : 0;
        }
        queries_pending = false;
    }
    uint32_t index = 0;
    VkResult r = vkAcquireNextImageKHR(dev, swapchain, UINT64_MAX, acquired, VK_NULL_HANDLE, &index);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) return stale = true, false;
    if (r == VK_ERROR_SURFACE_LOST_KHR) return surface_lost = true, false;
    if (r != VK_SUBOPTIMAL_KHR) need(r, "vkAcquireNextImageKHR");
    vkResetFences(dev, 1, &fence);
    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    need(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
    if (queries) {
        vkCmdResetQueryPool(cmd, queries, 0, STAGES + 1);
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queries, 0);
    }
    barrier(cmd, images[index], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT);
    record(cmd, views[index]);
    barrier(cmd, images[index], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_ASPECT_COLOR_BIT);
    queries_pending = queries != VK_NULL_HANDLE;
    need(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &acquired;
    si.pWaitDstStageMask = &stage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &rendered[index];
    need(vkQueueSubmit(queue, 1, &si, fence), "vkQueueSubmit");
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &rendered[index];
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain;
    pi.pImageIndices = &index;
    r = vkQueuePresentKHR(queue, &pi);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) stale = true;
    else if (r == VK_ERROR_SURFACE_LOST_KHR) surface_lost = true;
    else if (r != VK_SUBOPTIMAL_KHR) need(r, "vkQueuePresentKHR");
    return true;
}

uint32_t Device::memory_type(uint32_t bits, VkMemoryPropertyFlags flags) const {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(gpu, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & flags) == flags) return i;
    fail("no GPU memory of the kind asked for (0x%x)", flags);
}

void Device::shutdown() {
    if (dev) {
        vkDeviceWaitIdle(dev);
        drop_swapchain();
        for (auto s : rendered) vkDestroySemaphore(dev, s, nullptr);
        if (queries) vkDestroyQueryPool(dev, queries, nullptr);
        if (acquired) vkDestroySemaphore(dev, acquired, nullptr);
        if (fence) vkDestroyFence(dev, fence, nullptr);
        if (pool) vkDestroyCommandPool(dev, pool, nullptr);
        if (cache) vkDestroyPipelineCache(dev, cache, nullptr);
        vkDestroyDevice(dev, nullptr);
    }
    if (surface) vkDestroySurfaceKHR(instance, surface, nullptr);
    if (instance) vkDestroyInstance(instance, nullptr);
    *this = Device{};
}

// ---- The renderer (r3d_renderer.cpp, ray tracing off) ----------------------------

struct PipelineDesc {
    VkShaderModule vs, fs;
    VkPipelineLayout layout;
    VkFormat color = VK_FORMAT_UNDEFINED;
    bool depth = false, depth_write = false, blend = false, vertex_input = false;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    bool glow = false, stencil = false, once = false, depth_only = false, additive = false, multiply = false;
    float ease = 0;
};

struct Renderer {
    Device* vk = nullptr;
    VkDevice dev = VK_NULL_HANDLE;
    Preset preset{};
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    uint32_t slots = 0, w = 0, h = 0;
    uint32_t opaque_count = 0, trans_count = 0;
    float proj[16]{};
    AtmosphereUniform atm{};

    Image texture_ram, back, front, text_cells, sky_coords, shadow_map, exposure, blank_color, blank_depth, car_probe;
    Image color, color_ms, depth, depth_resolved, glow, glow_ms, ao, bloom_a, bloom_b, bloom_c, diff_a, diff_b;
    std::vector<Image> pictures;
    Buffer vertices, uniform, front_staging, shadow_indices;
    uint32_t shadow_solid = 0, shadow_cut = 0, shadow_other = 0;   // corners, in this order in shadow_indices
    VkSampler nearest = VK_NULL_HANDLE, linear = VK_NULL_HANDLE, replace_sampler = VK_NULL_HANDLE, overlay_sampler = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSetLayout r3d_sl = VK_NULL_HANDLE, aux_sl = VK_NULL_HANDLE, compose_sl = VK_NULL_HANDLE, fx_sl = VK_NULL_HANDLE,
                          one_sl = VK_NULL_HANDLE, ao_sl = VK_NULL_HANDLE, alpha_sl = VK_NULL_HANDLE;
    VkDescriptorSet r3d_set, aux_set, aux_opaque, aux_shadow, aux_probe, compose_set, fx_set, fx_inner, fx_measure, ao_set, alpha_set,
        bloom_sets[4], diff_sets[2];
    VkPipelineLayout r3d_pl = VK_NULL_HANDLE, compose_pl = VK_NULL_HANDLE, bloom_pl = VK_NULL_HANDLE, ao_pl = VK_NULL_HANDLE,
                     alpha_pl = VK_NULL_HANDLE;
    VkPipeline opaque = VK_NULL_HANDLE, translucent = VK_NULL_HANDLE, trans_depth = VK_NULL_HANDLE, blob = VK_NULL_HANDLE,
               shadow = VK_NULL_HANDLE, compose = VK_NULL_HANDLE, blur = VK_NULL_HANDLE, measure = VK_NULL_HANDLE,
               compose_glow = VK_NULL_HANDLE, ao_pass = VK_NULL_HANDLE, ao_apply = VK_NULL_HANDLE, ao_apply_glow = VK_NULL_HANDLE,
               alpha_taa = VK_NULL_HANDLE, probe = VK_NULL_HANDLE, quick_solid = VK_NULL_HANDLE, quick_cut = VK_NULL_HANDLE;
    int pipelines_made = 0;

    void init(Device& d, const Preset& p);
    void make_descriptors();
    void make_pipelines();
    void make_targets();
    void set_scene(const std::vector<Vertex>& v, uint32_t opaque_n);
    void sort_shadows(const std::vector<Vertex>& v);
    void set_text(const void* bgra);
    void record(VkCommandBuffer cmd, VkImageView target);
    void shutdown();

    void make_buffer(Buffer& b, size_t size, VkBufferUsageFlags usage);
    void make_image(Image& i, uint32_t iw, uint32_t ih, VkFormat f, VkImageUsageFlags usage,
                    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT, VkSampleCountFlagBits s = VK_SAMPLE_COUNT_1_BIT, uint32_t mips = 1);
    void drop(Image& i);
    void drop(Buffer& b);
    void to(VkCommandBuffer cmd, Image& i, VkImageLayout l);
    void upload(Image& i, const void* data, size_t bytes);
    void picture(VkDescriptorSet set, uint32_t binding, uint32_t slot, VkSampler s, uint32_t size, const std::vector<uint32_t>& px);
    void put(VkDescriptorSet set, uint32_t binding, VkSampler s, VkImageView v, uint32_t slot = 0);
    VkPipeline make_pipeline(const char* name, const PipelineDesc& d);
    void screen_pass(VkCommandBuffer cmd, Image& target, VkAttachmentLoadOp load, const std::function<void()>& draw);
    void area(VkCommandBuffer cmd, uint32_t aw, uint32_t ah);
};

void Renderer::make_buffer(Buffer& b, size_t size, VkBufferUsageFlags usage) {
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size;
    bi.usage = usage;
    need(vkCreateBuffer(dev, &bi, nullptr, &b.buffer), "vkCreateBuffer");
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(dev, b.buffer, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = vk->memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    need(vkAllocateMemory(dev, &ai, nullptr, &b.memory), "vkAllocateMemory (buffer)");
    need(vkBindBufferMemory(dev, b.buffer, b.memory, 0), "vkBindBufferMemory");
    need(vkMapMemory(dev, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped), "vkMapMemory");
    b.size = size;
}

void Renderer::make_image(Image& i, uint32_t iw, uint32_t ih, VkFormat f, VkImageUsageFlags usage, VkImageAspectFlags aspect,
                          VkSampleCountFlagBits s, uint32_t mips) {
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = f;
    ii.extent = {iw, ih, 1};
    ii.mipLevels = mips;
    ii.arrayLayers = 1;
    ii.samples = s;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = usage;
    char what[96];
    snprintf(what, sizeof(what), "image %ux%u, format %d, %d samples", iw, ih, int(f), int(s));
    need(vkCreateImage(dev, &ii, nullptr, &i.image), what);
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(dev, i.image, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = vk->memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    need(vkAllocateMemory(dev, &ai, nullptr, &i.memory), what);
    need(vkBindImageMemory(dev, i.image, i.memory, 0), what);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = i.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = f;
    vi.subresourceRange = {aspect, 0, mips, 0, 1};
    need(vkCreateImageView(dev, &vi, nullptr, &i.view), what);
    i.aspect = aspect;
    i.w = iw;
    i.h = ih;
    if (f == DEPTH_STENCIL) {   // the view above reads the depth, this one draws into both
        i.aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
        vi.subresourceRange.aspectMask = i.aspect;
        need(vkCreateImageView(dev, &vi, nullptr, &i.attach_view), what);
    }
}

void Renderer::drop(Image& i) {
    for (VkImageView v : {i.view, i.alpha_view, i.attach_view})
        if (v) vkDestroyImageView(dev, v, nullptr);
    if (i.image) vkDestroyImage(dev, i.image, nullptr);
    if (i.memory) vkFreeMemory(dev, i.memory, nullptr);
    i = Image{};
}

void Renderer::drop(Buffer& b) {
    if (b.buffer) vkDestroyBuffer(dev, b.buffer, nullptr);
    if (b.memory) vkFreeMemory(dev, b.memory, nullptr);
    b = Buffer{};
}

void Renderer::to(VkCommandBuffer cmd, Image& i, VkImageLayout l) {
    if (i.layout == l) return;
    barrier(cmd, i.image, i.layout, l, i.aspect);
    i.layout = l;
}

void Renderer::upload(Image& i, const void* data, size_t bytes) {
    Buffer staging;
    make_buffer(staging, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    memcpy(staging.mapped, data, bytes);
    vk->run_once([&](VkCommandBuffer cmd) {
        to(cmd, i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy c{};
        c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        c.imageExtent = {i.w, i.h, 1};
        vkCmdCopyBufferToImage(cmd, staging.buffer, i.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        to(cmd, i, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    });
    drop(staging);
}

void Renderer::put(VkDescriptorSet set, uint32_t binding, VkSampler s, VkImageView v, uint32_t slot) {
    VkDescriptorImageInfo info{s, v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    wr.dstSet = set;
    wr.dstBinding = binding;
    wr.dstArrayElement = slot;
    wr.descriptorCount = 1;
    wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    wr.pImageInfo = &info;
    vkUpdateDescriptorSets(dev, 1, &wr, 0, nullptr);
}

// upload_slot: a picture with its mip chain into one slot of a descriptor array
void Renderer::picture(VkDescriptorSet set, uint32_t binding, uint32_t slot, VkSampler s, uint32_t size, const std::vector<uint32_t>& px) {
    uint32_t mips = 1;
    while ((size >> mips) > 0) mips++;
    Image img;
    make_image(img, size, size, RGBA8, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
               VK_IMAGE_ASPECT_COLOR_BIT, VK_SAMPLE_COUNT_1_BIT, mips);
    pictures.push_back(img);
    Buffer staging;
    make_buffer(staging, px.size() * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    memcpy(staging.mapped, px.data(), px.size() * 4);
    vk->run_once([&](VkCommandBuffer cmd) {
        auto level = [&](uint32_t l, VkImageLayout from, VkImageLayout next) {
            VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
            b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
            b.oldLayout = from;
            b.newLayout = next;
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = img.image;
            b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, l, 1, 0, 1};
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        };
        level(0, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy c{};
        c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        c.imageExtent = {size, size, 1};
        vkCmdCopyBufferToImage(cmd, staging.buffer, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        for (uint32_t l = 1; l < mips; l++) {
            level(l - 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            level(l, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkImageBlit blit{};
            blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l - 1, 0, 1};
            blit.srcOffsets[1] = {int32_t(size >> (l - 1)), int32_t(size >> (l - 1)), 1};
            blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1};
            blit.dstOffsets[1] = {int32_t(size >> l), int32_t(size >> l), 1};
            vkCmdBlitImage(cmd, img.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                           VK_FILTER_LINEAR);
            level(l - 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
        level(mips - 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    });
    drop(staging);
    put(set, binding, s, img.view, slot);
}

constexpr uint32_t PICTURES = 24;      // made-up textures, spread over the big array
uint32_t picture_slot(uint32_t i, uint32_t slots) { return 1 + i * ((slots - 2) / PICTURES); }

void Renderer::init(Device& d, const Preset& p) {
    vk = &d;
    dev = d.dev;
    preset = p;
    const auto& lim = d.props.limits;
    VkSampleCountFlags counts = lim.framebufferColorSampleCounts & lim.framebufferDepthSampleCounts & lim.framebufferStencilSampleCounts;
    for (int s = 2; s <= p.msaa; s *= 2)
        if (counts & uint32_t(s)) samples = VkSampleCountFlagBits(s);
    if (samples != p.msaa) problem("%dx MSAA is not offered, using %dx", p.msaa, int(samples));

    say("Step: images and buffers");
    const VkImageUsageFlags sampled = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    const VkImageUsageFlags target = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | sampled;
    make_image(texture_ram, 2048, 2048, VK_FORMAT_R16_UINT, sampled);
    make_image(back, BACK_W, SCREEN_H, BGRA8, sampled);
    make_image(front, SCREEN_W, SCREEN_H, BGRA8, sampled);
    make_image(text_cells, CELLS_W, CELLS_H, BGRA8, sampled);
    make_image(sky_coords, SKY_W, SKY_H, BGRA8, sampled);
    make_image(shadow_map, preset.shadow, preset.shadow, VK_FORMAT_D32_SFLOAT,
               VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    make_image(exposure, 1, 1, VK_FORMAT_R16_SFLOAT, target);
    make_image(blank_color, 1, 1, RGBA8, sampled);
    make_image(blank_depth, 1, 1, VK_FORMAT_D32_SFLOAT, sampled, VK_IMAGE_ASPECT_DEPTH_BIT);
    make_image(car_probe, 12, 1, HDR, target);
    make_buffer(vertices, 8u << 20, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    make_buffer(shadow_indices, 1u << 20, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    make_buffer(uniform, sizeof(AtmosphereUniform), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    make_buffer(front_staging, SCREEN_W * SCREEN_H * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    memset(front_staging.mapped, 0, front_staging.size);
    vk->run_once([&](VkCommandBuffer cmd) {
        to(cmd, shadow_map, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        to(cmd, blank_depth, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkClearDepthStencilValue far_away{0.0f, 0};
        VkImageSubresourceRange dr{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}, cr{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearDepthStencilImage(cmd, blank_depth.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &far_away, 1, &dr);
        to(cmd, blank_depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        VkClearColorValue zero{}, start{}, open{{1, 1, 1, 1}};
        start.float32[0] = std::log(0.17f);
        for (Image* i : {&text_cells, &sky_coords, &blank_color, &front, &exposure, &car_probe}) {
            to(cmd, *i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            vkCmdClearColorImage(cmd, i->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                 i == &exposure ? &start : i == &car_probe ? &open : &zero, 1, &cr);
            to(cmd, *i, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
    });
    // The game's texture memory, filled with gravel (5 bits a colour)
    std::vector<uint16_t> ram(2048 * 2048);
    uint32_t seed = 1;
    for (auto& t : ram) {
        seed = seed * 1664525u + 1013904223u;
        uint32_t n = (seed >> 24) & 7u;
        t = uint16_t(((17 + n) << 10) | ((14 + n) << 5) | (9 + n));
    }
    upload(texture_ram, ram.data(), ram.size() * 2);
    // The sky, in the 2D layer behind the 3D
    std::vector<uint32_t> sky(BACK_W * SCREEN_H);
    for (uint32_t y = 0; y < SCREEN_H; y++)
        for (uint32_t x = 0; x < BACK_W; x++) {
            float k = std::min(1.0f, float(y) / 200.0f);
            uint32_t r = uint32_t(60 + 130 * k), g = uint32_t(120 + 90 * k), b = uint32_t(200 + 30 * k);
            sky[y * BACK_W + x] = 0xFF000000u | r << 16 | g << 8 | b;
        }
    upload(back, sky.data(), sky.size() * 4);

    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    need(vkCreateSampler(dev, &si, nullptr, &nearest), "vkCreateSampler");
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    need(vkCreateSampler(dev, &si, nullptr, &linear), "vkCreateSampler");
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    si.anisotropyEnable = VK_TRUE;
    si.maxAnisotropy = std::min(16.0f, lim.maxSamplerAnisotropy);
    si.maxLod = VK_LOD_CLAMP_NONE;
    need(vkCreateSampler(dev, &si, nullptr, &replace_sampler), "vkCreateSampler");
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    need(vkCreateSampler(dev, &si, nullptr, &overlay_sampler), "vkCreateSampler");

    make_descriptors();
    make_targets();
    make_pipelines();
}

void Renderer::make_descriptors() {
    say("Step: descriptor arrays");
    const bool uab = vk->update_after_bind;
    VkPhysicalDeviceVulkan12Properties p12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
    VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    p2.pNext = &p12;
    vkGetPhysicalDeviceProperties2(vk->gpu, &p2);
    const auto& l = p2.properties.limits;
    uint64_t limit = uab ? std::min({p12.maxPerStageDescriptorUpdateAfterBindSamplers, p12.maxPerStageDescriptorUpdateAfterBindSampledImages,
                                     p12.maxDescriptorSetUpdateAfterBindSamplers, p12.maxDescriptorSetUpdateAfterBindSampledImages,
                                     p12.maxPerStageUpdateAfterBindResources})
                         : std::min({l.maxPerStageDescriptorSamplers, l.maxPerStageDescriptorSampledImages, l.maxDescriptorSetSamplers,
                                     l.maxDescriptorSetSampledImages, l.maxPerStageResources});
    slots = uint32_t(std::clamp<int64_t>(int64_t(limit) - 16, 2, TEXTURE_SLOTS));
    say("Texture array: %u of %u slots (GPU limit %llu, %s)", slots, TEXTURE_SLOTS, static_cast<unsigned long long>(limit),
        uab ? "update-after-bind" : "plain");
    if (slots < TEXTURE_SLOTS) problem("the texture array is smaller than the game's: HD textures would be limited");
    if (limit < PICTURE_SLOTS + 16) fail("the GPU allows %llu textures in a shader; the 2D pass needs %u", static_cast<unsigned long long>(limit), PICTURE_SLOTS + 16);
    if (slots < PICTURES + 2) fail("the GPU allows too few textures in a shader for this test");

    const VkDescriptorType tex = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, ubo = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    const VkShaderStageFlags fs = VK_SHADER_STAGE_FRAGMENT_BIT, both = fs | VK_SHADER_STAGE_VERTEX_BIT;
    const VkDescriptorBindingFlags pending = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
    const VkDescriptorBindingFlags big = pending | (uab ? VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT : 0u);
    auto layout = [&](const std::vector<VkDescriptorSetLayoutBinding>& b, std::vector<VkDescriptorBindingFlags> flags, VkDescriptorSetLayout& out) {
        VkDescriptorSetLayoutBindingFlagsCreateInfo bfi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
        bfi.bindingCount = uint32_t(flags.size());
        bfi.pBindingFlags = flags.data();
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        if (!flags.empty()) {
            li.pNext = &bfi;
            li.flags = uab ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT : 0u;
        }
        li.bindingCount = uint32_t(b.size());
        li.pBindings = b.data();
        need(vkCreateDescriptorSetLayout(dev, &li, nullptr, &out), "vkCreateDescriptorSetLayout");
    };
    layout({{0, tex, 1, both, nullptr}, {1, tex, slots, both, nullptr}, {2, ubo, 1, both, nullptr}}, {0, big, 0}, r3d_sl);
    layout({{0, tex, 1, fs, nullptr}, {1, tex, 1, fs, nullptr}, {2, tex, 1, fs, nullptr}, {3, tex, PICTURE_SLOTS, fs, nullptr},
            {4, ubo, 1, fs, nullptr}, {5, tex, 1, fs, nullptr}, {6, tex, 1, fs, nullptr}, {7, tex, 1, fs, nullptr}, {9, tex, 1, fs, nullptr}},
           {0, 0, 0, big, 0, pending, 0, 0, 0}, compose_sl);
    std::vector<VkDescriptorSetLayoutBinding> plain;
    for (uint32_t i = 0; i < 4; i++) {
        plain.push_back({i, tex, 1, fs, nullptr});
        if (i == 0) layout(plain, {}, one_sl);
        if (i == 1) layout(plain, {}, ao_sl);
        if (i == 2) layout(plain, {}, aux_sl), layout(plain, {}, alpha_sl);
        if (i == 3) layout(plain, {}, fx_sl);
    }
    VkDescriptorPoolSize ps[2] = {{tex, 50 + slots + PICTURE_SLOTS}, {ubo, 2}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 18;
    if (uab) pi.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    pi.poolSizeCount = 2;
    pi.pPoolSizes = ps;
    need(vkCreateDescriptorPool(dev, &pi, nullptr, &pool), "vkCreateDescriptorPool");
    auto set = [&](VkDescriptorSetLayout sl, VkDescriptorSet& out) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = pool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &sl;
        need(vkAllocateDescriptorSets(dev, &ai, &out), "vkAllocateDescriptorSets");
    };
    set(r3d_sl, r3d_set);
    set(compose_sl, compose_set);
    for (auto& s : bloom_sets) set(one_sl, s);
    for (auto& s : diff_sets) set(one_sl, s);
    set(ao_sl, ao_set);
    set(alpha_sl, alpha_set);
    for (auto* s : {&aux_set, &aux_opaque, &aux_shadow, &aux_probe}) set(aux_sl, *s);
    for (auto* s : {&fx_set, &fx_inner, &fx_measure}) set(fx_sl, *s);

    // Every slot of both arrays filled, as the game does at the start
    std::vector<VkDescriptorImageInfo> blank(std::max(slots, PICTURE_SLOTS), {linear, blank_color.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
    VkDescriptorBufferInfo ub{uniform.buffer, 0, sizeof(AtmosphereUniform)};
    for (int i = 0; i < 2; i++) {
        VkWriteDescriptorSet wr[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
        wr[0].dstSet = wr[1].dstSet = i ? compose_set : r3d_set;
        wr[0].dstBinding = i ? 3 : 1;
        wr[0].descriptorCount = i ? PICTURE_SLOTS : slots;
        wr[0].descriptorType = tex;
        wr[0].pImageInfo = blank.data();
        wr[1].dstBinding = i ? 4 : 2;
        wr[1].descriptorCount = 1;
        wr[1].descriptorType = ubo;
        wr[1].pBufferInfo = &ub;
        vkUpdateDescriptorSets(dev, 2, wr, 0, nullptr);
    }
    put(r3d_set, 0, nearest, texture_ram.view);
    put(compose_set, 1, nearest, front.view);
    put(compose_set, 2, nearest, back.view);
    put(compose_set, 6, nearest, text_cells.view);
    put(compose_set, 9, nearest, sky_coords.view);
    for (VkDescriptorSet s : {aux_set, aux_opaque, aux_shadow, aux_probe}) {
        put(s, 0, nearest, s == aux_shadow ? blank_depth.view : shadow_map.view);
        put(s, 1, nearest, blank_depth.view);
        put(s, 2, nearest, s == aux_probe ? blank_color.view : car_probe.view);
    }
    for (VkDescriptorSet s : {fx_set, fx_inner, fx_measure})
        for (uint32_t b = 0; b < 4; b++)
            put(s, b, b == 1 ? nearest : linear, b == 1 && s != fx_measure ? exposure.view : blank_color.view);

    // Made-up pictures far apart in the big array: neighbouring triangles use different ones
    for (uint32_t i = 0; i < PICTURES; i++) {
        const uint32_t size = 128;
        std::vector<uint32_t> px(size * size);
        const bool tree = i >= PICTURES / 2;
        for (uint32_t y = 0; y < size; y++)
            for (uint32_t x = 0; x < size; x++) {
                float u = float(x) / size - 0.5f, v = float(y) / size;
                uint32_t r, g, b, a = 255;
                if (tree) {
                    float half = v < 0.85f ? 0.08f + 0.38f * v * (0.75f + 0.25f * std::sin(v * 40.0f)) : 0.05f;
                    a = std::fabs(u) < half ? 255 : 0;
                    r = v < 0.85f ? 30 + i * 2 : 90, g = v < 0.85f ? 90 + ((x ^ y) & 15) * 4 : 60, b = 35;
                } else {
                    bool line = x % 32 < 3 || y % 32 < 3;
                    float hue = float(i) * 6.2832f / float(PICTURES / 2);
                    r = uint32_t(150 + 90 * std::sin(hue)), g = uint32_t(150 + 90 * std::sin(hue + 2.1f)), b = uint32_t(150 + 90 * std::sin(hue + 4.2f));
                    if (line) r /= 3, g /= 3, b /= 3;
                }
                px[y * size + x] = r | g << 8 | b << 16 | a << 24;
            }
        picture(r3d_set, 1, picture_slot(i, slots), replace_sampler, size, px);
    }
}

void Renderer::make_targets() {
    w = std::max(1u, uint32_t(float(vk->extent.width) * preset.scale + 0.5f));
    h = std::max(1u, uint32_t(float(vk->extent.height) * preset.scale + 0.5f));
    for (Image* i : {&color, &color_ms, &depth, &depth_resolved, &glow, &glow_ms, &ao, &bloom_a, &bloom_b, &bloom_c, &diff_a, &diff_b}) drop(*i);
    const bool msaa = samples != VK_SAMPLE_COUNT_1_BIT;
    const VkImageUsageFlags target = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    const VkImageUsageFlags ds = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    make_image(color, w, h, HDR, target);
    VkImageViewCreateInfo avi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    avi.image = color.image;
    avi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    avi.format = HDR;
    avi.components = {VK_COMPONENT_SWIZZLE_A, VK_COMPONENT_SWIZZLE_A, VK_COMPONENT_SWIZZLE_A, VK_COMPONENT_SWIZZLE_ONE};
    avi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    need(vkCreateImageView(dev, &avi, nullptr, &color.alpha_view), "vkCreateImageView (alpha)");
    make_image(glow, w, h, RGBA8, target);
    if (msaa) {
        make_image(color_ms, w, h, HDR, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT, samples);
        make_image(glow_ms, w, h, RGBA8, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT, samples);
    }
    make_image(depth, w, h, DEPTH_STENCIL, ds | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, samples);
    make_image(depth_resolved, w, h, DEPTH_STENCIL, ds | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    make_image(ao, (w + 1) / 2, (h + 1) / 2, HDR, target);
    for (Image* i : {&bloom_a, &bloom_b, &bloom_c, &diff_a, &diff_b}) make_image(*i, std::max(1u, w / 4), std::max(1u, h / 4), RGBA8, target);
    put(ao_set, 0, nearest, depth_resolved.view);
    put(ao_set, 1, nearest, ao.view);
    put(aux_set, 1, nearest, depth_resolved.view);
    put(compose_set, 0, linear, color.view);
    put(compose_set, 7, linear, color.alpha_view);
    Image* from[4] = {&glow, &bloom_a, &bloom_b, &bloom_c};
    for (int i = 0; i < 4; i++) put(bloom_sets[i], 0, linear, from[i]->view);
    put(diff_sets[0], 0, linear, diff_a.view);
    put(diff_sets[1], 0, linear, diff_b.view);
    put(fx_set, 0, linear, bloom_a.view);
    put(fx_set, 2, linear, diff_a.view);
    put(fx_set, 3, linear, bloom_c.view);
}

VkPipeline Renderer::make_pipeline(const char* name, const PipelineDesc& d) {
    say("Step: pipeline %d of 16: %s", pipelines_made + 1, name);
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, d.vs, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, d.fs, "main", nullptr};
    VkVertexInputBindingDescription binding{0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
    const VkFormat f3 = VK_FORMAT_R32G32B32_SFLOAT, u1 = VK_FORMAT_R32_UINT;
    VkVertexInputAttributeDescription attrs[9] = {
        {0, 0, f3, offsetof(Vertex, pos)}, {1, 0, f3, offsetof(Vertex, nrm)}, {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, uv)},
        {3, 0, RGBA8, offsetof(Vertex, color)}, {4, 0, u1, offsetof(Vertex, tex)}, {5, 0, u1, offsetof(Vertex, flags)},
        {6, 0, f3, offsetof(Vertex, shade)}, {7, 0, u1, offsetof(Vertex, replace)}, {8, 0, f3, offsetof(Vertex, prev)},
    };
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    if (d.vertex_input) {
        vi.vertexBindingDescriptionCount = 1;
        vi.pVertexBindingDescriptions = &binding;
        vi.vertexAttributeDescriptionCount = 9;
        vi.pVertexAttributeDescriptions = attrs;
    }
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vps.viewportCount = vps.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = d.samples;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = d.depth;
    ds.depthWriteEnable = d.depth_write;
    ds.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;   // reverse Z
    if (d.once) {
        ds.stencilTestEnable = VK_TRUE;
        ds.front.failOp = ds.front.depthFailOp = VK_STENCIL_OP_KEEP;
        ds.front.passOp = VK_STENCIL_OP_INCREMENT_AND_CLAMP;
        ds.front.compareOp = VK_COMPARE_OP_EQUAL;
        ds.front.compareMask = ds.front.writeMask = 0xFF;
        ds.back = ds.front;
    }
    VkPipelineColorBlendAttachmentState cba{};
    cba.colorWriteMask = 0xF;
    auto blend = [&](VkBlendFactor sc, VkBlendFactor dc, VkBlendFactor sa, VkBlendFactor da) {
        cba.blendEnable = VK_TRUE;
        cba.srcColorBlendFactor = sc;
        cba.dstColorBlendFactor = dc;
        cba.srcAlphaBlendFactor = sa;
        cba.dstAlphaBlendFactor = da;
    };
    const VkBlendFactor ZERO = VK_BLEND_FACTOR_ZERO, ONE = VK_BLEND_FACTOR_ONE, INV = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    if (d.blend) blend(VK_BLEND_FACTOR_SRC_ALPHA, INV, ONE, INV);
    if (d.additive) blend(ONE, ONE, ZERO, ONE);
    if (d.ease > 0) {
        blend(VK_BLEND_FACTOR_CONSTANT_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA, ZERO, ZERO);
        cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT;
    }
    if (d.multiply) {
        blend(ZERO, VK_BLEND_FACTOR_SRC_COLOR, ZERO, ZERO);
        cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
    }
    if (d.depth_only) cba.colorWriteMask = 0;
    VkPipelineColorBlendAttachmentState cbas[3] = {cba, cba, cba};
    const uint32_t attachments = d.glow ? 3 : 1;   // colour, the motion slot (empty without DLSS), glow
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = attachments;
    cb.pAttachments = cbas;
    cb.blendConstants[3] = d.ease;
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = 2;
    dy.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo rend{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    VkFormat formats[3] = {d.color, VK_FORMAT_UNDEFINED, RGBA8};
    rend.colorAttachmentCount = attachments;
    rend.pColorAttachmentFormats = formats;
    rend.depthAttachmentFormat = !d.depth ? VK_FORMAT_UNDEFINED : d.stencil ? DEPTH_STENCIL : VK_FORMAT_D32_SFLOAT;
    rend.stencilAttachmentFormat = d.depth && d.stencil ? DEPTH_STENCIL : VK_FORMAT_UNDEFINED;
    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gp.pNext = &rend;
    gp.stageCount = d.fs ? 2 : 1;
    gp.pStages = stages;
    gp.pVertexInputState = &vi;
    gp.pInputAssemblyState = &ia;
    gp.pViewportState = &vps;
    gp.pRasterizationState = &rs;
    gp.pMultisampleState = &ms;
    gp.pDepthStencilState = &ds;
    gp.pColorBlendState = &cb;
    gp.pDynamicState = &dy;
    gp.layout = d.layout;
    VkPipeline p = VK_NULL_HANDLE;
    std::string what = std::string("pipeline ") + name;
    need(vkCreateGraphicsPipelines(dev, vk->cache, 1, &gp, nullptr, &p), what.c_str());
    pipelines_made++;
    return p;
}

void Renderer::make_pipelines() {
    auto layout = [&](std::vector<VkDescriptorSetLayout> sets, VkShaderStageFlags stages, uint32_t bytes, VkPipelineLayout& out) {
        VkPushConstantRange pr{stages, 0, bytes};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = uint32_t(sets.size());
        pli.pSetLayouts = sets.data();
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &pr;
        need(vkCreatePipelineLayout(dev, &pli, nullptr, &out), "vkCreatePipelineLayout");
    };
    const VkShaderStageFlags fs = VK_SHADER_STAGE_FRAGMENT_BIT;
    layout({r3d_sl, aux_sl}, fs | VK_SHADER_STAGE_VERTEX_BIT, sizeof(ViewportPush), r3d_pl);
    layout({compose_sl, fx_sl}, fs, sizeof(ComposePush), compose_pl);
    layout({one_sl}, fs, 16, bloom_pl);
    layout({alpha_sl}, fs, 16, alpha_pl);
    layout({ao_sl}, fs, 96, ao_pl);

    std::vector<VkShaderModule> mods;
    auto load = [&](const uint32_t* spv, size_t bytes) {
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize = bytes;
        mi.pCode = spv;
        VkShaderModule m = VK_NULL_HANDLE;
        need(vkCreateShaderModule(dev, &mi, nullptr, &m), "vkCreateShaderModule");
        mods.push_back(m);
        return m;
    };
    VkShaderModule r3d_vs = load(spv_r3d_vert, sizeof(spv_r3d_vert)), r3d_fs = load(spv_r3d_frag, sizeof(spv_r3d_frag));
    VkShaderModule c_vs = load(spv_compose_vert, sizeof(spv_compose_vert)), c_fs = load(spv_compose_frag, sizeof(spv_compose_frag));
    VkShaderModule b_fs = load(spv_bloom_frag, sizeof(spv_bloom_frag)), ao_fs = load(spv_ao_frag, sizeof(spv_ao_frag));
    VkShaderModule aoa_fs = load(spv_ao_apply_frag, sizeof(spv_ao_apply_frag)), al_fs = load(spv_alpha_taa_frag, sizeof(spv_alpha_taa_frag));
    VkShaderModule s_vs = load(spv_shadow_vert, sizeof(spv_shadow_vert)), s_fs = load(spv_shadow_frag, sizeof(spv_shadow_frag));
    VkShaderModule pr_fs = load(spv_car_probe_frag, sizeof(spv_car_probe_frag));

    double t0 = seconds();
    PipelineDesc world{.vs = r3d_vs, .fs = r3d_fs, .layout = r3d_pl, .color = HDR, .depth = true, .depth_write = true, .vertex_input = true,
                       .samples = samples, .glow = true, .stencil = true};
    opaque = make_pipeline("world", world);
    PipelineDesc t = world;
    t.depth_write = false;
    t.blend = true;
    translucent = make_pipeline("see-through", t);
    t.once = true;
    blob = make_pipeline("car shadow", t);
    t = world;
    t.depth_only = true;
    trans_depth = make_pipeline("see-through depth", t);
    shadow = make_pipeline("sun shadows", {.vs = r3d_vs, .fs = r3d_fs, .layout = r3d_pl, .depth = true, .depth_write = true, .vertex_input = true});
    quick_solid = make_pipeline("quick shadows, solid", {.vs = s_vs, .fs = VK_NULL_HANDLE, .layout = r3d_pl, .depth = true, .depth_write = true, .vertex_input = true});
    quick_cut = make_pipeline("quick shadows, cut out", {.vs = s_vs, .fs = s_fs, .layout = r3d_pl, .depth = true, .depth_write = true, .vertex_input = true});
    PipelineDesc comp{.vs = c_vs, .fs = c_fs, .layout = compose_pl, .color = vk->format};
    compose = make_pipeline("final picture", comp);
    comp.color = VK_FORMAT_R16_SFLOAT;
    comp.ease = 0.05f;
    measure = make_pipeline("exposure", comp);
    comp.color = RGBA8;
    comp.ease = 0;
    comp.additive = true;
    compose_glow = make_pipeline("sky glow", comp);
    blur = make_pipeline("bloom", {.vs = c_vs, .fs = b_fs, .layout = bloom_pl, .color = RGBA8});
    ao_pass = make_pipeline("ambient occlusion", {.vs = c_vs, .fs = ao_fs, .layout = ao_pl, .color = HDR});
    PipelineDesc apply{.vs = c_vs, .fs = aoa_fs, .layout = ao_pl, .color = HDR, .samples = samples, .multiply = true};
    ao_apply = make_pipeline("occlusion on colour", apply);
    apply.color = RGBA8;
    ao_apply_glow = make_pipeline("occlusion on glow", apply);
    alpha_taa = make_pipeline("alpha smoothing", {.vs = c_vs, .fs = al_fs, .layout = alpha_pl, .color = VK_FORMAT_R8_UNORM});
    probe = make_pipeline("car light", {.vs = c_vs, .fs = pr_fs, .layout = r3d_pl, .color = HDR, .blend = true});
    for (auto m : mods) vkDestroyShaderModule(dev, m, nullptr);
    say("Pipelines: %d made in %.1f s", pipelines_made, seconds() - t0);
}

void Renderer::set_scene(const std::vector<Vertex>& v, uint32_t opaque_n) {
    size_t bytes = v.size() * sizeof(Vertex);
    if (bytes > vertices.size) fail("the test scene does not fit its buffer");
    memcpy(vertices.mapped, v.data(), bytes);
    opaque_count = opaque_n;
    trans_count = uint32_t(v.size()) - opaque_n;
    memcpy(uniform.mapped, &atm, sizeof(atm));
    if (preset.quick) sort_shadows(v);
}

// The game draws its shadow map with r3d.frag, all of its lighting included, and keeps only the depth.
// Here the triangles are sorted by what can make a hole in their shadow:
//   solid  nothing: no fragment shader at all, and the GPU can skip what is hidden
//   cut    a picture's see-through texels: shadow.frag
//   other  the rare rest (across the height limit, cut-outs of the original texture memory): as the game does
// The picture must stay the same: these are the discards of r3d.frag's shadow pass.
void Renderer::sort_shadows(const std::vector<Vertex>& v) {
    static std::vector<uint32_t> kind[3];
    for (auto& k : kind) k.clear();
    for (uint32_t i = 0; i + 2 < opaque_count; i += 3) {
        const uint32_t f = v[i].flags;
        bool high = false, faint = false;
        for (uint32_t c = i; c < i + 3; c++) {
            high |= v[c].pos[0] * atm.axes[4] + v[c].pos[1] * atm.axes[5] + v[c].pos[2] * atm.axes[6] > SHADOW_CEILING;
            faint |= (v[c].color >> 24) < 8 || ((f & TEX_ALPHA) && (v[c].color >> 24) < 255);
        }
        const bool holes = (f & TEXTURED) && (f & (ALPHA_TEST | TEX_ALPHA));
        const bool odd = high || faint || (f & DUST) || ((f & TEX_ALPHA) && (f & LUMINOUS)) || (holes && !v[i].replace);
        auto& k = kind[odd ? 2 : holes ? 1 : 0];
        k.insert(k.end(), {i, i + 1, i + 2});
    }
    if (opaque_count * sizeof(uint32_t) > shadow_indices.size) fail("the shadows do not fit their buffer");
    uint32_t* to = static_cast<uint32_t*>(static_cast<void*>(shadow_indices.mapped));
    for (auto& k : kind) to = std::copy(k.begin(), k.end(), to);
    shadow_solid = uint32_t(kind[0].size()), shadow_cut = uint32_t(kind[1].size()), shadow_other = uint32_t(kind[2].size());
}

void Renderer::set_text(const void* bgra) { memcpy(front_staging.mapped, bgra, front_staging.size); }

void Renderer::area(VkCommandBuffer cmd, uint32_t aw, uint32_t ah) {
    VkViewport v{0, 0, float(aw), float(ah), 0, 1};
    VkRect2D r{{0, 0}, {aw, ah}};
    vkCmdSetViewport(cmd, 0, 1, &v);
    vkCmdSetScissor(cmd, 0, 1, &r);
}

void Renderer::screen_pass(VkCommandBuffer cmd, Image& target, VkAttachmentLoadOp load, const std::function<void()>& draw) {
    if (load != VK_ATTACHMENT_LOAD_OP_LOAD) target.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    to(cmd, target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo at{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    at.imageView = target.view;
    at.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    at.loadOp = load;
    at.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, {target.w, target.h}};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &at;
    vkCmdBeginRendering(cmd, &ri);
    area(cmd, target.w, target.h);
    draw();
    vkCmdEndRendering(cmd);
}

void Renderer::record(VkCommandBuffer cmd, VkImageView target) {
    const VkPipelineBindPoint GFX = VK_PIPELINE_BIND_POINT_GRAPHICS;
    const VkShaderStageFlags fs = VK_SHADER_STAGE_FRAGMENT_BIT, both = fs | VK_SHADER_STAGE_VERTEX_BIT;
    const VkImageLayout READ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, DRAW = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    const VkAttachmentLoadOp LOAD = VK_ATTACHMENT_LOAD_OP_LOAD, CLEAR = VK_ATTACHMENT_LOAD_OP_CLEAR, ANY = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    const VkDeviceSize zero = 0;
    const bool msaa = samples != VK_SAMPLE_COUNT_1_BIT;
    auto sets = [&](VkPipelineLayout pl, VkDescriptorSet a, VkDescriptorSet b) {
        VkDescriptorSet s[2] = {a, b};
        vkCmdBindDescriptorSets(cmd, GFX, pl, 0, b ? 2 : 1, s, 0, nullptr);
    };

    // The text of the screen, in the 2D layer in front of the 3D
    to(cmd, front, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy c{};
    c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    c.imageExtent = {SCREEN_W, SCREEN_H, 1};
    vkCmdCopyBufferToImage(cmd, front_staging.buffer, front.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    to(cmd, front, READ);
    vk->mark(cmd, T_TEXT);

    // record_shadows: the world drawn from the sun, depth only
    shadow_map.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    to(cmd, shadow_map, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo none{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingAttachmentInfo sd{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    sd.imageView = shadow_map.view;
    sd.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    sd.loadOp = CLEAR;
    sd.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo sr{VK_STRUCTURE_TYPE_RENDERING_INFO};
    sr.renderArea = {{0, 0}, {preset.shadow, preset.shadow}};
    sr.layerCount = 1;
    sr.colorAttachmentCount = 1;
    sr.pColorAttachments = &none;
    sr.pDepthAttachment = &sd;
    vkCmdBeginRendering(cmd, &sr);
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertices.buffer, &zero);
    sets(r3d_pl, r3d_set, aux_shadow);
    vkCmdBindPipeline(cmd, GFX, shadow);
    area(cmd, preset.shadow, preset.shadow);
    ViewportPush sp{};
    memcpy(sp.proj, atm.shadow_matrix, 64);
    for (int i = 0; i < 3; i++) sp.sun[i] = atm.axes[4 + i];
    sp.fog_color[1] = SHADOW_CEILING;
    sp.fog_color[3] = -1.0f;
    sp.params[3] = sp.quality[0] = sp.quality[3] = 1.0f;
    sp.quality[1] = preset.aniso;
    vkCmdPushConstants(cmd, r3d_pl, both, 0, sizeof(sp), &sp);
    if (preset.quick) {
        vkCmdBindIndexBuffer(cmd, shadow_indices.buffer, 0, VK_INDEX_TYPE_UINT32);
        uint32_t first = 0;
        for (auto [p, n] : {std::pair{quick_solid, shadow_solid}, {quick_cut, shadow_cut}, {shadow, shadow_other}}) {
            if (n) {
                vkCmdBindPipeline(cmd, GFX, p);
                vkCmdDrawIndexed(cmd, n, 1, first, 0, 0);
            }
            first += n;
        }
    } else {
        vkCmdDraw(cmd, opaque_count, 1, 0, 0);
    }
    vkCmdEndRendering(cmd);
    to(cmd, shadow_map, READ);
    vk->mark(cmd, T_SHADOWS);

    // record_world: opaque surfaces, the occlusion, see-through ones
    for (Image* i : {&color, &color_ms, &depth, &glow, &glow_ms}) i->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    to(cmd, color, DRAW);
    to(cmd, glow, DRAW);
    if (msaa) to(cmd, color_ms, DRAW), to(cmd, glow_ms, DRAW);
    to(cmd, depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo cas[3] = {none, none, none};
    cas[0].imageView = msaa ? color_ms.view : color.view;
    cas[0].imageLayout = cas[1].imageLayout = DRAW;
    cas[0].loadOp = CLEAR;
    cas[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    if (msaa) {
        cas[0].resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
        cas[0].resolveImageView = color.view;
        cas[0].resolveImageLayout = DRAW;
    }
    cas[2] = cas[0];
    cas[2].imageView = msaa ? glow_ms.view : glow.view;
    if (msaa) cas[2].resolveImageView = glow.view;
    VkRenderingAttachmentInfo da{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    da.imageView = depth.attach_view;
    da.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    da.loadOp = CLEAR;
    da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    if (msaa) {
        depth_resolved.layout = VK_IMAGE_LAYOUT_UNDEFINED;
        to(cmd, depth_resolved, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        da.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
        da.resolveImageView = depth_resolved.attach_view;
        da.resolveImageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    }
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, {w, h}};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 3;
    ri.pColorAttachments = cas;
    ri.pDepthAttachment = ri.pStencilAttachment = &da;
    vkCmdBeginRendering(cmd, &ri);
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertices.buffer, &zero);
    sets(r3d_pl, r3d_set, aux_opaque);
    vkCmdBindPipeline(cmd, GFX, opaque);
    area(cmd, w, h);
    ViewportPush vp{};
    memcpy(vp.proj, proj, 64);
    vp.proj[1] = proj[0], vp.proj[2] = proj[5], vp.proj[4] = proj[8], vp.proj[6] = proj[9], vp.proj[3] = 1.0f;
    memcpy(vp.sun, atm.sun, 16);
    const float fog[4] = {0.72f, 0.80f, 0.88f, 1.0f};
    memcpy(vp.fog_color, fog, 16);
    vp.params[0] = 0.45f;            // ambient
    vp.params[1] = 1.0f / 160.0f;    // fog density
    vp.params[2] = -0.15f;           // fog start
    vp.params[3] = vp.quality[2] = vp.quality[3] = 1.0f;
    vp.quality[0] = float(samples);
    vp.quality[1] = preset.aniso;    // anisotropic taps: 8 is the game's default, 0 the arcade look
    vkCmdPushConstants(cmd, r3d_pl, both, 0, sizeof(vp), &vp);
    vkCmdDraw(cmd, opaque_count, 1, 0, 0);
    vkCmdEndRendering(cmd);

    vk->mark(cmd, T_WORLD);

    // record_world_depth
    if (!msaa) {
        to(cmd, depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        depth_resolved.layout = VK_IMAGE_LAYOUT_UNDEFINED;
        to(cmd, depth_resolved, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageCopy copy{};
        copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
        copy.extent = {w, h, 1};
        vkCmdCopyImage(cmd, depth.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, depth_resolved.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        to(cmd, depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    }
    to(cmd, depth_resolved, READ);
    if (preset.ao) {
        float ap[24] = {proj[0], proj[5], proj[8], proj[9], 0, 0, float(w), float(h), 3.0f, 0.85f, vp.params[1], vp.params[2],
                        0, 0.12f * float(h), 0, 0, 0, 0, 0, 0, vp.params[0], 0, 0, 0};
        auto pass = [&](VkPipeline p, Image& img, VkAttachmentLoadOp load) {
            screen_pass(cmd, img, load, [&] {
                vkCmdBindPipeline(cmd, GFX, p);
                sets(ao_pl, ao_set, VK_NULL_HANDLE);
                vkCmdPushConstants(cmd, ao_pl, fs, 0, sizeof(ap), ap);
                vkCmdDraw(cmd, 3, 1, 0, 0);
            });
        };
        pass(ao_pass, ao, ANY);
        to(cmd, ao, READ);
        pass(ao_apply, msaa ? color_ms : color, LOAD);
        pass(ao_apply_glow, msaa ? glow_ms : glow, LOAD);
    }
    vk->mark(cmd, T_AO);
    cas[0].loadOp = cas[2].loadOp = da.loadOp = LOAD;
    da.resolveMode = VK_RESOLVE_MODE_NONE;
    da.resolveImageView = VK_NULL_HANDLE;
    // The colour is drawn into again without a layout change in between: as
    // vk_image_barrier, but from and to the same layout
    for (Image* i : {msaa ? &color_ms : &color, msaa ? &glow_ms : &glow}) barrier(cmd, i->image, DRAW, DRAW, i->aspect);
    vkCmdBeginRendering(cmd, &ri);
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertices.buffer, &zero);
    sets(r3d_pl, r3d_set, aux_set);
    area(cmd, w, h);
    if (trans_count >= 12) {   // the last two quads: a car's shadow, drawn twice over itself
        const uint32_t patch = 12, glass = trans_count - patch;
        ViewportPush pd = vp;
        pd.quality[0] = -1000.0f;
        vkCmdPushConstants(cmd, r3d_pl, both, 0, sizeof(pd), &pd);
        vkCmdBindPipeline(cmd, GFX, trans_depth);
        vkCmdDraw(cmd, glass, 1, opaque_count, 0);
        vp.quality[0] = -float(samples);
        vkCmdPushConstants(cmd, r3d_pl, both, 0, sizeof(vp), &vp);
        vkCmdBindPipeline(cmd, GFX, translucent);
        vkCmdDraw(cmd, glass, 1, opaque_count, 0);
        vkCmdBindPipeline(cmd, GFX, blob);
        vkCmdDraw(cmd, patch, 1, opaque_count + glass, 0);
    }
    vkCmdEndRendering(cmd);
    to(cmd, color, READ);
    to(cmd, glow, READ);
    vk->mark(cmd, T_GLASS);

    const VkExtent2D ext = vk->extent;
    const float aspect = float(ext.width) / float(ext.height), view_w = std::max(SCREEN_H * aspect, float(SCREEN_W));
    ComposePush pc{};
    pc.scale[0] = pc.scale[1] = 1;
    pc.window[0] = float(ext.width);
    pc.window[1] = float(ext.height);
    pc.layer2d[0] = (view_w - SCREEN_W) / 2 / view_w;
    pc.layer2d[1] = SCREEN_W / view_w;
    pc.filter2d[1] = float(ext.height) / SCREEN_H;
    pc.hud[1] = 1;                          // HDR lighting
    pc.hud[3] = 1;                          // the sky goes on beside the 4:3 area
    pc.effects[0] = preset.bloom ? 1 : 0;
    pc.effects[1] = pc.effects[2] = 1;
    pc.motion[2] = aspect;
    auto composing = [&](VkPipeline p, VkDescriptorSet fx, const ComposePush& push) {
        vkCmdBindPipeline(cmd, GFX, p);
        sets(compose_pl, compose_set, fx);
        vkCmdPushConstants(cmd, compose_pl, fs, 0, sizeof(push), &push);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    };
    auto blurring = [&](VkDescriptorSet from, const Image& src, float mode, float spread) {
        float bp[4] = {1.0f / float(src.w), 1.0f / float(src.h), mode, spread};
        vkCmdBindPipeline(cmd, GFX, blur);
        sets(bloom_pl, from, VK_NULL_HANDLE);
        vkCmdPushConstants(cmd, bloom_pl, fs, 0, sizeof(bp), bp);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    };
    if (preset.bloom) {   // record_bloom, record_diffusion
        ComposePush small = pc;
        small.window[0] = float(bloom_a.w);
        small.window[1] = float(bloom_a.h);
        small.filter2d[1] = float(bloom_a.h) / SCREEN_H;
        screen_pass(cmd, bloom_a, ANY, [&] {
            blurring(bloom_sets[0], glow, 0, 1);
            ComposePush gp = small;
            gp.sky[1] = 0.6f;               // glow mode
            composing(compose_glow, fx_inner, gp);
        });
        to(cmd, bloom_a, READ);
        struct { VkDescriptorSet set; Image *from, *to; float mode, spread; } steps[4] = {{bloom_sets[1], &bloom_a, &bloom_b, 1, 2},
                                                                                          {bloom_sets[2], &bloom_b, &bloom_c, 2, 2},
                                                                                          {bloom_sets[3], &bloom_c, &bloom_b, 1, 5},
                                                                                          {bloom_sets[2], &bloom_b, &bloom_a, 2, 5}};
        for (auto& s : steps) {
            screen_pass(cmd, *s.to, ANY, [&] { blurring(s.set, *s.from, s.mode, s.spread); });
            to(cmd, *s.to, READ);
        }
        screen_pass(cmd, diff_a, CLEAR, [&] {
            ComposePush dp = small;
            dp.sky[3] = 3;                  // scene mode
            dp.effects[0] = 0;
            composing(compose_glow, fx_inner, dp);
        });
        to(cmd, diff_a, READ);
        screen_pass(cmd, diff_b, ANY, [&] { blurring(diff_sets[0], diff_a, 1, 3); });
        to(cmd, diff_b, READ);
        screen_pass(cmd, diff_a, ANY, [&] { blurring(diff_sets[1], diff_b, 2, 3); });
        to(cmd, diff_a, READ);
    } else {   // bound, though not read
        for (Image* i : {&bloom_a, &bloom_c, &diff_a}) to(cmd, *i, READ);
    }
    vk->mark(cmd, T_BLOOM);
    screen_pass(cmd, exposure, LOAD, [&] {   // record_exposure
        ComposePush ep = pc;
        ep.sky[3] = 2;                      // measure mode
        composing(measure, fx_measure, ep);
    });
    to(cmd, exposure, READ);
    vk->mark(cmd, T_EXPOSURE);

    VkRenderingAttachmentInfo ta{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};   // record_compose
    ta.imageView = target;
    ta.imageLayout = DRAW;
    ta.loadOp = ANY;
    ta.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ti{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ti.renderArea = {{0, 0}, ext};
    ti.layerCount = 1;
    ti.colorAttachmentCount = 1;
    ti.pColorAttachments = &ta;
    vkCmdBeginRendering(cmd, &ti);
    area(cmd, ext.width, ext.height);
    composing(compose, fx_set, pc);
    vkCmdEndRendering(cmd);
    vk->mark(cmd, T_FINAL);
}

void Renderer::shutdown() {
    if (!dev) return;
    vkDeviceWaitIdle(dev);
    for (Image* i : {&texture_ram, &back, &front, &text_cells, &sky_coords, &shadow_map, &exposure, &blank_color, &blank_depth, &car_probe, &color,
                     &color_ms, &depth, &depth_resolved, &glow, &glow_ms, &ao, &bloom_a, &bloom_b, &bloom_c, &diff_a, &diff_b})
        drop(*i);
    for (auto& i : pictures) drop(i);
    for (Buffer* b : {&vertices, &uniform, &front_staging, &shadow_indices}) drop(*b);
    for (VkSampler s : {nearest, linear, replace_sampler, overlay_sampler})
        if (s) vkDestroySampler(dev, s, nullptr);
    for (VkPipeline p : {opaque, translucent, trans_depth, blob, shadow, compose, blur, measure, compose_glow, ao_pass, ao_apply, ao_apply_glow,
                         alpha_taa, probe, quick_solid, quick_cut})
        if (p) vkDestroyPipeline(dev, p, nullptr);
    for (VkPipelineLayout l : {r3d_pl, compose_pl, bloom_pl, ao_pl, alpha_pl})
        if (l) vkDestroyPipelineLayout(dev, l, nullptr);
    for (VkDescriptorSetLayout l : {r3d_sl, aux_sl, compose_sl, fx_sl, one_sl, ao_sl, alpha_sl})
        if (l) vkDestroyDescriptorSetLayout(dev, l, nullptr);
    if (pool) vkDestroyDescriptorPool(dev, pool, nullptr);
    *this = Renderer{};
}

// ---- The made-up scene ------------------------------------------------------------

struct V3 { float x, y, z; };
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator*(V3 a, float k) { return {a.x * k, a.y * k, a.z * k}; }
float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
V3 unit(V3 a) { return a * (1.0f / std::sqrt(std::max(dot(a, a), 1e-12f))); }

struct Scene {
    std::vector<Vertex> out;
    uint32_t opaque = 0;
    V3 eye{}, right{}, up{}, back{};

    V3 dir(V3 d) const { return {dot(d, right), dot(d, up), dot(d, back)}; }
    void quad(V3 o, V3 u, V3 v, float ru, float rv, uint32_t color, uint32_t flags, uint32_t tex, uint32_t pic_a, uint32_t pic_b, float spec = 0) {
        const V3 n = dir(unit(cross(u, v)));
        const float at[6][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1}};
        for (int i = 0; i < 6; i++) {
            V3 p = dir(o + u * at[i][0] + v * at[i][1] - eye);
            Vertex x{};
            x.pos[0] = x.prev[0] = p.x, x.pos[1] = x.prev[1] = p.y, x.pos[2] = x.prev[2] = p.z;
            x.nrm[0] = n.x, x.nrm[1] = n.y, x.nrm[2] = n.z;
            x.uv[0] = at[i][0] * ru, x.uv[1] = (1 - at[i][1]) * rv;
            x.color = color;
            x.flags = flags;
            x.tex = tex;
            x.replace = i < 3 ? pic_a : pic_b;   // a different texture slot for each triangle
            x.fog = 1;
            x.spec = spec;
            out.push_back(x);
        }
    }
    void box(V3 centre, float half, float height, float turn, uint32_t color, uint32_t flags, uint32_t slots, uint32_t first, float spec = 0) {
        V3 a{std::cos(turn) * half, 0, std::sin(turn) * half}, b{-a.z, 0, a.x}, t{0, height, 0};
        auto pic = [&](uint32_t i) { return flags & TEXTURED ? picture_slot((first + i) % (PICTURES / 2), slots) : 0u; };
        V3 base = centre - a - b;
        quad(base + a * 2, a * -2, t, 1, 1, color, flags, 0, pic(0), pic(1), spec);
        quad(base + a * 2 + b * 2, b * -2, t, 1, 1, color, flags, 0, pic(2), pic(3), spec);
        quad(base + b * 2, a * 2, t, 1, 1, color, flags, 0, pic(4), pic(5), spec);
        quad(base, b * 2, t, 1, 1, color, flags, 0, pic(6), pic(7), spec);
        quad(base + t + b * 2, a * 2, b * -2, 1, 1, color, flags, 0, pic(8), pic(9), spec);
    }

    void build(double time, uint32_t slots) {
        out.clear();
        const float t = float(time) * 0.15f;
        eye = {std::sin(t) * 26, 7 + 2 * std::sin(t * 1.7f), std::cos(t) * 26};
        back = unit(eye - V3{0, 2.5f, 0});
        right = unit(cross({0, 1, 0}, back));
        up = cross(back, right);
        const uint32_t WHITE = 0xFFFFFFFFu;
        const uint32_t ground = 2u << 22 | 2u << 25;   // 128x128 texels at 0, 0, format 0 (5 bits a colour)
        const uint32_t solid = WORLD | TEXTURED | SMOOTH_UV;
        const int half = 32;
        for (int z = -half; z < half; z++)
            for (int x = -half; x < half; x++) {
                const float s = 5, d = std::hypot(float(x) + 0.5f, float(z) + 0.5f);
                quad({x * s, 0, (z + 1) * s}, {s, 0, 0}, {0, 0, -s}, 1, 1, d > 6 && d < 9 ? 0xFF9A9AA0u : 0xFF8CB4C8u, solid, ground, 0, 0);
            }
        for (uint32_t i = 0; i < 500; i++) {   // trees: two crossed cut-out cards each
            const float a = float(i) * 2.399963f, r = 50 + 4.6f * std::sqrt(float(i)), k = 6 + float(i * 7 % 5);
            const V3 at{std::sin(a) * r, 0, std::cos(a) * r}, u{k * 0.6f, 0, 0}, v{0, 0, k * 0.6f};
            const uint32_t p = picture_slot(PICTURES / 2 + i % (PICTURES / 2), slots);
            quad(at - u * 0.5f, u, {0, k, 0}, 1, 1, WHITE, WORLD | TEXTURED | ALPHA_TEST, 0, p, p);
            quad(at - v * 0.5f, v, {0, k, 0}, 1, 1, WHITE, WORLD | TEXTURED | ALPHA_TEST, 0, p, p);
        }
        for (uint32_t i = 0; i < 12; i++) {
            const float a = float(i) * 0.5236f;
            box({std::sin(a) * 14, 0, std::cos(a) * 14}, 1.3f, 2 + float(i % 3), a, WHITE, WORLD | TEXTURED, slots, i);
        }
        box({0, 0.4f, 0}, 2.2f, 1.6f, float(time) * 0.6f, 0xFF3030E0u, WORLD | ACTOR | SPECULAR | 2u << 10, slots, 0, 1.0f);   // shiny paint
        for (int i = 0; i < 4; i++)   // lamps that glow
            box({std::sin(i * 1.5708f + 0.8f) * 9, 3.0f + 0.5f * std::sin(float(time) * 2 + i), std::cos(i * 1.5708f + 0.8f) * 9}, 0.35f, 0.7f,
                float(time), 0xFF50C8FFu, WORLD | LUMINOUS, slots, 0);
        opaque = uint32_t(out.size());
        for (int i = 0; i < 6; i++) {   // panes of glass
            const float a = i * 1.0472f + 0.5f;
            quad({std::sin(a) * 7 - 1, 0.2f, std::cos(a) * 7}, {2, 0, 0}, {0, 3, 0}, 1, 1, 0x60FFB060u, WORLD, 0, 0, 0);
        }
        for (int i = 0; i < 2; i++) quad({-2.8f, 0.03f, 2.8f}, {5.6f, 0, 0}, {0, 0, -5.6f}, 1, 1, 0x80000000u, WORLD | LUMINOUS, 0, 0, 0);
    }

    // The projection, and what atmosphere.glsl holds in the game with the sun out
    void light(Renderer& r, double time) const {
        const float aspect = float(r.w) / float(r.h), fy = 1.5f, fx = fy / aspect;
        memset(r.proj, 0, sizeof(r.proj));
        r.proj[0] = fx;
        r.proj[5] = -fy;
        r.proj[11] = -1;
        r.proj[14] = 1e-3f;   // reverse Z, as r3d_scene.cpp
        AtmosphereUniform& u = r.atm;
        u = AtmosphereUniform{};
        const V3 axes[3] = {dir({1, 0, 0}), dir({0, 1, 0}), dir({0, 0, 1})};
        for (int i = 0; i < 3; i++) u.axes[i * 4] = axes[i].x, u.axes[i * 4 + 1] = axes[i].y, u.axes[i * 4 + 2] = axes[i].z;
        u.camera[3] = float(time);
        const V3 sun_world = unit({0.6f, 0.75f, 0.35f}), sun = dir(sun_world);
        u.sun[0] = sun.x, u.sun[1] = sun.y, u.sun[2] = sun.z, u.sun[3] = 0.9f;
        u.view[0] = fx, u.view[1] = -fy;
        u.backdrop[0] = 1.0f / float(r.w), u.backdrop[1] = 1.0f / float(r.h);
        // The shadow map: 100 units round the middle, seen from the sun
        const float range = 60, depth = 200;
        const V3 sx = unit(cross({0, 1, 0}, sun_world)), sy = cross(sun_world, sx), mid = dir(V3{0, 0, 0} - eye);
        const V3 rows[3] = {dir(sx) * (1 / range), dir(sy) * (1 / range), sun * (0.5f / depth)};
        const float offset[3] = {0, 0, 0.5f};
        for (int i = 0; i < 3; i++) {
            u.shadow_matrix[i] = rows[i].x, u.shadow_matrix[4 + i] = rows[i].y, u.shadow_matrix[8 + i] = rows[i].z;
            u.shadow_matrix[12 + i] = offset[i] - dot(rows[i], mid);
        }
        u.shadow_matrix[15] = 1;
        const float texel = 2 * range / float(r.preset.shadow);
        u.shadow[0] = 0.8f, u.shadow[1] = 1.0f / float(r.preset.shadow), u.shadow[2] = 2.5f * texel, u.shadow[3] = 1.5f * texel / depth;
        u.soft[0] = 2, u.soft[1] = 2, u.soft[2] = 1;
        u.sunlight[0] = 1.1f, u.sunlight[1] = 0.9f, u.sunlight[2] = 0.6f;
    }
};

// ---- Text --------------------------------------------------------------------------

constexpr int COLUMNS = SCREEN_W / 8 - 2;

std::vector<std::string> wrapped(const std::string& s, size_t width) {
    std::vector<std::string> lines;
    for (size_t at = 0; at < s.size() || lines.empty(); at += width) lines.push_back(s.substr(at, width));
    return lines;
}

struct Panel {   // text into the game's 2D layer (BGRA, premultiplied)
    SDL_Surface* surface = nullptr;
    SDL_Renderer* draw = nullptr;
    int row = 0;
    void init() {
        surface = SDL_CreateSurface(int(SCREEN_W), int(SCREEN_H), SDL_PIXELFORMAT_ARGB8888);
        draw = surface ? SDL_CreateSoftwareRenderer(surface) : nullptr;
        if (!draw) fail("text panel: %s", SDL_GetError());
    }
    void clear(int rows) {
        SDL_SetRenderDrawColor(draw, 0, 0, 0, 0);
        SDL_RenderClear(draw);
        SDL_SetRenderDrawBlendMode(draw, SDL_BLENDMODE_NONE);
        SDL_SetRenderDrawColor(draw, 0, 0, 0, 150);
        SDL_FRect r{8, 4, float(SCREEN_W) - 16, float(rows) * 10 + 6};
        SDL_RenderFillRect(draw, &r);
        SDL_SetRenderDrawBlendMode(draw, SDL_BLENDMODE_BLEND);
        row = 0;
    }
    void line(SDL_Color c, const char* fmt, ...) {
        va_list ap;
        va_start(ap, fmt);
        std::string s = format_text(fmt, ap);
        va_end(ap);
        if (int(s.size()) > COLUMNS - 1) s.resize(COLUMNS - 1);
        SDL_SetRenderDrawColor(draw, c.r, c.g, c.b, 255);
        SDL_RenderDebugText(draw, 12, float(8 + row++ * 10), s.c_str());
    }
    ~Panel() {
        if (draw) SDL_DestroyRenderer(draw);
        if (surface) SDL_DestroySurface(surface);
    }
};

const SDL_Color PLAIN{255, 255, 255, 255}, GREEN{120, 255, 120, 255}, YELLOW{255, 230, 90, 255}, RED{255, 110, 110, 255};

bool copy_report() {   // without the steps: they matter only after a crash, which has its own page
    std::string text = "SR2 phone test, stage 1, final demo\n";
    for (auto& l : g_log)
        if (l.compare(0, 5, "Step:") && l.compare(0, 9, "Pipelines") && l.compare(0, 9, "30 frames")) text += l + "\n";
    return SDL_SetClipboardText(text.c_str());
}

// Without Vulkan: a page of text. True: a tap in the lower half (go on), if there is somewhere to go
bool text_page(const char* title, const std::vector<std::string>& lines, const char* go_on) {
    SDL_Window* win = SDL_CreateWindow("SR2 phone test", 1280, 720, SDL_WINDOW_FULLSCREEN);
    SDL_Renderer* ren = win ? SDL_CreateRenderer(win, nullptr) : nullptr;
    if (!ren) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title, joined().c_str(), nullptr);
        if (win) SDL_DestroyWindow(win);
        return false;
    }
    bool open = true, next = false, copied = false;
    while (open) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_QUIT || (e.type == SDL_EVENT_KEY_DOWN && (e.key.key == SDLK_AC_BACK || e.key.key == SDLK_ESCAPE))) open = false;
            if (e.type == SDL_EVENT_FINGER_DOWN) {
                if (go_on && e.tfinger.y > 0.5f) next = true, open = false;
                else copied = copy_report();
            }
        }
        int pw = 0, ph = 0;
        SDL_GetRenderOutputSize(ren, &pw, &ph);
        const float scale = std::max(1.0f, float(ph) / 400.0f);
        const size_t columns = size_t(std::max(20.0f, float(pw) / scale / 8 - 8));
        const int rows = int(float(ph) / scale / 10) - 5;
        SDL_SetRenderDrawColor(ren, 20, 24, 40, 255);
        SDL_RenderClear(ren);
        SDL_SetRenderScale(ren, scale, scale);
        SDL_SetRenderDrawColor(ren, 255, 110, 110, 255);
        SDL_RenderDebugText(ren, 32, 12, title);
        std::vector<std::string> all;
        for (auto& l : lines)
            for (auto& part : wrapped(l, columns)) all.push_back(part);
        SDL_SetRenderDrawColor(ren, 255, 255, 255, 255);
        float y = 28;
        for (size_t i = all.size() > size_t(rows) ? all.size() - size_t(rows) : 0; i < all.size(); i++, y += 10) SDL_RenderDebugText(ren, 32, y, all[i].c_str());
        SDL_SetRenderDrawColor(ren, 120, 255, 120, 255);
        std::string foot = copied ? "COPIED. Now paste it to Claude." : go_on ? "Tap the TOP half: copy this text" : "Tap: copy this text";
        if (go_on) foot += std::string("     Tap the BOTTOM half: ") + go_on;
        SDL_RenderDebugText(ren, 32, float(ph) / scale - 16, foot.c_str());
        SDL_SetRenderScale(ren, 1, 1);
        SDL_RenderPresent(ren);
        SDL_Delay(30);
    }
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    return next;
}

// ---- The test ------------------------------------------------------------------------

struct Result { bool done = false; double fps = 0, worst = 0, gpu = 0, cpu = 0; };
constexpr double WARM_UP = 1.5, MEASURE = 6.0;

void run_test(Device& vk, Renderer& ren) {
    SDL_Window* win = SDL_CreateWindow("SR2 phone test", 1280, 720, SDL_WINDOW_VULKAN | SDL_WINDOW_FULLSCREEN);
    if (!win) fail("SDL_CreateWindow (Vulkan): %s", SDL_GetError());
    vk.output = PRESETS[0].output;   // the first test's picture size too
    vk.init(win);
    Panel panel;
    panel.init();
    Scene scene;
    Result results[PRESET_COUNT];
    int current = 0;
    bool automatic = true, change = false, copied = false;
    double demo_from = 0, minute_from = 0, minute_worst = 0;   // the demo: a line in the report each minute (heat slows a phone)
    int minute_frames = 0, minutes = 0;
    ren.init(vk, PRESETS[current]);
    say("Step: first frame");

    double start = seconds(), begin = start, last = start, shown = 0, fps_now = 0, copied_at = 0;
    double sum_gpu = 0, sum_cpu = 0, worst = 0, recent = start;
    double sum_stage[STAGES] = {}, old_shadows = -1, new_shadows = -1;
    int frames = 0, gpu_frames = 0, recent_frames = 0, total = 0;
    auto restart = [&] {   // the measuring, from now
        begin = last = recent = seconds();
        frames = gpu_frames = recent_frames = 0;
        sum_gpu = sum_cpu = worst = 0;
        std::fill(std::begin(sum_stage), std::end(sum_stage), 0.0);
    };
    VkExtent2D made_for = vk.extent;
    for (bool open = true; open;) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_QUIT || (e.type == SDL_EVENT_KEY_DOWN && (e.key.key == SDLK_AC_BACK || e.key.key == SDLK_ESCAPE))) open = false;
            if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) vk.stale = true;
            if (e.type == SDL_EVENT_DID_ENTER_FOREGROUND) vk.surface_lost = true, restart();
            if (e.type == SDL_EVENT_FINGER_DOWN) {
                if (automatic) continue;   // (copying opens a notice of Android's, in the middle of the test)
                if (e.tfinger.x < 0.5f) copied = copy_report(), copied_at = seconds();
                else current = (current + 1) % PRESET_COUNT, change = true, demo_from = 0;
            }
        }
        if (!open) break;
        if (change) {   // another set of effects: everything made again
            change = false;
            set_state("starting");
            say("--- %s", PRESETS[current].name);
            ren.shutdown();
            vk.output = PRESETS[current].output;
            vk.stale = !vk.make_swapchain();
            vk.gpu_ms = -1;
            vk.queries_pending = false;
            ren.init(vk, PRESETS[current]);
            made_for = vk.extent;
            total = 0;
            restart();
        }
        if (made_for.width != vk.extent.width || made_for.height != vk.extent.height) {
            vkDeviceWaitIdle(vk.dev);
            ren.make_targets();
            made_for = vk.extent;
        }

        double now = seconds();
        if (now - shown > 0.25) {
            shown = now;
            int rows = 9 + PRESET_COUNT + (g_problems ? 1 + std::min(g_problems, 4) : 0);
            if (!automatic) rows = 3 + (g_problems ? 1 + std::min(g_problems, 4) : 0);
            panel.clear(rows);
            if (automatic) {
                panel.line(YELLOW, "SR2 PHONE TEST, STAGE 1 (modified version, not the game)");
                panel.line(PLAIN, "%s  Vulkan %u.%u.%u", vk.props.deviceName, VK_API_VERSION_MAJOR(vk.props.apiVersion),
                           VK_API_VERSION_MINOR(vk.props.apiVersion), VK_API_VERSION_PATCH(vk.props.apiVersion));
                panel.line(PLAIN, "Screen %ux%u  3D %ux%u  %u triangles", vk.extent.width, vk.extent.height, ren.w, ren.h, (ren.opaque_count + ren.trans_count) / 3);
                if (vk.gpu_ms >= 0) panel.line(GREEN, "NOW  %5.1f FPS   GPU %5.1f ms", fps_now, vk.gpu_ms);
                else panel.line(GREEN, "NOW  %5.1f FPS   GPU time: not told by the driver", fps_now);
                panel.line(PLAIN, " ");
                panel.line(PLAIN, "  %-29s   FPS   GPU ms  worst ms", "");
                for (int i = 0; i < PRESET_COUNT; i++) {
                    const Result& r = results[i];
                    if (r.done) panel.line(i == current ? GREEN : PLAIN, "%c %-29s %5.1f   %5.1f   %5.1f", i == current ? '>' : ' ', PRESETS[i].name, r.fps, r.gpu, r.worst);
                    else panel.line(i == current ? GREEN : PLAIN, "%c %-29s %s", i == current ? '>' : ' ', PRESETS[i].name, i == current ? "measuring..." : "waiting");
                }
            } else {
                const int t = demo_from > 0 ? int(now - demo_from) : 0;
                panel.line(GREEN, "SR2 GRAPHICS DEMO (not the game)   %.0f FPS", fps_now);
                panel.line(PLAIN, "%s   GPU %.1f ms   %d:%02d", PRESETS[current].name, vk.gpu_ms, t / 60, t % 60);
            }
            if (g_problems) {
                panel.line(RED, "%d PROBLEM(S):", g_problems);
                int left = 4;
                for (auto& l : g_log)
                    if (!l.compare(0, 9, "PROBLEM: ") && left-- > 0) panel.line(RED, "%s", l.c_str() + 9);
            } 
            if (automatic) panel.line(PLAIN, " ");
            if (copied && now - copied_at < 4) panel.line(GREEN, "COPIED. Now paste it to Claude.");
            else if (automatic) panel.line(YELLOW, "PLEASE WAIT: test %d of %d. Do not touch yet.", current + 1, PRESET_COUNT);
            else panel.line(GREEN, "Tap LEFT: copy the report   Tap RIGHT: other size");
            SDL_RenderPresent(panel.draw);
        }

        double cpu = 0;
        bool drawn = vk.frame([&](VkCommandBuffer cmd, VkImageView view) {   // (after the GPU is done with the last frame's buffers)
            double c0 = seconds();
            scene.build(c0 - start, ren.slots);
            scene.light(ren, c0 - start);
            ren.set_scene(scene.out, scene.opaque);
            ren.set_text(panel.surface->pixels);
            ren.record(cmd, view);
            cpu = (seconds() - c0) * 1000;
        });
        if (!drawn) {
            last = seconds();
            continue;
        }
        now = seconds();
        const double ms = (now - last) * 1000;
        last = now;
        // The time starts at the first picture, and again after a pause: another app, the clipboard...
        if (++total == 1 || ms > 5000) {
            restart();
            minute_from = now, minute_frames = 0, minute_worst = 0;
            if (!automatic && demo_from == 0) demo_from = now, minutes = 0;
            continue;
        }
        if (total == 30) {
            set_state("ok");
            say("30 frames drawn");
        }
        if (++recent_frames && now - recent > 0.5) fps_now = recent_frames / (now - recent), recent = now, recent_frames = 0;
        if (now - begin > WARM_UP) {
            frames++;
            if (vk.gpu_ms >= 0) {
                gpu_frames++;
                sum_gpu += vk.gpu_ms;
                for (int i = 0; i < STAGES; i++) sum_stage[i] += vk.stage_ms[i];
            }
            sum_cpu += cpu;
            worst = std::max(worst, ms);
        }
        if (!automatic) {
            minute_frames++;
            minute_worst = std::max(minute_worst, ms);
            if (now - minute_from >= 60) {
                if (++minutes <= 30) say("DEMO %s, minute %d: %.1f FPS, GPU now %.1f ms, worst %.1f ms", PRESETS[current].name, minutes, minute_frames / (now - minute_from), vk.gpu_ms, minute_worst);
                minute_from = now, minute_frames = 0, minute_worst = 0;
            }
        }
        Result& r = results[current];
        if (!r.done && frames > 1 && now - begin > WARM_UP + MEASURE) {
            r = {true, frames / (now - begin - WARM_UP), worst, gpu_frames ? sum_gpu / gpu_frames : -1, sum_cpu / frames};
            say("RESULT %s: %.1f FPS, GPU %.1f ms, CPU %.1f ms, worst %.1f ms, picture %ux%u", PRESETS[current].name, r.fps, r.gpu, r.cpu, r.worst, ren.w, ren.h);
            std::string parts = "   ms:";
            for (int i = 0; i < STAGES && gpu_frames; i++) {
                char part[48];
                snprintf(part, sizeof(part), " %s %.1f", STAGE_NAMES[i], sum_stage[i] / gpu_frames);
                parts += part;
            }
            say("%s", parts.c_str());
            if (current < 2 && gpu_frames) (current ? new_shadows : old_shadows) = sum_stage[T_SHADOWS] / gpu_frames;
            if (automatic) {
                current = (current + 1) % PRESET_COUNT;
                change = true;
                if (results[current].done) {
                    automatic = false;
                    for (int i : BEST_FIRST) {
                        current = i;
                        if (results[i].fps >= GOOD_FPS) break;
                    }
                    say("DONE: %d problem(s). Shadows %.1f -> %.1f ms. The demo runs at: %s", g_problems, old_shadows, new_shadows, PRESETS[current].name);
                }
            }
        }
    }
}

}  // namespace

int main(int, char**) {
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        SDL_Log("SDL_Init: %s", SDL_GetError());
        return 1;
    }
    if (char* p = SDL_GetPrefPath("sr2test", "stage1")) {
        g_dir = p;
        SDL_free(p);
    }
    bool go = true;
    if (load_text("state.txt") == "starting") {   // the last run ended before it drew anything: say where
        std::string old = load_text("report.txt");
        for (size_t a = 0; a < old.size();) {
            size_t b = old.find('\n', a);
            if (b == std::string::npos) b = old.size();
            g_log.push_back(old.substr(a, b - a));
            a = b + 1;
        }
        g_log.push_back("The last run stopped at the last step above.");
        go = text_page("THE LAST RUN STOPPED HALFWAY (a crash, or it was closed)", g_log, "try again");
        g_log.clear();
        if (!go) set_state("ok");
    }
    int code = 0;
    if (go) {
        set_state("starting");
        say("SDL %d.%d.%d, %s", SDL_MAJOR_VERSION, SDL_MINOR_VERSION, SDL_MICRO_VERSION, SDL_GetPlatform());
        Device vk;
        Renderer ren;
        std::string error;
        try {
            run_test(vk, ren);
        } catch (const std::exception& e) {
            error = e.what();
        }
        set_state("ok");   // (from here on it is not a crash: the error is told)
        SDL_Window* win = vk.window;
        ren.shutdown();
        vk.shutdown();
        if (win) SDL_DestroyWindow(win);
        if (!error.empty()) {
            say("ERROR: %s", error.c_str());
            text_page("THE TEST FAILED", g_log, nullptr);
            code = 1;
        }
    }
    SDL_Quit();
    return code;
}
