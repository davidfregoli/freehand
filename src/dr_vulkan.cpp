// Vulkan 1.3, one graphics/compute queue, dynamic rendering and synchronization2.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#endif
#include "dr_backend.h"
#include <vulkan/vulkan.h>
#ifndef _WIN32
#include <SDL2/SDL_error.h>
#include <SDL2/SDL_vulkan.h>
#endif
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <new>
#include <vector>

namespace {
constexpr uint32_t Frames = 2, ShadowSize = 4096, HudW = 1280, HudH = 720;
constexpr VkFormat Hdr = VK_FORMAT_R16G16B16A16_SFLOAT, Bgra = VK_FORMAT_B8G8R8A8_UNORM;
constexpr VkFormat Depth = VK_FORMAT_D32_SFLOAT;
constexpr VkFormat PrepassFormats[] = {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R8_UNORM};
constexpr VkImageLayout Sampled = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
constexpr VkImageLayout ColorWrite = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
constexpr VkImageLayout DepthWrite = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
constexpr VkImageLayout DepthRead = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
constexpr VkImageLayout TransferSrc = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
constexpr VkImageLayout TransferDst = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;

template<class T> T info(VkStructureType type)
{
    T result{};
    result.sType = type;
    return result;
}

bool check(VkResult result, const char *call, int line)
{
    if (result == VK_SUCCESS) return true;
    std::fprintf(stderr, "Vulkan line %d: %s failed (%d)\n", line, call, int(result));
    return false;
}
#define VK_OK(call) check((call), #call, __LINE__)
#define VK_TRY(call) do { if (!VK_OK(call)) return false; } while (0)

struct Buffer {
    VkBuffer handle;
    VkDeviceMemory memory;
    VkDeviceSize size;
    uint8_t *mapped;
    bool coherent;
};

struct Mesh {
    Buffer data;
    VkDeviceSize indices;
    Mesh *next;
};

struct Image {
    VkImage handle;
    VkDeviceMemory memory;
    VkImageView view;
    VkFormat format;
    VkExtent2D size;
    VkImageSubresourceRange range;
    VkImageLayout layout;
};

struct Targets {
    Image mirror, mirrorDepth, depth, linearDepth, velocity, reactive;
    Image hdr, prepared, output;
    dr_surface config;
};

enum Set { ReflectionSet, WorldSet, PrepareSet, FinishSet, Sets };

struct Frame {
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkFence fence;
    VkSemaphore acquired;
    VkQueryPool timestamps;
    double *gpuMs;
    Buffer upload;
    VkDescriptorSet set[Sets];
    Mesh *retired;
    bool pending;
};

struct PresentImage {
    VkImage image;
    // A graphics fence doesn't guarantee that presentation consumed its wait.
    // Reacquiring this image does, so each image owns a semaphore.
    VkSemaphore ready;
};

struct Renderer {
    void *window;
    bool vsync, rebuild, surfaceLost;
    VkInstance instance;
    VkSurfaceKHR surface;
    VkPhysicalDevice gpu;
    VkPhysicalDeviceMemoryProperties memory;
    VkPhysicalDeviceProperties props;
    VkDevice device;
    uint32_t family, presentFamily, timestampBits;
    VkQueue queue, presentQueue;
    VkSwapchainKHR chain;
    VkFormat chainFormat;
    VkExtent2D extent;
    Image presentConversion;
    std::vector<PresentImage> images;
    VkDescriptorSetLayout setLayout;
    VkPipelineLayout layout;
    VkDescriptorPool descriptors;
    VkSampler compare, linear;
    VkPipeline pipeline[DrPassCount][2];
    VkPipeline handheld[DrPassCount][2];
    VkShaderModule shader[DrProgramCount];
    VkCommandPool transferPool;
    VkCommandBuffer transfer;
    Frame frames[Frames];
    uint32_t current;
    Image shadow, dummy, hud, gi;
    Targets targets;
    Buffer readback;
    Mesh *meshes;
};
Renderer g{};

bool createSurface()
{
#ifdef _WIN32
    auto surface = info<VkWin32SurfaceCreateInfoKHR>(VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR);
    surface.hwnd = static_cast<HWND>(g.window);
    surface.hinstance = GetModuleHandleW(nullptr);
    VK_TRY(vkCreateWin32SurfaceKHR(g.instance, &surface, nullptr, &g.surface));
#else
    if (!SDL_Vulkan_CreateSurface(static_cast<SDL_Window *>(g.window), g.instance, &g.surface)) {
        std::fprintf(stderr, "SDL_Vulkan_CreateSurface: %s\n", SDL_GetError());
        return false;
    }
#endif
    return true;
}

bool createInstance()
{
    std::vector<const char *> extensions;
    if (g.window) {
#ifdef _WIN32
        extensions = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
#else
        auto window = static_cast<SDL_Window *>(g.window);
        unsigned count = 0;
        if (!SDL_Vulkan_GetInstanceExtensions(window, &count, nullptr)) return false;
        extensions.resize(count);
        if (!SDL_Vulkan_GetInstanceExtensions(window, &count, extensions.data())) return false;
#endif
    }
    auto app = info<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
    app.pApplicationName = "Freehand";
    app.apiVersion = VK_API_VERSION_1_3;
    auto instance = info<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
    instance.pApplicationInfo = &app;
    instance.enabledExtensionCount = uint32_t(extensions.size());
    instance.ppEnabledExtensionNames = extensions.data();
    VK_TRY(vkCreateInstance(&instance, nullptr, &g.instance));
    return !g.window || createSurface();
}

bool hasExtension(VkPhysicalDevice gpu, const char *name)
{
    uint32_t count = 0;
    VK_TRY(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, nullptr));
    std::vector<VkExtensionProperties> extensions(count);
    VK_TRY(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, extensions.data()));
    for (const auto &ext : extensions)
        if (!std::strcmp(ext.extensionName, name)) return true;
    return false;
}

bool createDevice()
{
    uint32_t count = 0;
    VK_TRY(vkEnumeratePhysicalDevices(g.instance, &count, nullptr));
    std::vector<VkPhysicalDevice> devices(count);
    VK_TRY(vkEnumeratePhysicalDevices(g.instance, &count, devices.data()));
    int best = 0;
    for (auto gpu : devices) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(gpu, &props);
        if (props.apiVersion < VK_API_VERSION_1_3 || (g.surface && !hasExtension(gpu,VK_KHR_SWAPCHAIN_EXTENSION_NAME))) continue;
        auto v13 = info<VkPhysicalDeviceVulkan13Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
        auto features = info<VkPhysicalDeviceFeatures2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
        features.pNext = &v13;
        vkGetPhysicalDeviceFeatures2(gpu, &features);
        if (!v13.dynamicRendering || !v13.synchronization2 || !v13.shaderDemoteToHelperInvocation ||
            !v13.maintenance4 || !features.features.shaderClipDistance ||
            !features.features.shaderStorageImageExtendedFormats) continue;
        uint32_t n = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &n, nullptr);
        std::vector<VkQueueFamilyProperties> families(n);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &n, families.data());
        uint32_t graphics = n, present = n;
        for (uint32_t i = 0; i < n; ++i) {
            VkBool32 supported = VK_TRUE;
            if (g.surface && vkGetPhysicalDeviceSurfaceSupportKHR(gpu, i, g.surface, &supported) != VK_SUCCESS)
                continue;
            if (supported) present = i;
            constexpr VkQueueFlags required = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
            if ((families[i].queueFlags & required) != required) continue;
            graphics = i;
            if (supported) break;
        }
        if (graphics == n || present == n) continue;
        int score = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 30 :
                    props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 20 : 10;
        if (graphics == present) ++score;
        if (families[graphics].timestampValidBits) ++score;
        if (score <= best) continue;
        best = score;
        g.props = props;
        g.gpu = gpu;
        g.family = graphics;
        g.presentFamily = present;
        g.timestampBits = families[graphics].timestampValidBits;
    }
    if (!g.gpu) {
        std::fprintf(stderr, "No compatible Vulkan 1.3 graphics/compute device\n");
        return false;
    }
    vkGetPhysicalDeviceMemoryProperties(g.gpu, &g.memory);
    float priority = 1.f;
    auto q = info<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
    q.queueCount = 1;
    q.pQueuePriorities = &priority;
    VkDeviceQueueCreateInfo queues[] = {q, q};
    queues[0].queueFamilyIndex = g.family;
    queues[1].queueFamilyIndex = g.presentFamily;
    auto v13 = info<VkPhysicalDeviceVulkan13Features>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
    v13.dynamicRendering = v13.synchronization2 = VK_TRUE;
    // DXC SPIR-V 1.6 uses DemoteToHelperInvocation for discard. Compute
    // modules can use LocalSizeId, which requires maintenance4.
    v13.shaderDemoteToHelperInvocation = v13.maintenance4 = VK_TRUE;
    VkPhysicalDeviceFeatures enabled{};
    enabled.shaderClipDistance = enabled.shaderStorageImageExtendedFormats = VK_TRUE;
    VkPhysicalDeviceFeatures available{};
    vkGetPhysicalDeviceFeatures(g.gpu, &available);
    enabled.shaderStorageImageWriteWithoutFormat = available.shaderStorageImageWriteWithoutFormat;
    enabled.shaderStorageImageReadWithoutFormat = available.shaderStorageImageReadWithoutFormat;
    enabled.shaderImageGatherExtended = available.shaderImageGatherExtended;
    std::vector<const char *> extensions;
    if (g.surface) extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    auto device = info<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
    device.pNext = &v13;
    device.pEnabledFeatures = &enabled;
    device.queueCreateInfoCount = g.family == g.presentFamily ? 1 : 2;
    device.pQueueCreateInfos = queues;
    device.enabledExtensionCount = uint32_t(extensions.size());
    device.ppEnabledExtensionNames = extensions.data();
    VK_TRY(vkCreateDevice(g.gpu, &device, nullptr, &g.device));
    vkGetDeviceQueue(g.device, g.family, 0, &g.queue);
    vkGetDeviceQueue(g.device, g.presentFamily, 0, &g.presentQueue);
    std::fprintf(stderr, "Vulkan 1.3: %s\n", g.props.deviceName);
    return true;
}

bool allocate(const VkMemoryRequirements &req, VkMemoryPropertyFlags required,
              VkMemoryPropertyFlags preferred, VkDeviceMemory &memory, bool *coherent = nullptr)
{
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < g.memory.memoryTypeCount; ++i) {
        auto flags = g.memory.memoryTypes[i].propertyFlags;
        if (!(req.memoryTypeBits & (1u << i)) || (flags & required) != required) continue;
        if (type == UINT32_MAX) type = i;
        if ((flags & preferred) == preferred) { type = i; break; }
    }
    if (type == UINT32_MAX) return false;
    if (coherent)
        *coherent = (g.memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    auto alloc = info<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = type;
    VK_TRY(vkAllocateMemory(g.device, &alloc, nullptr, &memory));
    return true;
}

void release(Buffer &b)
{
    if (b.mapped) vkUnmapMemory(g.device, b.memory);
    vkDestroyBuffer(g.device, b.handle, nullptr);
    vkFreeMemory(g.device, b.memory, nullptr);
    b = {};
}

bool createBuffer(Buffer &b, VkDeviceSize bytes, VkBufferUsageFlags usage, bool host)
{
    auto desc = info<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    desc.size = bytes;
    desc.usage = usage;
    VK_TRY(vkCreateBuffer(g.device, &desc, nullptr, &b.handle));
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(g.device, b.handle, &req);
    auto required = host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    auto preferred = usage == VK_BUFFER_USAGE_TRANSFER_DST_BIT ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT :
                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (!allocate(req, required, host ? preferred : required, b.memory, &b.coherent)) return false;
    VK_TRY(vkBindBufferMemory(g.device, b.handle, b.memory, 0));
    if (host) {
        void *ptr = nullptr;
        VK_TRY(vkMapMemory(g.device, b.memory, 0, VK_WHOLE_SIZE, 0, &ptr));
        b.mapped = static_cast<uint8_t *>(ptr);
    }
    b.size = bytes;
    return true;
}

bool syncHost(const Buffer &b, bool read = false)
{
    if (b.coherent) return true;
    auto range = info<VkMappedMemoryRange>(VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE);
    range.memory = b.memory;
    range.size = VK_WHOLE_SIZE;
    if (read) return VK_OK(vkInvalidateMappedMemoryRanges(g.device, 1, &range));
    return VK_OK(vkFlushMappedMemoryRanges(g.device, 1, &range));
}

void release(Image &im)
{
    vkDestroyImageView(g.device, im.view, nullptr);
    vkDestroyImage(g.device, im.handle, nullptr);
    vkFreeMemory(g.device, im.memory, nullptr);
    im = {};
}

bool createImage(Image &im, VkExtent2D size, VkFormat format, VkImageUsageFlags usage,
                 uint32_t layers = 1, bool array = false)
{
    im.size = size;
    im.format = format;
    im.range = {VkImageAspectFlags(format == Depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, 1, 0, layers};
    auto image = info<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = format;
    image.extent = {size.width, size.height, 1};
    image.mipLevels = 1;
    image.arrayLayers = layers;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.usage = usage;
    VK_TRY(vkCreateImage(g.device, &image, nullptr, &im.handle));
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(g.device, im.handle, &req);
    if (!allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, im.memory)) return false;
    VK_TRY(vkBindImageMemory(g.device, im.handle, im.memory, 0));
    auto view = info<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    view.image = im.handle;
    view.viewType = array ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange = im.range;
    VK_TRY(vkCreateImageView(g.device, &view, nullptr, &im.view));
    return true;
}

struct Access {
    VkPipelineStageFlags2 stages;
    VkAccessFlags2 access;
};

Access accessFor(VkImageLayout layout)
{
    constexpr auto tests = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    switch (layout) {
    case ColorWrite: return {VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                            VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT};
    case DepthWrite: return {tests, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                    VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT};
    case DepthRead: return {tests | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                            VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT};
    case Sampled: return {VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                          VK_ACCESS_2_SHADER_SAMPLED_READ_BIT};
    case VK_IMAGE_LAYOUT_GENERAL: return {VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                          VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT};
    case TransferSrc: return {VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT};
    case TransferDst: return {VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT};
    default: return {};
    }
}

// Images remain on one queue across submissions. Include same-layout barriers
// when reusing an attachment (e.g. reflection depth on consecutive frames).
void transition(VkCommandBuffer cmd, Image &im, VkImageLayout layout)
{
    Access before = accessFor(im.layout), after = accessFor(layout);
    // Chain the acquire semaphore's transfer-stage wait into the first
    // layout transition, even though we discard the previous contents.
    if (im.layout == VK_IMAGE_LAYOUT_UNDEFINED && layout == TransferDst)
        before.stages = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    auto barrier = info<VkImageMemoryBarrier2>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
    barrier.srcStageMask = before.stages;
    barrier.srcAccessMask = before.access;
    barrier.dstStageMask = after.stages;
    barrier.dstAccessMask = after.access;
    barrier.oldLayout = im.layout;
    barrier.newLayout = layout;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = im.handle;
    barrier.subresourceRange = im.range;
    auto dependency = info<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(cmd, &dependency);
    im.layout = layout;
}

bool createCommands(VkCommandPool &pool, VkCommandBuffer &cmd)
{
    auto desc = info<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    desc.queueFamilyIndex = g.family;
    desc.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    VK_TRY(vkCreateCommandPool(g.device, &desc, nullptr, &pool));
    auto allocateCmd = info<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    allocateCmd.commandPool = pool;
    allocateCmd.commandBufferCount = 1;
    allocateCmd.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    VK_TRY(vkAllocateCommandBuffers(g.device, &allocateCmd, &cmd));
    return true;
}

bool begin(VkCommandPool pool, VkCommandBuffer cmd)
{
    VK_TRY(vkResetCommandPool(g.device, pool, 0));
    auto start = info<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    start.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_TRY(vkBeginCommandBuffer(cmd, &start));
    return true;
}

// Blocking uploads are limited to setup and scene changes.
bool submitUpload()
{
    VK_TRY(vkEndCommandBuffer(g.transfer));
    auto submit = info<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &g.transfer;
    VK_TRY(vkQueueSubmit(g.queue, 1, &submit, VK_NULL_HANDLE));
    VK_TRY(vkQueueWaitIdle(g.queue));
    return true;
}

void copyPixels(VkCommandBuffer cmd, const Buffer &buffer, VkDeviceSize offset, Image &im,
                VkRect2D rect = {})
{
    transition(cmd, im, TransferDst);
    VkBufferImageCopy copy{};
    copy.bufferOffset = offset;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, im.range.layerCount};
    copy.imageOffset = {rect.offset.x, rect.offset.y, 0};
    copy.imageExtent = rect.extent.width ? VkExtent3D{rect.extent.width, rect.extent.height, 1}
                                         : VkExtent3D{im.size.width, im.size.height, 1};
    vkCmdCopyBufferToImage(cmd, buffer.handle, im.handle, TransferDst, 1, &copy);
    transition(cmd, im, Sampled);
}

bool staticImages()
{
    constexpr auto texture = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (!createImage(g.shadow, {ShadowSize, ShadowSize}, Depth,
                     VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT) ||
        !createImage(g.hud, {HudW, HudH}, Bgra, texture) ||
        !createImage(g.dummy, {1, 1}, Hdr, texture) ||
        !createImage(g.gi, {1, 1}, VK_FORMAT_R8G8B8A8_UNORM, texture, 5, true) ||
        !begin(g.transferPool, g.transfer)) return false;
    VkClearColorValue clear{};
    for (Image *im : {&g.hud, &g.dummy, &g.gi}) {
        transition(g.transfer, *im, TransferDst);
        vkCmdClearColorImage(g.transfer, im->handle, TransferDst, &clear, 1, &im->range);
        transition(g.transfer, *im, Sampled);
    }
    return submitUpload();
}

int uploadGi(const void *pixels, uint32_t width, uint32_t height, uint32_t layers)
{
    if (!pixels || !width || !height || !layers || width > g.props.limits.maxImageDimension2D ||
        height > g.props.limits.maxImageDimension2D || layers > g.props.limits.maxImageArrayLayers) return 0;
    Image replacement{};
    Buffer staging{};
    VkDeviceSize bytes = VkDeviceSize(width) * height * layers * 4;
    bool ok = createImage(replacement, {width, height}, VK_FORMAT_R8G8B8A8_UNORM,
                          VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, layers, true) &&
              createBuffer(staging, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true);
    if (ok) {
        std::memcpy(staging.mapped, pixels, size_t(bytes));
        ok = syncHost(staging) && begin(g.transferPool, g.transfer);
    }
    if (ok) {
        copyPixels(g.transfer, staging, 0, replacement);
        ok = submitUpload();
    }
    if (ok) std::swap(replacement, g.gi);
    release(replacement);
    release(staging);
    return ok;
}

void *uploadMesh(const void *vertices, uint32_t vertexCount, const uint32_t *indices, uint32_t indexCount)
{
    if (!vertices || !indices || !vertexCount || !indexCount) return nullptr;
    auto mesh = new (std::nothrow) Mesh{};
    if (!mesh) return nullptr;
    mesh->indices = VkDeviceSize(vertexCount) * 48;
    VkDeviceSize indexBytes = VkDeviceSize(indexCount) * sizeof(uint32_t);
    VkDeviceSize total = mesh->indices + indexBytes;
    Buffer staging{};
    bool ok = createBuffer(mesh->data, total, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                           VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false) &&
              createBuffer(staging, total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true);
    if (ok) {
        std::memcpy(staging.mapped, vertices, size_t(mesh->indices));
        std::memcpy(staging.mapped + mesh->indices, indices, size_t(indexBytes));
        ok = syncHost(staging) && begin(g.transferPool, g.transfer);
    }
    if (ok) {
        VkBufferCopy copy{0, 0, total};
        vkCmdCopyBuffer(g.transfer, staging.handle, mesh->data.handle, 1, &copy);
        auto barrier = info<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_INDEX_READ_BIT;
        auto dependency = info<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
        dependency.memoryBarrierCount = 1;
        dependency.pMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(g.transfer, &dependency);
        ok = submitUpload();
    }
    release(staging);
    if (!ok) {
        release(mesh->data);
        delete mesh;
        return nullptr;
    }
    mesh->next = g.meshes;
    g.meshes = mesh;
    return mesh;
}

void destroyMeshes(Mesh *&list)
{
    while (list) {
        auto mesh = list;
        list = mesh->next;
        release(mesh->data);
        delete mesh;
    }
}

void freeMesh(void *handle)
{
    if (!handle) return;
    auto mesh = static_cast<Mesh *>(handle);
    Mesh **link = &g.meshes;
    while (*link && *link != mesh) link = &(*link)->next;
    if (!*link) return;
    *link = mesh->next;
    Frame &last = g.frames[(g.current + Frames - 1) % Frames];
    mesh->next = last.retired;
    last.retired = mesh;
    if (!last.pending) destroyMeshes(last.retired);
}

bool complete(Frame &f)
{
    if (!f.pending) return true;
    VK_TRY(vkWaitForFences(g.device, 1, &f.fence, VK_TRUE, UINT64_MAX));
    f.pending = false;
    destroyMeshes(f.retired);
    if (f.gpuMs) {
        double *result = f.gpuMs;
        f.gpuMs = nullptr;
        uint64_t ticks[2]{};
        VK_TRY(vkGetQueryPoolResults(g.device, f.timestamps, 0, 2, sizeof(ticks), ticks, sizeof(uint64_t),
                                     VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
        uint64_t mask = UINT64_MAX >> (64 - g.timestampBits);
        *result = double((ticks[1] - ticks[0]) & mask) * g.props.limits.timestampPeriod / 1000000.0;
    }
    return true;
}

int drain()
{
    if (!g.device) return 1;
    bool ok = VK_OK(vkDeviceWaitIdle(g.device));
    for (auto &frame : g.frames) {
        if (ok && !complete(frame)) ok = false;
        frame.gpuMs = nullptr;
    }
    return ok;
}

bool createBindings()
{
    auto sampler = info<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
    sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    VK_TRY(vkCreateSampler(g.device, &sampler, nullptr, &g.linear));
    sampler.compareEnable = VK_TRUE;
    VK_TRY(vkCreateSampler(g.device, &sampler, nullptr, &g.compare));

    VkDescriptorSetLayoutBinding bindings[11]{};
    for (uint32_t i = 0; i < 11; ++i) {
        auto &b = bindings[i];
        b.binding = i;
        b.descriptorCount = 1;
        b.descriptorType = !i ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC :
                           i < 3 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER :
                           i < 9 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLER;
        b.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        if (i < 3) b.stageFlags |= VK_SHADER_STAGE_VERTEX_BIT;
    }
    bindings[9].pImmutableSamplers = &g.compare;
    bindings[10].pImmutableSamplers = &g.linear;
    auto layout = info<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    layout.bindingCount = 11;
    layout.pBindings = bindings;
    VK_TRY(vkCreateDescriptorSetLayout(g.device, &layout, nullptr, &g.setLayout));
    auto pipeline = info<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    pipeline.setLayoutCount = 1;
    pipeline.pSetLayouts = &g.setLayout;
    VK_TRY(vkCreatePipelineLayout(g.device, &pipeline, nullptr, &g.layout));

    constexpr uint32_t count = Frames * Sets;
    VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, count},
                                    {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, count * 2},
                                    {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, count * 6},
                                    {VK_DESCRIPTOR_TYPE_SAMPLER, count * 2}};
    auto pool = info<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    pool.maxSets = count;
    pool.poolSizeCount = 4;
    pool.pPoolSizes = sizes;
    VK_TRY(vkCreateDescriptorPool(g.device, &pool, nullptr, &g.descriptors));
    VkDescriptorSetLayout layouts[Sets];
    for (auto &item : layouts) item = g.setLayout;
    auto sets = info<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    sets.descriptorPool = g.descriptors;
    sets.descriptorSetCount = Sets;
    sets.pSetLayouts = layouts;
    auto fence = info<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
    auto semaphore = info<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
    auto query = info<VkQueryPoolCreateInfo>(VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);
    query.queryType = VK_QUERY_TYPE_TIMESTAMP;
    query.queryCount = 2;
    for (auto &f : g.frames) {
        if (!createCommands(f.pool, f.cmd)) return false;
        VK_TRY(vkAllocateDescriptorSets(g.device, &sets, f.set));
        VK_TRY(vkCreateFence(g.device, &fence, nullptr, &f.fence));
        if (g.window) VK_TRY(vkCreateSemaphore(g.device, &semaphore, nullptr, &f.acquired));
        if (g.timestampBits) VK_TRY(vkCreateQueryPool(g.device, &query, nullptr, &f.timestamps));
    }
    return true;
}

constexpr const char *Entry[] = {
    "ShadowVS", "PropLightVS", "WorldVS", "PropVS", "HudVS",
    "WorldPS", "DepthPS", "ParticlePS", "PreparePS", "FinishPS", "HudPS"
};

bool createPipeline(uint32_t pass, bool props, bool deck = false)
{
    constexpr dr_program ps[] = {DrProgramCount, DrWorldPS, DrDepthPS, DrWorldPS, DrWorldPS,
                                  DrParticlePS, DrPreparePS, DrFinishPS, DrHudPS};
    bool fullscreen = pass >= DrPrepare;
    dr_program vs = fullscreen ? DrHudVS : pass == DrShadow ? (props ? DrPropLightVS : DrShadowVS) :
                                                               (props ? DrPropVS : DrWorldVS);
    auto stage = info<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    VkPipelineShaderStageCreateInfo shaders[] = {stage, stage};
    shaders[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    shaders[0].module = g.shader[vs];
    shaders[0].pName = Entry[vs];
    if (pass != DrShadow) {
        shaders[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        shaders[1].module = g.shader[ps[pass]];
        shaders[1].pName = Entry[ps[pass]];
        // Optional specialization constant for custom handheld shaders.
        static const VkSpecializationMapEntry entry{0, 0, sizeof(VkBool32)};
        static const VkBool32 preset = VK_TRUE;
        static const VkSpecializationInfo spec{1, &entry, sizeof(preset), &preset};
        if (deck) {
            shaders[0].pSpecializationInfo = &spec;
            shaders[1].pSpecializationInfo = &spec;
        }
    }
    VkVertexInputBindingDescription bindings[] = {{0, 48, VK_VERTEX_INPUT_RATE_VERTEX},
                                                   {1, 32, VK_VERTEX_INPUT_RATE_INSTANCE}};
    VkVertexInputAttributeDescription attributes[] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0}, {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12},
        {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 24}, {3, 0, VK_FORMAT_R32G32_SFLOAT, 40},
        {4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0}, {5, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 16}
    };
    auto vertex = info<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
    vertex.vertexBindingDescriptionCount = fullscreen ? 0 : props ? 2 : 1;
    vertex.pVertexBindingDescriptions = bindings;
    vertex.vertexAttributeDescriptionCount = fullscreen ? 0 : props ? 6 : 4;
    vertex.pVertexAttributeDescriptions = attributes;
    if (pass == DrShadow) {
        attributes[1] = attributes[props ? 4 : 3];
        attributes[2] = attributes[5];
        vertex.vertexAttributeDescriptionCount = props ? 3 : 2;
    }
    auto assembly = info<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    auto viewport = info<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
    viewport.viewportCount = viewport.scissorCount = 1;
    auto raster = info<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_CLOCKWISE;
    raster.lineWidth = 1.f;
    auto ms = info<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    auto depth = info<VkPipelineDepthStencilStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
    depth.depthTestEnable = !fullscreen;
    depth.depthWriteEnable = pass <= DrPrepass;
    depth.depthCompareOp = depth.depthWriteEnable ? VK_COMPARE_OP_LESS : VK_COMPARE_OP_LESS_OR_EQUAL;
    auto rendering = info<VkPipelineRenderingCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);
    rendering.depthAttachmentFormat = fullscreen ? VK_FORMAT_UNDEFINED : Depth;
    rendering.colorAttachmentCount = pass == DrShadow ? 0 : pass == DrPrepass ? 3 : 1;
    rendering.pColorAttachmentFormats = pass == DrPrepass ? PrepassFormats : pass >= DrFinish ? &Bgra : &Hdr;
    VkPipelineColorBlendAttachmentState colors[3]{};
    for (auto &c : colors) {
        c.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                           VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        c.blendEnable = pass == DrGlass || pass == DrParticles || pass == DrOverlay;
        c.srcColorBlendFactor = pass == DrOverlay ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_SRC_ALPHA;
        c.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        c.dstColorBlendFactor = c.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    }
    auto blend = info<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
    blend.attachmentCount = rendering.colorAttachmentCount;
    blend.pAttachments = colors;
    VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    auto dynamic = info<VkPipelineDynamicStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = states;
    auto pipeline = info<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    pipeline.pNext = &rendering;
    pipeline.stageCount = pass == DrShadow ? 1 : 2;
    pipeline.pStages = shaders;
    pipeline.pVertexInputState = &vertex;
    pipeline.pInputAssemblyState = &assembly;
    pipeline.pViewportState = &viewport;
    pipeline.pRasterizationState = &raster;
    pipeline.pMultisampleState = &ms;
    pipeline.pDepthStencilState = &depth;
    pipeline.pColorBlendState = &blend;
    pipeline.pDynamicState = &dynamic;
    pipeline.layout = g.layout;
    auto &target = deck ? g.handheld[pass][props] : g.pipeline[pass][props];
    VK_TRY(vkCreateGraphicsPipelines(g.device, VK_NULL_HANDLE, 1, &pipeline, nullptr, &target));
    return true;
}

bool createPipelines(const dr_code *programs)
{
    std::vector<uint32_t> words;
    for (uint32_t i = 0; i < DrProgramCount; ++i) {
        const auto &code = programs[i];
        if (!code.Data || !code.Bytes || code.Bytes % 4) return false;
        // The C caller may have embedded the SPIR-V in byte arrays.
        words.resize(code.Bytes / 4);
        std::memcpy(words.data(), code.Data, code.Bytes);
        auto module = info<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        module.codeSize = code.Bytes;
        module.pCode = words.data();
        VK_TRY(vkCreateShaderModule(g.device, &module, nullptr, &g.shader[i]));
    }
    for (uint32_t pass = 0; pass < DrPassCount; ++pass) {
        if (!createPipeline(pass, false) || (pass <= DrGlass && !createPipeline(pass, true))) {
            std::fprintf(stderr, "Vulkan pipeline creation failed for pass %u\n", pass);
            return false;
        }
    }
#ifndef _WIN32
    for (auto p : {DrPrepass, DrOpaque, DrPrepare}) {
        if (!createPipeline(p, false, true) || (p != DrPrepare && !createPipeline(p, true, true))) return false;
    }
#endif
    for (auto &module : g.shader) {
        vkDestroyShaderModule(g.device, module, nullptr);
        module = VK_NULL_HANDLE;
    }
    return true;
}

void destroySwapchain()
{
    release(g.presentConversion);
    for (auto &item : g.images) vkDestroySemaphore(g.device, item.ready, nullptr);
    g.images.clear();
    if (g.chain) vkDestroySwapchainKHR(g.device, g.chain, nullptr);
    g.chain = VK_NULL_HANDLE;
}

VkResult buildSwapchain()
{
#define VK_WSI(call) do { VkResult r = (call); if (r != VK_SUCCESS) return r; } while (0)
    VkSurfaceCapabilitiesKHR caps{};
    VK_WSI(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g.gpu, g.surface, &caps));
    g.extent = caps.currentExtent;
    if (g.extent.width == UINT32_MAX) {
        VkExtent2D wanted = g.targets.output.size;
        g.extent.width = std::clamp(wanted.width, caps.minImageExtent.width, caps.maxImageExtent.width);
        g.extent.height = std::clamp(wanted.height, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (!g.extent.width || !g.extent.height) return VK_ERROR_OUT_OF_DATE_KHR;
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return VK_ERROR_FORMAT_NOT_SUPPORTED;

    uint32_t count = 0;
    VK_WSI(vkGetPhysicalDeviceSurfaceFormatsKHR(g.gpu, g.surface, &count, nullptr));
    std::vector<VkSurfaceFormatKHR> formats(count);
    VK_WSI(vkGetPhysicalDeviceSurfaceFormatsKHR(g.gpu, g.surface, &count, formats.data()));
    VkSurfaceFormatKHR format{};
    for (auto desired : {Bgra, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB}) {
        for (const auto &candidate : formats) {
            if ((candidate.format == desired || candidate.format == VK_FORMAT_UNDEFINED) &&
                candidate.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                format = {desired, candidate.colorSpace};
                break;
            }
        }
        if (format.format != VK_FORMAT_UNDEFINED) break;
    }
    if (format.format == VK_FORMAT_UNDEFINED) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    g.chainFormat = format.format;
    // FinishPS already encodes for the display. On sRGB-only surfaces do any
    // channel conversion/scaling in UNORM and then copy encoded bytes.
    const auto size = g.targets.output.size;
    bool scale = g.extent.width != size.width || g.extent.height != size.height;
    if (g.chainFormat == VK_FORMAT_R8G8B8A8_SRGB || (g.chainFormat == VK_FORMAT_B8G8R8A8_SRGB && scale)) {
        VkFormat unorm = g.chainFormat == VK_FORMAT_R8G8B8A8_SRGB ? VK_FORMAT_R8G8B8A8_UNORM : Bgra;
        if (!createImage(g.presentConversion, g.extent, unorm,
                         VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT))
            return VK_ERROR_INITIALIZATION_FAILED;
    }
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (!g.vsync) {
        VK_WSI(vkGetPhysicalDeviceSurfacePresentModesKHR(g.gpu, g.surface, &count, nullptr));
        std::vector<VkPresentModeKHR> modes(count);
        VK_WSI(vkGetPhysicalDeviceSurfacePresentModesKHR(g.gpu, g.surface, &count, modes.data()));
        for (auto candidate : modes) {
            if (candidate == VK_PRESENT_MODE_MAILBOX_KHR) mode = candidate;
            if (candidate == VK_PRESENT_MODE_IMMEDIATE_KHR) { mode = candidate; break; }
        }
    }
    auto chain = info<VkSwapchainCreateInfoKHR>(VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);
    chain.surface = g.surface;
    uint32_t requested = Frames + 1;
#ifndef _WIN32
    // Gamescope may still own two images at the next acquire. Give FIFO
    // one spare on Deck without increasing the number of GPU frame slots.
    if (g.targets.config.Deck && g.vsync) ++requested;
#endif
    chain.minImageCount = std::max(caps.minImageCount, requested);
    if (caps.maxImageCount) chain.minImageCount = std::min(chain.minImageCount, caps.maxImageCount);
    chain.imageFormat = format.format;
    chain.imageColorSpace = format.colorSpace;
    chain.imageExtent = g.extent;
    chain.imageArrayLayers = 1;
    chain.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    uint32_t families[] = {g.family, g.presentFamily};
    if (g.family != g.presentFamily) {
        chain.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        chain.queueFamilyIndexCount = 2;
        chain.pQueueFamilyIndices = families;
    }
    chain.preTransform = caps.currentTransform;
    for (auto alpha : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
                       VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR}) {
        if (caps.supportedCompositeAlpha & alpha) { chain.compositeAlpha = alpha; break; }
    }
    chain.presentMode = mode;
    chain.clipped = VK_TRUE;
    VK_WSI(vkCreateSwapchainKHR(g.device, &chain, nullptr, &g.chain));
    VK_WSI(vkGetSwapchainImagesKHR(g.device, g.chain, &count, nullptr));
    std::vector<VkImage> images(count);
    VK_WSI(vkGetSwapchainImagesKHR(g.device, g.chain, &count, images.data()));
    g.images.resize(count);
    auto semaphore = info<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
    for (uint32_t i = 0; i < count; ++i) {
        g.images[i].image = images[i];
        VK_WSI(vkCreateSemaphore(g.device, &semaphore, nullptr, &g.images[i].ready));
    }
    return VK_SUCCESS;
#undef VK_WSI
}

bool recover(VkResult result)
{
    if (result != VK_ERROR_OUT_OF_DATE_KHR && result != VK_SUBOPTIMAL_KHR &&
        result != VK_ERROR_SURFACE_LOST_KHR) return false;
    g.rebuild = true;
    if (result == VK_ERROR_SURFACE_LOST_KHR) g.surfaceLost = true;
    return true;
}

bool recreate()
{
    if (!drain()) return false;
    destroySwapchain();
    if (g.surfaceLost) {
        vkDestroySurfaceKHR(g.instance, g.surface, nullptr);
        g.surface = VK_NULL_HANDLE;
        if (!createSurface()) return false;
        VkBool32 supported = VK_FALSE;
        VK_TRY(vkGetPhysicalDeviceSurfaceSupportKHR(g.gpu, g.presentFamily, g.surface, &supported));
        if (!supported) return false;
        g.surfaceLost = false;
    }
    g.rebuild = false;
    VkResult result = buildSwapchain();
    return recover(result) || VK_OK(result);
}

bool acquire(Frame &f, uint32_t &index)
{
    index = UINT32_MAX;
    if (!g.window) return true;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (g.rebuild && !recreate()) return false;
        if (g.rebuild || !g.chain) return true; // minimized, still render the HUD and any capture
        uint32_t acquired = 0;
        VkResult result = vkAcquireNextImageKHR(g.device, g.chain, 100000000, f.acquired, VK_NULL_HANDLE, &acquired);
        if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) {
            index = acquired;
            g.rebuild = result == VK_SUBOPTIMAL_KHR;
            return true;
        }
        if (result == VK_TIMEOUT || result == VK_NOT_READY) return true;
        if (!recover(result)) return VK_OK(result);
    }
    return true;
}

void presentCopy(VkCommandBuffer cmd, uint32_t index)
{
    const auto &output = g.targets.output;
    Image back{};
    back.handle = g.images[index].image;
    back.range = output.range;
    transition(cmd, back, TransferDst);
    VkImageSubresourceLayers layer{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    const Image *source = &output;
    if (g.presentConversion.handle || g.chainFormat == VK_FORMAT_R8G8B8A8_UNORM ||
        output.size.width != g.extent.width || output.size.height != g.extent.height) {
        Image &dst = g.presentConversion.handle ? g.presentConversion : back;
        if (dst.handle != back.handle) transition(cmd, dst, TransferDst);
        VkImageBlit blit{};
        blit.srcSubresource = blit.dstSubresource = layer;
        blit.srcOffsets[1] = {int32_t(output.size.width), int32_t(output.size.height), 1};
        blit.dstOffsets[1] = {int32_t(g.extent.width), int32_t(g.extent.height), 1};
        vkCmdBlitImage(cmd, output.handle, TransferSrc, dst.handle, TransferDst, 1, &blit, VK_FILTER_LINEAR);
        source = &dst;
        if (dst.handle != back.handle) transition(cmd, dst, TransferSrc);
    }
    if (source != &back) {
        VkImageCopy copy{};
        copy.srcSubresource = copy.dstSubresource = layer;
        copy.extent = {g.extent.width, g.extent.height, 1};
        vkCmdCopyImage(cmd, source->handle, TransferSrc, back.handle, TransferDst, 1, &copy);
    }
    transition(cmd, back, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
}

void destroyTargets()
{
    auto &t = g.targets;
    release(t.mirror);
    release(t.mirrorDepth);
    release(t.depth);
    release(t.linearDepth);
    release(t.velocity);
    release(t.reactive);
    release(t.hdr);
    release(t.prepared);
    release(t.output);
    release(g.readback);
}

int resize(dr_surface *surface)
{
    if (!g.device || !surface || !surface->Width || !surface->Height || !drain()) return 0;
    destroyTargets();
    auto &t = g.targets;
#ifndef _WIN32
    const uint32_t size=surface->Deck ? 1024 : ShadowSize;
    if(g.shadow.size.width!=size) {
        release(g.shadow);
        if(!createImage(g.shadow, {size,size}, Depth,
            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)) return 0;
    }
#endif
    surface->RenderWidth = surface->Width;
    surface->RenderHeight = surface->Height;
    t.config=*surface;
    VkExtent2D display{surface->Width, surface->Height};
    VkExtent2D render{surface->RenderWidth, surface->RenderHeight};
    VkExtent2D half{(render.width + 1) / 2, (render.height + 1) / 2};
#ifndef _WIN32
    if(surface->Deck) half={1,1}; // Clear to the sky colour for water.
#endif
    constexpr auto color = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    constexpr auto depth = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (!createImage(t.mirror, half, Hdr, color) ||
        !createImage(t.mirrorDepth, half, Depth, depth) ||
        !createImage(t.depth, render, Depth, depth | VK_IMAGE_USAGE_SAMPLED_BIT) ||
        !createImage(t.linearDepth, render, PrepassFormats[0], color) ||
        !createImage(t.velocity, render, PrepassFormats[1], color) ||
        !createImage(t.reactive, render, PrepassFormats[2], color) ||
        !createImage(t.hdr, render, Hdr, color) ||
        !createImage(t.prepared, render, Hdr, color) ||
        !createImage(t.output, display, Bgra, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
        return 0;
    return !g.window || recreate();
}

// The descriptor sets and mapped storage belong to a frame slot. Nothing in
// them changes between submission and that slot's fence, including t2/t3.
void updateBindings(Frame &f, const dr_frame &frame, VkDeviceSize lighting)
{
    auto &t = g.targets;
    VkDescriptorBufferInfo buffers[] = {{f.upload.handle, 0, frame.SceneBytes},
                                        {f.upload.handle, 0, frame.MaterialBytes},
                                        {f.upload.handle, lighting, frame.LightingBytes}};
    for (uint32_t set = 0; set < Sets; ++set) {
        VkImageView radiance = set == PrepareSet ? t.hdr.view :
                               set == FinishSet ? t.prepared.view : g.dummy.view;
        VkDescriptorImageInfo images[] = {
            {VK_NULL_HANDLE, g.shadow.view, Sampled},
            {VK_NULL_HANDLE, g.hud.view, Sampled},
            {VK_NULL_HANDLE, set == ReflectionSet ? g.dummy.view : t.mirror.view, Sampled},
            {VK_NULL_HANDLE, radiance, Sampled},
            {VK_NULL_HANDLE, set >= PrepareSet ? t.depth.view : g.shadow.view, set >= PrepareSet ? DepthRead : Sampled},
            {VK_NULL_HANDLE, g.gi.view, Sampled}
        };
        VkWriteDescriptorSet writes[9]{};
        for (uint32_t i = 0; i < 9; ++i) {
            auto &w = writes[i];
            w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet = f.set[set];
            w.dstBinding = i;
            w.descriptorCount = 1;
            w.descriptorType = !i ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC :
                               i < 3 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            if (i < 3) w.pBufferInfo = &buffers[i];
            else w.pImageInfo = &images[i - 3];
        }
        vkUpdateDescriptorSets(g.device, 9, writes, 0, nullptr);
    }
}

VkDeviceSize alignUniform(VkDeviceSize bytes)
{
    VkDeviceSize mask = g.props.limits.minUniformBufferOffsetAlignment - 1;
    return (bytes + mask) & ~mask;
}

VkDeviceSize streamBytes(const dr_batch &draw)
{
    if (draw.Instances) return VkDeviceSize(draw.Instances) * 32;
    return draw.Stream ? (VkDeviceSize(draw.First) + draw.Count) * 48 : 0;
}

struct Draws {
    Frame &slot;
    const dr_frame &frame;
    VkDeviceSize cursor = 0;
    VkDeviceSize hud = 0;
    VkRect2D hudRect{{0, 0}, {HudW, HudH}};

    bool prepare()
    {
        if (!frame.Material || !frame.Lighting || !frame.SceneBytes || !frame.MaterialBytes ||
            !frame.LightingBytes || std::max({frame.SceneBytes, frame.MaterialBytes, frame.LightingBytes}) >
            g.props.limits.maxUniformBufferRange) return false;
        VkDeviceSize lighting = alignUniform(frame.MaterialBytes);
        hud = (lighting + frame.LightingBytes + 3) & ~VkDeviceSize(3);
#ifndef _WIN32
        if (frame.Hud && frame.HudRect[2]) {
            const auto *r = frame.HudRect;
            if (r[0] >= HudW || r[1] >= HudH || r[2] > HudW - r[0] || !r[3] || r[3] > HudH - r[1]) return false;
            hudRect = {{int32_t(r[0]), int32_t(r[1])}, {r[2], r[3]}};
        }
#endif
        cursor = hud + (frame.Hud ? hudRect.extent.width * hudRect.extent.height * 4 : 0);
        VkDeviceSize required = cursor;
        for (uint32_t p = 0; p < DrPassCount; ++p) {
            const auto &list = frame.Pass[p];
            const void *previous = nullptr;
            for (uint32_t i = 0; i < list.Count; ++i) {
                const auto &draw = list.Draws[i];
                if (!draw.Scene || (draw.Instances && (!draw.Stream || !draw.Mesh || p >= DrParticles)) ||
                    (!draw.Mesh && !draw.Stream && p < DrPrepare)) return false;
                if (previous != draw.Scene) required = alignUniform(required) + frame.SceneBytes;
                previous = draw.Scene;
                required += streamBytes(draw);
                if (required > UINT32_MAX) return false;
            }
        }
        auto &upload = slot.upload;
        if (required > upload.size) {
            release(upload);
            constexpr VkDeviceSize block = 1024 * 1024;
            if (!createBuffer(upload, (required + block - 1) & ~(block - 1),
                              VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                              VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true)) return false;
        }
        std::memcpy(upload.mapped, frame.Material, frame.MaterialBytes);
        std::memcpy(upload.mapped + lighting, frame.Lighting, frame.LightingBytes);
        if (frame.Hud) {
            auto *dst = upload.mapped + hud;
            auto *src = frame.Hud + hudRect.offset.y * HudW + hudRect.offset.x;
            const size_t bytes = hudRect.extent.width * 4;
            if (hudRect.extent.width == HudW) std::memcpy(dst, src, bytes * hudRect.extent.height);
            else for (uint32_t y = 0; y < hudRect.extent.height; ++y)
                std::memcpy(dst + y * bytes, src + y * HudW, bytes);
        }
        updateBindings(slot, frame, lighting);
        return true;
    }

    void pass(dr_pass p, Set set)
    {
        auto cmd = slot.cmd;
        auto &upload = slot.upload;
        auto &list = frame.Pass[p];
        VkPipeline current = VK_NULL_HANDLE;
        const void *previous = nullptr;
        uint32_t offset = 0;
        for (uint32_t i = 0; i < list.Count; ++i) {
            const auto &draw = list.Draws[i];
            auto pipeline = g.pipeline[p][draw.Instances != 0];
#ifndef _WIN32
            if (g.targets.config.Deck && g.handheld[p][draw.Instances != 0])
                pipeline = g.handheld[p][draw.Instances != 0];
#endif
            if (current != pipeline) {
                current = pipeline;
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            }
            if (previous != draw.Scene) {
                previous = draw.Scene;
                offset = uint32_t(alignUniform(cursor));
                std::memcpy(upload.mapped + offset, draw.Scene, frame.SceneBytes);
                cursor = VkDeviceSize(offset) + frame.SceneBytes;
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g.layout, 0, 1, &slot.set[set], 1, &offset);
            }
            if (VkDeviceSize bytes = streamBytes(draw)) {
                std::memcpy(upload.mapped + cursor, draw.Stream, size_t(bytes));
                vkCmdBindVertexBuffers(cmd, draw.Instances ? 1 : 0, 1, &upload.handle, &cursor);
                cursor += bytes;
            }
            if (auto mesh = static_cast<Mesh *>(draw.Mesh)) {
                VkDeviceSize zero = 0;
                vkCmdBindVertexBuffers(cmd, 0, 1, &mesh->data.handle, &zero);
                vkCmdBindIndexBuffer(cmd, mesh->data.handle, mesh->indices, VK_INDEX_TYPE_UINT32);
                vkCmdDrawIndexed(cmd, draw.Count, std::max(1u, draw.Instances), draw.First, 0, 0);
            } else vkCmdDraw(cmd, draw.Count, 1, draw.First, 0);
        }
    }
};

void viewport(VkCommandBuffer cmd, VkExtent2D size, uint32_t x = 0, uint32_t y = 0)
{
    VkViewport vp{float(x), float(y + size.height), float(size.width), -float(size.height), 0.f, 1.f};
    VkRect2D rect{{int32_t(x), int32_t(y)}, size};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &rect);
}

void render(VkCommandBuffer cmd, std::initializer_list<Image *> colors, Image *depth,
            const float *sky = nullptr, bool loadDepth = false)
{
    auto rendering = info<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
    rendering.layerCount = 1;
    rendering.renderArea.extent = depth ? depth->size : (*colors.begin())->size;
    VkRenderingAttachmentInfo targets[3]{};
    for (auto color : colors) {
        transition(cmd, *color, ColorWrite);
        auto &attachment = targets[rendering.colorAttachmentCount++];
        attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        attachment.imageView = color->view;
        attachment.imageLayout = ColorWrite;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        if (sky) std::memcpy(attachment.clearValue.color.float32, sky, 4 * sizeof(float));
        else if (color->format == PrepassFormats[0]) attachment.clearValue.color.float32[0] = 1.f;
    }
    rendering.pColorAttachments = targets;
    auto d = info<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    if (depth) {
        transition(cmd, *depth, loadDepth ? DepthRead : DepthWrite);
        d.imageView = depth->view;
        d.imageLayout = depth->layout;
        d.loadOp = loadDepth ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
        d.storeOp = loadDepth ? VK_ATTACHMENT_STORE_OP_NONE : VK_ATTACHMENT_STORE_OP_STORE;
        d.clearValue.depthStencil.depth = 1.f;
        rendering.pDepthAttachment = &d;
    }
    vkCmdBeginRendering(cmd, &rendering);
    viewport(cmd, rendering.renderArea.extent);
}

bool recordPasses(Draws &draw)
{
    auto &t = g.targets;
    auto cmd = draw.slot.cmd;
    auto &frame = draw.frame;
    if (frame.Hud) copyPixels(cmd, draw.slot.upload, draw.hud, g.hud, draw.hudRect);
    render(cmd, {}, &g.shadow);
    draw.pass(DrShadow, ReflectionSet);
    vkCmdEndRendering(cmd);
    transition(cmd, g.shadow, Sampled);

    render(cmd, {&t.mirror}, &t.mirrorDepth, frame.Sky);
    draw.pass(DrMirror, ReflectionSet);
    vkCmdEndRendering(cmd);
    transition(cmd, t.mirror, Sampled);

    render(cmd, {&t.linearDepth, &t.velocity, &t.reactive}, &t.depth);
    draw.pass(DrPrepass, WorldSet);
    vkCmdEndRendering(cmd);

    // Keep HDR and the read-only depth attachment live through both blends.
    render(cmd, {&t.hdr}, &t.depth, frame.Sky, true);
    draw.pass(DrOpaque, WorldSet);
    draw.pass(DrGlass, WorldSet);
    draw.pass(DrParticles, WorldSet);
    vkCmdEndRendering(cmd);
    transition(cmd, t.hdr, Sampled);

    render(cmd, {&t.prepared}, nullptr);
    draw.pass(DrPrepare, PrepareSet);
    vkCmdEndRendering(cmd);
    transition(cmd, t.prepared, Sampled);

    render(cmd, {&t.output}, nullptr);
    draw.pass(DrFinish, FinishSet);
    if (frame.Pass[DrOverlay].Count && frame.Ui[2] && frame.Ui[3]) {
        viewport(cmd, {frame.Ui[2], frame.Ui[3]}, frame.Ui[0], frame.Ui[1]);
        draw.pass(DrOverlay, FinishSet);
    }
    vkCmdEndRendering(cmd);
    return true;
}

void recordCapture(VkCommandBuffer cmd)
{
    auto &output = g.targets.output;
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {output.size.width, output.size.height, 1};
    vkCmdCopyImageToBuffer(cmd, output.handle, TransferSrc, g.readback.handle, 1, &copy);
    auto barrier = info<VkMemoryBarrier2>(VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    auto dependency = info<VkDependencyInfo>(VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(cmd, &dependency);
}

int submitFrame(const dr_frame *frame)
{
    if (!frame || !g.targets.output.view) return 0;
    Frame &f = g.frames[g.current];
    if (!complete(f)) return 0;
    Draws draws{f, *frame};
    if (!draws.prepare()) return 0;
    auto &output = g.targets.output;
    if (frame->Capture && !g.readback.size) {
        VkDeviceSize bytes = VkDeviceSize(output.size.width) * output.size.height * 4;
        if (!createBuffer(g.readback, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true)) return 0;
    }
    uint32_t index;
    if (!acquire(f, index) || !begin(f.pool, f.cmd)) return 0;
    auto cmd = f.cmd;
    bool timed = f.timestamps && frame->GpuMs;
    if (timed) {
        vkCmdResetQueryPool(cmd, f.timestamps, 0, 2);
        vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, f.timestamps, 0);
    }
    if (!recordPasses(draws) || !syncHost(f.upload)) return 0;
    if (timed) vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, f.timestamps, 1);
    bool present = index != UINT32_MAX;
    if (present || frame->Capture) transition(cmd, output, TransferSrc);
    if (frame->Capture) recordCapture(cmd);
    if (present) presentCopy(cmd, index);
    VK_TRY(vkEndCommandBuffer(cmd));

    auto submit = info<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    if (present) {
        submit.waitSemaphoreCount = submit.signalSemaphoreCount = 1;
        submit.pWaitSemaphores = &f.acquired;
        submit.pWaitDstStageMask = &waitStage;
        submit.pSignalSemaphores = &g.images[index].ready;
    }
    VK_TRY(vkResetFences(g.device, 1, &f.fence));
    VK_TRY(vkQueueSubmit(g.queue, 1, &submit, f.fence));
    f.pending = true;
    f.gpuMs = timed ? frame->GpuMs : nullptr;
    g.current = (g.current + 1) % Frames;
    if (present) {
        auto presentInfo = info<VkPresentInfoKHR>(VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
        presentInfo.waitSemaphoreCount = presentInfo.swapchainCount = 1;
        presentInfo.pWaitSemaphores = &g.images[index].ready;
        presentInfo.pSwapchains = &g.chain;
        presentInfo.pImageIndices = &index;
        VkResult result = vkQueuePresentKHR(g.presentQueue, &presentInfo);
        if (!recover(result) && !VK_OK(result)) return 0;
    }
    if (frame->Capture) {
        if (!complete(f) || !syncHost(g.readback, true)) return 0;
        std::memcpy(frame->Capture, g.readback.mapped, size_t(g.readback.size));
    }
    return 1;
}

void stop()
{
    if (g.device) {
        drain();
        destroySwapchain();
        destroyTargets();
        destroyMeshes(g.meshes);
        release(g.shadow);
        release(g.dummy);
        release(g.hud);
        release(g.gi);
        for (auto &frame : g.frames) {
            destroyMeshes(frame.retired);
            release(frame.upload);
            vkDestroyCommandPool(g.device, frame.pool, nullptr);
            vkDestroyFence(g.device, frame.fence, nullptr);
            vkDestroySemaphore(g.device, frame.acquired, nullptr);
            vkDestroyQueryPool(g.device, frame.timestamps, nullptr);
        }
        for (auto &pass : g.handheld)
            for (auto pipeline : pass) vkDestroyPipeline(g.device, pipeline, nullptr);
        for (auto &variants : g.pipeline)
            for (auto pipeline : variants) vkDestroyPipeline(g.device, pipeline, nullptr);
        for (auto shader : g.shader) vkDestroyShaderModule(g.device, shader, nullptr);
        vkDestroyCommandPool(g.device, g.transferPool, nullptr);
        vkDestroyDescriptorPool(g.device, g.descriptors, nullptr);
        vkDestroyPipelineLayout(g.device, g.layout, nullptr);
        vkDestroyDescriptorSetLayout(g.device, g.setLayout, nullptr);
        vkDestroySampler(g.device, g.compare, nullptr);
        vkDestroySampler(g.device, g.linear, nullptr);
        vkDestroyDevice(g.device, nullptr);
    }
    if (g.surface) vkDestroySurfaceKHR(g.instance, g.surface, nullptr);
    if (g.instance) vkDestroyInstance(g.instance, nullptr);
    g = Renderer{};
}

int start(void *window, int offscreen, int vsync, const dr_code *programs)
{
#ifdef _WIN32
    // Vulkan is delay-loaded so DX12 also works on systems without a Vulkan runtime.
    static HMODULE loader = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!loader || !GetProcAddress(loader, "vkCmdBeginRendering") ||
        !GetProcAddress(loader, "vkCmdPipelineBarrier2")) return 0;
#endif
    if (g.instance || (!offscreen && !window) || !programs) return 0;
    g.window = offscreen ? nullptr : window;
    g.vsync = vsync != 0;
    if (createInstance() && createDevice() && createCommands(g.transferPool, g.transfer) &&
        createBindings() && createPipelines(programs) && staticImages()) return 1;
    stop();
    return 0;
}
} // namespace

extern "C" const dr_backend *DrVulkanBackend(void)
{
    static const dr_backend api = {start, stop, drain, resize, uploadMesh, freeMesh, uploadGi, submitFrame};
    return &api;
}
