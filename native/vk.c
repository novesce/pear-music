// SPDX-License-Identifier: GPL-3.0-only
// Single in-flight batch. The compositor consumes swapchain images independently.
// A timeline protects staging reuse even if the application drops a sync_file.
#define _DEFAULT_SOURCE 1
#define VK_USE_PLATFORM_WAYLAND_KHR 1
#include "raster.h"
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "vk.h"
#include "gpu_policy.h"
#include "shaders.h"
#include "linux-dmabuf-client-protocol.h"
#include <sys/ioctl.h>
#include <linux/dma-buf.h>
#include <drm/drm_fourcc.h>

#define LEN(a) (sizeof(a) / sizeof((a)[0]))
#define INIT(t) .sType = VK_STRUCTURE_TYPE_##t
#define CHECK(expr) do { VkResult result_ = (expr); if (result_ != VK_SUCCESS) { \
    fprintf(stderr,"Pear GPU: %s failed (%d)\n", #expr, result_); return false; } } while (0)

// The overlay has no image: the glass pass reads it from the upload plane.
// Heap slots past N_IMAGES hold storage descriptors for swapchain images.
enum { BG, OLD_LIGHT, HALF, QUARTER, EIGHTH, SOFT, OUT, DMA_COUNT = 3, N_IMAGES = OUT + DMA_COUNT, MAX_SWAP = 16,
       HEAP_IMAGES = N_IMAGES + MAX_SWAP, MAX_LENSES = 256 };
enum { MAX_EDGE = 16384, LENS_GROUP = 8, MASKED_LENSES = 32, MAX_PIXELS = 33554432 };
// The last reconstruction pass is the most expensive. Keep the half-size
// texture and fill its full-size destination lazily in 64 x 64 tiles.
enum { TILE = 64, TILE_GROUPS = TILE / LENS_GROUP };
enum { MISSING, REQUESTED, READY };
enum { MAX_TILES = MAX_PIXELS / (TILE * TILE) + 2 * (MAX_EDGE / TILE) + 1 };
_Static_assert(MAX_LENSES * sizeof(struct lens) == 8192, "glass shader mask offset");
static const VkFormat rgba = VK_FORMAT_R8G8B8A8_UNORM;
static const VkImageSubresourceRange color = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
static const VkImageSubresourceLayers layer = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };

struct buffer {
    VkBuffer handle;
    VkDeviceMemory memory;
    void *mapped;
    VkDeviceAddress address;
    void *guard;
    size_t reservation, mapped_size;
    bool cached; // host memory the CPU caches, so it can be drawn into
};
struct image {
    VkImage handle;
    VkDeviceMemory memory;
    VkExtent3D extent;
};
struct exported {
    struct zwp_linux_buffer_params_v1 *params;
    struct wl_buffer *buffer;
    bool busy, failed;
    int fd;
};

struct pear_gpu {
    struct wl_surface *direct;
    struct exported slots[DMA_COUNT];
    uint64_t modifier;
    unsigned planes;
    PFN_vkGetMemoryFdKHR memory_fd;
    PFN_vkGetSemaphoreFdKHR semaphore_fd;
    PFN_vkImportSemaphoreFdKHR import_fd;
    VkInstance instance;
    VkSurfaceKHR surface;
    VkPhysicalDevice physical;
    VkPhysicalDeviceMemoryProperties memory;
    VkPhysicalDeviceDescriptorHeapPropertiesEXT limits;
    VkDeviceSize map_align;
    uint32_t family;
    VkDevice dev;
    VkQueue queue;
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkPipeline blur, glass;
    VkSemaphore timeline, acquire, present[MAX_SWAP];
    VkFence fence;
    uint64_t serial;
    VkSwapchainKHR chain;
    VkImage swap[MAX_SWAP];
    VkExtent2D viewport;
    uint32_t views;
    struct buffer resources, samplers, staging;
    VkBindHeapInfoEXT res_bind, samp_bind;
    struct image textures[N_IMAGES];
    size_t overlay_offset, lens_offset, light_offset, staging_size;
    unsigned staged;
    struct lens panes[MASKED_LENSES];
    struct glass_optics staged_optics;
    struct glass_material staged_material;
    unsigned char soft[MAX_TILES];
    float fade;
    bool light_ready;
    bool valid, recreate, painted, blurred;
    bool premultiplied;
    bool storage; // the glass pass writes swapchain images itself, no blit
    bool blits;   // the queue is a graphics queue, so the blit fallback works
    char device_name[128], driver_text[32];
    bool descriptor_heap_ok, hybrid, integrated;
    float fill;
    struct glass_material material;
    struct glass_optics optics;

    PFN_vkWriteResourceDescriptorsEXT write_resources;
    PFN_vkWriteSamplerDescriptorsEXT write_samplers;
    PFN_vkCmdBindSamplerHeapEXT bind_samplers;
    PFN_vkCmdBindResourceHeapEXT bind_resources;
    PFN_vkCmdPushDataEXT push;
    PFN_vkGetFenceFdKHR fence_fd;
};

static struct zwp_linux_dmabuf_v1 *manager;
static uint64_t formats[256];
static unsigned format_count;
static bool request_direct;

static void ignore_format(void *data, struct zwp_linux_dmabuf_v1 *dm, uint32_t format)
{
    (void)data; (void)dm; (void)format; // explicit modifiers only
}

static void modifier(void *data,struct zwp_linux_dmabuf_v1 *dm,uint32_t format,uint32_t hi,uint32_t lo)
{
    (void)data; (void)dm;
    uint64_t value = ((uint64_t)hi << 32) | lo;
    if (format == DRM_FORMAT_ABGR8888 && value != DRM_FORMAT_MOD_INVALID && format_count<LEN(formats))
        formats[format_count++]=value;
}

void gpu_global(struct wl_registry *r,uint32_t name,const char *interface,uint32_t version)
{
    static const struct zwp_linux_dmabuf_v1_listener events = { ignore_format, modifier };
    if (manager || version<3 || strcmp(interface,zwp_linux_dmabuf_v1_interface.name)) return;
    // v3 supplies an explicit intersection list without a shared format-table fd.
    manager=wl_registry_bind(r,name,&zwp_linux_dmabuf_v1_interface,3);
    if (manager) zwp_linux_dmabuf_v1_add_listener(manager,&events,NULL);
}

void gpu_direct(bool enable) { request_direct=enable; }

void gpu_globals_close(void)
{
    if (manager) zwp_linux_dmabuf_v1_destroy(manager);
    manager=NULL;
    format_count=0;
    request_direct=false;
}

static VkDeviceSize align_up(VkDeviceSize n, VkDeviceSize a)
{
    return (n + a - 1) & ~(a - 1);
}

static bool instance_open(struct pear_gpu *g, struct wl_display *display, struct wl_surface *surface)
{
    const char *ext[] = { VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME };
    VkApplicationInfo app = { INIT(APPLICATION_INFO), .pApplicationName = "Pear Music",
        .apiVersion = VK_MAKE_API_VERSION(0, 1, 4, 340) };
    VkInstanceCreateInfo create = { INIT(INSTANCE_CREATE_INFO), .pApplicationInfo = &app,
        .enabledExtensionCount = display ? LEN(ext) : 0, .ppEnabledExtensionNames = ext };
    CHECK(vkCreateInstance(&create, NULL, &g->instance));
    if (display && !g->direct) {
        VkWaylandSurfaceCreateInfoKHR info = { INIT(WAYLAND_SURFACE_CREATE_INFO_KHR),
            .display = display, .surface = surface };
        CHECK(vkCreateWaylandSurfaceKHR(g->instance, &info, NULL, &g->surface));
    }
    return true;
}

static bool supports(const VkExtensionProperties *ext, uint32_t count, const char *name)
{
    for (uint32_t i=0; i<count; ++i)
        if (!strcmp(name, ext[i].extensionName)) return true;
    return false;
}

static bool matches(const VkPhysicalDeviceDrmPropertiesEXT *drm, const char *selector,
                    const char *name)
{
    if (!selector || !*selector) return true;
    if (selector[0] != '/') return strstr(name,selector) != NULL;
    char path[64];
    if (drm->hasRender && drm->renderMajor == 226) {
        snprintf(path,sizeof path,"/dev/dri/renderD%lld",(long long)drm->renderMinor);
        if (!strcmp(path,selector)) return true;
    }
    if (drm->hasPrimary && drm->primaryMajor == 226) {
        snprintf(path,sizeof path,"/dev/dri/card%lld",(long long)drm->primaryMinor);
        if (!strcmp(path,selector)) return true;
    }
    return false;
}

// Whether the glass pass can write this surface's swapchain images itself:
// storage usage, an RGBA format and a size the client chooses, as on Wayland.
static bool storable(VkPhysicalDevice p, VkSurfaceKHR surface)
{
    VkSurfaceCapabilitiesKHR caps;
    VkSurfaceFormatKHR formats[256];
    uint32_t n=LEN(formats);
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(p,surface,&caps)!=VK_SUCCESS ||
        !(caps.supportedUsageFlags & VK_IMAGE_USAGE_STORAGE_BIT) || caps.currentExtent.width!=UINT32_MAX)
        return false;
    VkResult listed=vkGetPhysicalDeviceSurfaceFormatsKHR(p,surface,&n,formats);
    if (listed!=VK_SUCCESS && listed!=VK_INCOMPLETE) return false;
    VkFormatProperties fmt;
    vkGetPhysicalDeviceFormatProperties(p,rgba,&fmt);
    if (!(fmt.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) return false;
    for (uint32_t i=0;i<n;i++)
        if (formats[i].format==rgba && formats[i].colorSpace==VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) return true;
    return false;
}

static bool device_open(struct pear_gpu *g, VkPhysicalDevice p, const char *name)
{
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(p, &props);
    if (props.apiVersion < VK_MAKE_API_VERSION(0, 1, 4, 340)) return false;

    VkExtensionProperties all[1024];
    uint32_t n = LEN(all);
    CHECK(vkEnumerateDeviceExtensionProperties(p, NULL, &n, all));
    const char *ext[] = {
        VK_EXT_DESCRIPTOR_HEAP_EXTENSION_NAME, VK_KHR_SHADER_UNTYPED_POINTERS_EXTENSION_NAME,
        VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME, VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME,
        NULL,NULL,NULL,NULL,NULL,NULL,NULL
    };
    uint32_t used = 4;
    if (g->direct) {
        ext[used++] = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
        ext[used++] = VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME;
        ext[used++] = VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME;
        ext[used++] = VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME;
        ext[used++] = VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME;
        VkPhysicalDeviceExternalSemaphoreInfo si = { INIT(PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO),
            .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT };
        VkExternalSemaphoreProperties sp = { INIT(EXTERNAL_SEMAPHORE_PROPERTIES) };
        vkGetPhysicalDeviceExternalSemaphoreProperties(p,&si,&sp);
        VkExternalSemaphoreFeatureFlags needed = VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT |
            VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
        if ((sp.externalSemaphoreFeatures & needed)!=needed) return false;
    }
    if (g->surface) ext[used++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    for (uint32_t i=0;i<used;i++) if (!supports(all,n,ext[i])) return false;

    bool placed = supports(all,n,VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME);
    VkPhysicalDeviceMapMemoryPlacedPropertiesEXT mp = { INIT(PHYSICAL_DEVICE_MAP_MEMORY_PLACED_PROPERTIES_EXT) };
    VkPhysicalDeviceDriverProperties driver = { INIT(PHYSICAL_DEVICE_DRIVER_PROPERTIES),
        .pNext = placed ? &mp : NULL };
    VkPhysicalDeviceDrmPropertiesEXT drm = { INIT(PHYSICAL_DEVICE_DRM_PROPERTIES_EXT), .pNext = &driver };
    g->limits = (VkPhysicalDeviceDescriptorHeapPropertiesEXT) {
        INIT(PHYSICAL_DEVICE_DESCRIPTOR_HEAP_PROPERTIES_EXT), .pNext = &drm };
    VkPhysicalDeviceProperties2 info = { INIT(PHYSICAL_DEVICE_PROPERTIES_2), .pNext = &g->limits };
    vkGetPhysicalDeviceProperties2(p,&info);
    g->limits.pNext = NULL;
    if (!matches(&drm,name,props.deviceName) || g->limits.maxPushDataSize < sizeof(struct push))
        return false;

    VkPhysicalDeviceMapMemoryPlacedFeaturesEXT map = { INIT(PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT) };
    VkPhysicalDeviceDescriptorHeapFeaturesEXT heap = { INIT(PHYSICAL_DEVICE_DESCRIPTOR_HEAP_FEATURES_EXT),
        .pNext = placed ? &map : NULL };
    VkPhysicalDeviceShaderUntypedPointersFeaturesKHR untyped = {
        INIT(PHYSICAL_DEVICE_SHADER_UNTYPED_POINTERS_FEATURES_KHR), .pNext = &heap };
    VkPhysicalDeviceVulkan12Features v12 = { INIT(PHYSICAL_DEVICE_VULKAN_1_2_FEATURES), .pNext = &untyped };
    VkPhysicalDeviceFeatures2 f = { INIT(PHYSICAL_DEVICE_FEATURES_2), .pNext = &v12 };
    vkGetPhysicalDeviceFeatures2(p,&f);
    if (!heap.descriptorHeap || !untyped.shaderUntypedPointers || !v12.bufferDeviceAddress ||
        !v12.timelineSemaphore) return false;
    VkPhysicalDeviceExternalFenceInfo fi = { INIT(PHYSICAL_DEVICE_EXTERNAL_FENCE_INFO),
        .handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT };
    VkExternalFenceProperties fp = { INIT(EXTERNAL_FENCE_PROPERTIES) };
    vkGetPhysicalDeviceExternalFenceProperties(p,&fi,&fp);
    if (!(fp.externalFenceFeatures & VK_EXTERNAL_FENCE_FEATURE_EXPORTABLE_BIT)) return false;

    // Prefer an async compute queue. The compositor, browsers and video
    // players all queue on the one graphics ring; on a shared integrated GPU
    // 70% busy that left Pear's 1 ms of work finishing up to 4 ms late, past
    // the compositor's deadline. Compute queues run beside the graphics ring.
    // Only the blit fallback needs graphics: when the swapchain cannot be
    // written by the glass pass, or PEAR_GPU_BLIT=1 asks for it.
    VkQueueFamilyProperties family[64];
    n = LEN(family);
    vkGetPhysicalDeviceQueueFamilyProperties(p,&n,family);
    bool async = !getenv("PEAR_GPU_BLIT") && (!g->surface || storable(p,g->surface));
    uint32_t q = n;
    for (int pass = async ? 0 : 1; pass < 2 && q == n; pass++)
        for (q=0;q<n;q++) {
            VkQueueFlags flags = family[q].queueFlags;
            if (!(flags & VK_QUEUE_COMPUTE_BIT) || (pass == 0) != !(flags & VK_QUEUE_GRAPHICS_BIT)) continue;
            if (g->surface) {
                VkBool32 present;
                CHECK(vkGetPhysicalDeviceSurfaceSupportKHR(p,q,g->surface,&present));
                if (!present) continue;
            }
            break;
        }
    if (q==n) return false;
    g->blits = (family[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;

    placed = placed && map.memoryMapPlaced && mp.minPlacedMemoryMapAlignment;
    if (placed) ext[used++] = VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME;
    map.memoryMapRangePlaced = map.memoryUnmapReserve = VK_FALSE;
    heap.pNext = placed ? &map : NULL;
    heap.descriptorHeapCaptureReplay = VK_FALSE;
    v12 = (VkPhysicalDeviceVulkan12Features) { INIT(PHYSICAL_DEVICE_VULKAN_1_2_FEATURES),
        .pNext = &untyped, .bufferDeviceAddress = VK_TRUE, .timelineSemaphore = VK_TRUE };
    float priority = 1;
    VkDeviceQueueCreateInfo queue = { INIT(DEVICE_QUEUE_CREATE_INFO), .queueFamilyIndex = q,
        .queueCount = 1, .pQueuePriorities = &priority };
    VkDeviceCreateInfo create = { INIT(DEVICE_CREATE_INFO), .pNext = &v12,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue, .enabledExtensionCount = used,
        .ppEnabledExtensionNames = ext };
    VkDevice device;
    CHECK(vkCreateDevice(p,&create,NULL,&device));
    g->dev=device;
    g->integrated=props.deviceType==VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    g->physical = p;
    g->family = q;
    snprintf(g->device_name, sizeof g->device_name, "%s", props.deviceName);
    // Proprietary driver versions can use a vendor-specific bit layout.
    if (driver.driverInfo[0])
        snprintf(g->driver_text, sizeof g->driver_text, "%.*s", (int)sizeof g->driver_text-1, driver.driverInfo);
    else
        snprintf(g->driver_text, sizeof g->driver_text, "%u.%u.%u",
                 VK_API_VERSION_MAJOR(props.driverVersion),
                 VK_API_VERSION_MINOR(props.driverVersion),
                 VK_API_VERSION_PATCH(props.driverVersion));
    g->descriptor_heap_ok = true;
    g->map_align = placed ? mp.minPlacedMemoryMapAlignment : 0;
    vkGetPhysicalDeviceMemoryProperties(p, &g->memory);
    vkGetDeviceQueue(g->dev, q, 0, &g->queue);
    fprintf(stderr,"Pear GPU: %s, %s queue, DRM render %lld:%lld, descriptors image %llu buffer %llu sampler %llu\n",
        props.deviceName, g->blits ? "graphics" : "async compute", (long long)drm.renderMajor,(long long)drm.renderMinor,
        (unsigned long long)g->limits.imageDescriptorSize,(unsigned long long)g->limits.bufferDescriptorSize,
        (unsigned long long)g->limits.samplerDescriptorSize);
    return true;
}

static bool allocate(struct pear_gpu *g, const VkMemoryRequirements *r, VkMemoryPropertyFlags flags,
                     bool address, VkDeviceMemory *memory)
{
    uint32_t i;
    for (i=0;i<g->memory.memoryTypeCount;i++)
        if ((r->memoryTypeBits & (1u<<i)) &&
            (g->memory.memoryTypes[i].propertyFlags & flags) == flags) break;
    if (i==g->memory.memoryTypeCount) return false;
    VkMemoryAllocateFlagsInfo fa = { INIT(MEMORY_ALLOCATE_FLAGS_INFO),
        .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT };
    VkMemoryAllocateInfo info = { INIT(MEMORY_ALLOCATE_INFO), .memoryTypeIndex=i,
        .allocationSize=r->size, .pNext = address ? &fa : NULL };
    CHECK(vkAllocateMemory(g->dev,&info,NULL,memory));
    return true;
}

static bool new_buffer(struct pear_gpu *g, struct buffer *b, size_t size, VkBufferUsageFlags usage,
                       bool cached)
{
    VkBufferCreateInfo info = { INIT(BUFFER_CREATE_INFO), .size=size,
        .usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT };
    CHECK(vkCreateBuffer(g->dev,&info,NULL,&b->handle));
    VkMemoryRequirements r;
    vkGetBufferMemoryRequirements(g->dev,b->handle,&r);
    if (g->map_align) r.size = align_up(r.size,g->map_align);
    VkMemoryPropertyFlags host=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    b->cached=cached && allocate(g,&r,host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,true,&b->memory);
    if (!b->cached && !allocate(g,&r,host,true,&b->memory)) return false;
    CHECK(vkBindBufferMemory(g->dev,b->handle,b->memory,0));
    VkBufferDeviceAddressInfo address = { INIT(BUFFER_DEVICE_ADDRESS_INFO), .buffer=b->handle };
    b->address = vkGetBufferDeviceAddress(g->dev,&address);
    if (!b->address) return false;
    if (g->map_align) {
        // MAP_PLACED only ever replaces the middle of our PROT_NONE VMA.
        size_t page = (size_t)sysconf(_SC_PAGESIZE);
        b->mapped_size = r.size;
        b->reservation = r.size + 2*page + g->map_align;
        void *guard = mmap(NULL,b->reservation,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
        if (guard != MAP_FAILED) {
            b->guard = guard;
            VkMemoryMapPlacedInfoEXT place = { INIT(MEMORY_MAP_PLACED_INFO_EXT),
                .pPlacedAddress = (void *)(uintptr_t)align_up((uintptr_t)guard+page,g->map_align) };
            VkMemoryMapInfo mapping = { INIT(MEMORY_MAP_INFO), .pNext=&place,
                .flags=VK_MEMORY_MAP_PLACED_BIT_EXT, .memory=b->memory, .size=r.size };
            if (vkMapMemory2(g->dev,&mapping,&b->mapped) == VK_SUCCESS) return true;
            munmap(guard,b->reservation);
            b->mapped = b->guard = NULL;
        }
    }
    CHECK(vkMapMemory(g->dev,b->memory,0,VK_WHOLE_SIZE,0,&b->mapped));
    return true;
}

static void drop_buffer(struct pear_gpu *g, struct buffer *b)
{
    if (b->mapped) vkUnmapMemory(g->dev,b->memory);
    // vkUnmapMemory already relinquished the middle mapping. Do not
    // unmap that region again since another thread may already own it.
    if (b->guard) {
        size_t prefix=(uintptr_t)b->mapped-(uintptr_t)b->guard;
        munmap(b->guard,prefix);
        munmap((unsigned char *)b->guard+prefix+b->mapped_size,
               b->reservation-prefix-b->mapped_size);
    }
    vkDestroyBuffer(g->dev,b->handle,NULL);
    vkFreeMemory(g->dev,b->memory,NULL);
    *b = (struct buffer){0};
}

static bool make_heap(struct pear_gpu *g, bool sampler)
{
    const VkPhysicalDeviceDescriptorHeapPropertiesEXT *p = &g->limits;
    struct buffer *b = sampler ? &g->samplers : &g->resources;
    VkBindHeapInfoEXT *binding = sampler ? &g->samp_bind : &g->res_bind;
    VkDeviceSize stride = sampler ? p->samplerDescriptorSize : p->imageDescriptorSize;
    VkDeviceSize alignment = sampler ? p->samplerDescriptorAlignment : p->imageDescriptorAlignment;
    VkDeviceSize base = sampler ? p->samplerHeapAlignment : p->resourceHeapAlignment;
    VkDeviceSize reserved = sampler ? p->minSamplerHeapReservedRange : p->minResourceHeapReservedRange;
    VkDeviceSize max = sampler ? p->maxSamplerHeapSize : p->maxResourceHeapSize;
    if (!stride || !alignment || !base || stride % alignment) return false;
    // Interleaved [sampled, storage] image descriptors at the start. The
    // driver-only tail is outside the entire address range written by us.
    if (!sampler && p->bufferDescriptorAlignment > alignment) alignment = p->bufferDescriptorAlignment;
    VkDeviceSize end = align_up(stride * (sampler ? 1 : 2*HEAP_IMAGES), alignment);
    if (end > max || reserved > max-end ||
        !new_buffer(g,b,end+reserved,VK_BUFFER_USAGE_DESCRIPTOR_HEAP_BIT_EXT,false) ||
        b->address % base || b->address % alignment) return false;
    *binding = (VkBindHeapInfoEXT){ INIT(BIND_HEAP_INFO_EXT),
        .heapRange={b->address,end+reserved}, .reservedRangeOffset=end,.reservedRangeSize=reserved };
    if (sampler) {
        VkSamplerCreateInfo si = { INIT(SAMPLER_CREATE_INFO),
            .magFilter=VK_FILTER_LINEAR,.minFilter=VK_FILTER_LINEAR,
            .addressModeU=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeV=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE };
        VkHostAddressRangeEXT dst = { b->mapped, stride };
        CHECK(g->write_samplers(g->dev,1,&si,&dst));
    }
    return true;
}

// Direct path. Only DRM modifiers explicitly advertised by
// both the compositor and this physical device are eligible. Applications do
// not assume that an implicitly tiled layout can be imported across GPUs.
static bool choose_modifier(struct pear_gpu *g,unsigned w,unsigned h)
{
    VkDrmFormatModifierPropertiesEXT list[256];
    VkDrmFormatModifierPropertiesListEXT props = { INIT(DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT),
        .drmFormatModifierCount=LEN(list),.pDrmFormatModifierProperties=list };
    VkFormatProperties2 fp = { INIT(FORMAT_PROPERTIES_2),.pNext=&props };
    vkGetPhysicalDeviceFormatProperties2(g->physical,rgba,&fp);
    // Preserve Vulkan's preference order within the intersection, with
    // tiled before linear. Dedicated allocations also cover DEDICATED_ONLY.
    for (unsigned pass=0;pass<2;pass++) for (unsigned i=0;i<props.drmFormatModifierCount;i++) {
        uint64_t m=list[i].drmFormatModifier;
        if ((m==DRM_FORMAT_MOD_LINEAR) != (pass==1)) continue;
        unsigned j=0;
        while (j<format_count && formats[j]!=m) ++j;
        if (j==format_count || list[i].drmFormatModifierPlaneCount>4) continue;
        VkPhysicalDeviceExternalImageFormatInfo ex = { INIT(PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO),
            .handleType=VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT };
        VkPhysicalDeviceImageDrmFormatModifierInfoEXT dm = {
            INIT(PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT),.pNext=&ex,.drmFormatModifier=m };
        VkPhysicalDeviceImageFormatInfo2 info = { INIT(PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2),
            .pNext=&dm,.format=rgba,.type=VK_IMAGE_TYPE_2D,.tiling=VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
            .usage=VK_IMAGE_USAGE_STORAGE_BIT };
        VkExternalImageFormatProperties external = { INIT(EXTERNAL_IMAGE_FORMAT_PROPERTIES) };
        VkImageFormatProperties2 result = { INIT(IMAGE_FORMAT_PROPERTIES_2),.pNext=&external };
        if (vkGetPhysicalDeviceImageFormatProperties2(g->physical,&info,&result)!=VK_SUCCESS ||
            !(external.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) ||
            result.imageFormatProperties.maxExtent.width<w || result.imageFormatProperties.maxExtent.height<h) continue;
        g->modifier=m;
        g->planes=list[i].drmFormatModifierPlaneCount;
        fprintf(stderr,"Pear DMA-BUF: ABGR8888 modifier %#llx, %u planes\n",
                (unsigned long long)m,g->planes);
        VkSemaphoreCreateInfo sem = { INIT(SEMAPHORE_CREATE_INFO) };
        CHECK(vkCreateSemaphore(g->dev,&sem,NULL,&g->acquire));
        VkExportSemaphoreCreateInfo se = { INIT(EXPORT_SEMAPHORE_CREATE_INFO),
            .handleTypes=VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT };
        sem.pNext=&se;
        CHECK(vkCreateSemaphore(g->dev,&sem,NULL,&g->present[0]));
        return true;
    }
    fprintf(stderr,"Pear: no common exportable ABGR8888 storage modifier\n");
    return false;
}

static void released(void *p,struct wl_buffer *wl)
{
    (void)wl;
    ((struct exported *)p)->busy=false;
}

static void created(void *p,struct zwp_linux_buffer_params_v1 *params,struct wl_buffer *buffer)
{
    static const struct wl_buffer_listener events = {released};
    struct exported *slot=p;
    slot->buffer=buffer;
    slot->failed=wl_buffer_add_listener(buffer,&events,slot)!=0;
    zwp_linux_buffer_params_v1_destroy(params);
    slot->params=NULL;
}

static void failed(void *p,struct zwp_linux_buffer_params_v1 *params)
{
    struct exported *slot=p;
    slot->failed=true;
    zwp_linux_buffer_params_v1_destroy(params);
    slot->params=NULL;
}

static bool make_export(struct pear_gpu *g,unsigned i)
{
    static const struct zwp_linux_buffer_params_v1_listener events = {created,failed};
    struct image *t=&g->textures[i];
    struct exported *slot=&g->slots[i-OUT];
    VkExternalMemoryImageCreateInfo ex = { INIT(EXTERNAL_MEMORY_IMAGE_CREATE_INFO),
        .handleTypes=VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT };
    VkImageDrmFormatModifierListCreateInfoEXT mods = { INIT(IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT),
        .pNext=&ex,.drmFormatModifierCount=1,.pDrmFormatModifiers=&g->modifier };
    VkImageCreateInfo image = { INIT(IMAGE_CREATE_INFO), .pNext=&mods,.imageType=VK_IMAGE_TYPE_2D,
        .format=rgba,.extent=t->extent,.mipLevels=1,.arrayLayers=1,.samples=VK_SAMPLE_COUNT_1_BIT,
        .tiling=VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,.usage=VK_IMAGE_USAGE_STORAGE_BIT };
    CHECK(vkCreateImage(g->dev,&image,NULL,&t->handle));
    VkMemoryRequirements r;
    vkGetImageMemoryRequirements(g->dev,t->handle,&r);
    if (!r.memoryTypeBits) return false;
    VkMemoryDedicatedAllocateInfo dedicated = { INIT(MEMORY_DEDICATED_ALLOCATE_INFO),.image=t->handle };
    VkExportMemoryAllocateInfo export = { INIT(EXPORT_MEMORY_ALLOCATE_INFO),.pNext=&dedicated,
        .handleTypes=VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT };
    VkMemoryAllocateInfo allocate_info = { INIT(MEMORY_ALLOCATE_INFO),.pNext=&export,.allocationSize=r.size,
        .memoryTypeIndex=(uint32_t)__builtin_ctz(r.memoryTypeBits) };
    CHECK(vkAllocateMemory(g->dev,&allocate_info,NULL,&t->memory));
    CHECK(vkBindImageMemory(g->dev,t->handle,t->memory,0));
    VkMemoryGetFdInfoKHR request = { INIT(MEMORY_GET_FD_INFO_KHR),.memory=t->memory,
        .handleType=VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT };
    CHECK(g->memory_fd(g->dev,&request,&slot->fd));
    slot->params=zwp_linux_dmabuf_v1_create_params(manager);
    if (!slot->params || zwp_linux_buffer_params_v1_add_listener(slot->params,&events,slot)) return false;
    for (unsigned j=0;j<g->planes;j++) {
        VkImageSubresource sub = { .aspectMask=VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT<<j };
        VkSubresourceLayout layout;
        vkGetImageSubresourceLayout(g->dev,t->handle,&sub,&layout);
        if (layout.offset>UINT32_MAX || layout.rowPitch>UINT32_MAX) return false;
        zwp_linux_buffer_params_v1_add(slot->params,slot->fd,j,(uint32_t)layout.offset,
            (uint32_t)layout.rowPitch,(uint32_t)(g->modifier>>32),(uint32_t)g->modifier);
    }
    // Asynchronous create avoids a fatal protocol error on unsupported imports.
    zwp_linux_buffer_params_v1_create(slot->params,(int)t->extent.width,(int)t->extent.height,
                                      DRM_FORMAT_ABGR8888,0);
    return true;
}

static int direct_acquire(struct pear_gpu *g)
{
    for (unsigned i=0;i<DMA_COUNT;i++) {
        struct exported *slot=&g->slots[i];
        if (slot->failed) return -2;
        if (!slot->buffer || slot->busy) continue;
        // wl_buffer.release permits reuse, but the last compositor read can
        // still be queued. Import its reservation fences as a GPU wait.
        struct dma_buf_export_sync_file sync = { .flags=DMA_BUF_SYNC_WRITE };
        if (ioctl(slot->fd,DMA_BUF_IOCTL_EXPORT_SYNC_FILE,&sync)<0) return -2;
        VkImportSemaphoreFdInfoKHR in = { INIT(IMPORT_SEMAPHORE_FD_INFO_KHR),.semaphore=g->acquire,
            .flags=VK_SEMAPHORE_IMPORT_TEMPORARY_BIT,.handleType=VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
            .fd=sync.fd };
        if (g->import_fd(g->dev,&in)!=VK_SUCCESS) { close(sync.fd); return -2; }
        return (int)i;
    }
    return -4;
}

static bool direct_commit(struct pear_gpu *g,unsigned index)
{
    // Translate Vulkan explicit sync into a reservation fence for the
    // standard linux-dmabuf protocol before handing off the image.
    struct exported *slot=&g->slots[index];
    VkSemaphoreGetFdInfoKHR out = { INIT(SEMAPHORE_GET_FD_INFO_KHR),.semaphore=g->present[0],
        .handleType=VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT };
    int fd;
    CHECK(g->semaphore_fd(g->dev,&out,&fd));
    if (fd>=0) {
        struct dma_buf_import_sync_file sync = { .flags=DMA_BUF_SYNC_WRITE,.fd=fd };
        int rc=ioctl(slot->fd,DMA_BUF_IOCTL_IMPORT_SYNC_FILE,&sync);
        close(fd);
        if (rc<0) return false;
    }
    slot->busy=true;
    wl_surface_attach(g->direct,slot->buffer,0,0);
    wl_surface_damage(g->direct,0,0,INT32_MAX,INT32_MAX);
    wl_surface_commit(g->direct);
    return true;
}

static void ownership(struct pear_gpu *g, unsigned index, bool acquire)
{
    VkImageMemoryBarrier b = { INIT(IMAGE_MEMORY_BARRIER),.image=g->textures[OUT+index].handle,
        .srcQueueFamilyIndex=acquire ? VK_QUEUE_FAMILY_FOREIGN_EXT : g->family,
        .dstQueueFamilyIndex=acquire ? g->family : VK_QUEUE_FAMILY_FOREIGN_EXT,
        .srcAccessMask=acquire ? 0 : VK_ACCESS_SHADER_WRITE_BIT,
        .dstAccessMask=acquire ? VK_ACCESS_SHADER_WRITE_BIT : 0,
        .oldLayout=acquire ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL,
        .newLayout=VK_IMAGE_LAYOUT_GENERAL,.subresourceRange=color };
    vkCmdPipelineBarrier(g->cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0,0,NULL,0,NULL,1,&b);
}

// Write heap slot's [sampled, storage] descriptor pair; outputs need only
// the storage one.
static bool describe(struct pear_gpu *g, VkImage image, unsigned slot, bool sampled)
{
    VkImageViewCreateInfo view = { INIT(IMAGE_VIEW_CREATE_INFO), .image=image,
        .viewType=VK_IMAGE_VIEW_TYPE_2D, .format=rgba, .subresourceRange=color };
    VkImageDescriptorInfoEXT img = { INIT(IMAGE_DESCRIPTOR_INFO_EXT),
        .pView=&view, .layout=VK_IMAGE_LAYOUT_GENERAL };
    for (unsigned kind=!sampled;kind<2;kind++) {
        VkResourceDescriptorInfoEXT desc = { INIT(RESOURCE_DESCRIPTOR_INFO_EXT),
            .type = kind ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
            .data.pImage = &img };
        size_t stride = g->limits.imageDescriptorSize;
        size_t offset = (2*slot+kind)*stride;
        if (offset+stride > g->res_bind.reservedRangeOffset) return false;
        VkHostAddressRangeEXT dst = { (unsigned char *)g->resources.mapped + offset, stride };
        CHECK(g->write_resources(g->dev,1,&desc,&dst));
    }
    return true;
}

static bool make_texture(struct pear_gpu *g, unsigned i, unsigned w, unsigned h)
{
    struct image *t = &g->textures[i];
    t->extent = (VkExtent3D){w,h,1};
    if (i>=OUT && g->direct) {
        if (!make_export(g,i)) return false;
    } else {
        VkImageCreateInfo info = { INIT(IMAGE_CREATE_INFO), .imageType = VK_IMAGE_TYPE_2D,
            .format = rgba, .extent=t->extent, .mipLevels=1,.arrayLayers=1,.samples=VK_SAMPLE_COUNT_1_BIT,
            .usage=VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                (i==OUT ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0) |
                ((i==BG || i==OLD_LIGHT) ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : 0) };
        CHECK(vkCreateImage(g->dev,&info,NULL,&t->handle));
        VkMemoryRequirements r;
        vkGetImageMemoryRequirements(g->dev,t->handle,&r);
        if (!allocate(g,&r,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,false,&t->memory)) return false;
        CHECK(vkBindImageMemory(g->dev,t->handle,t->memory,0));
    }
    return describe(g,t->handle,i,i<OUT);
}

static bool pipeline(struct pear_gpu *g, const void *code, size_t len, VkPipeline *out)
{
    VkShaderModule module;
    VkShaderModuleCreateInfo shader = { INIT(SHADER_MODULE_CREATE_INFO),
        .codeSize=len, .pCode=code };
    CHECK(vkCreateShaderModule(g->dev,&shader,NULL,&module));
    VkPipelineCreateFlags2CreateInfo flags = { INIT(PIPELINE_CREATE_FLAGS_2_CREATE_INFO),
        .flags=VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT |
               (out==&g->blur ? VK_PIPELINE_CREATE_2_DISPATCH_BASE_BIT : 0) };
    VkComputePipelineCreateInfo compute = { INIT(COMPUTE_PIPELINE_CREATE_INFO), .pNext=&flags,
        .stage={ INIT(PIPELINE_SHADER_STAGE_CREATE_INFO), .stage=VK_SHADER_STAGE_COMPUTE_BIT,
            .module=module, .pName="main" } };
    VkResult r = vkCreateComputePipelines(g->dev,VK_NULL_HANDLE,1,&compute,NULL,out);
    vkDestroyShaderModule(g->dev,module,NULL);
    CHECK(r);
    return true;
}

static bool initialize(struct pear_gpu *g)
{
#define LOAD(member,fn) do { g->member = (PFN_##fn)vkGetDeviceProcAddr(g->dev,#fn); \
    if (!g->member) return false; } while (0)
    LOAD(write_resources,vkWriteResourceDescriptorsEXT);
    LOAD(write_samplers,vkWriteSamplerDescriptorsEXT);
    LOAD(bind_resources,vkCmdBindResourceHeapEXT);
    LOAD(bind_samplers,vkCmdBindSamplerHeapEXT);
    LOAD(push,vkCmdPushDataEXT);
    LOAD(fence_fd,vkGetFenceFdKHR);
    if (g->direct) {
        LOAD(memory_fd,vkGetMemoryFdKHR);
        LOAD(semaphore_fd,vkGetSemaphoreFdKHR);
        LOAD(import_fd,vkImportSemaphoreFdKHR);
    }
#undef LOAD
    VkCommandPoolCreateInfo cp = { INIT(COMMAND_POOL_CREATE_INFO),
        .queueFamilyIndex=g->family,.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
    CHECK(vkCreateCommandPool(g->dev,&cp,NULL,&g->pool));
    VkCommandBufferAllocateInfo cmd = { INIT(COMMAND_BUFFER_ALLOCATE_INFO),
        .commandPool=g->pool,.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY,.commandBufferCount=1 };
    CHECK(vkAllocateCommandBuffers(g->dev,&cmd,&g->cmd));
    VkExportFenceCreateInfo ex = { INIT(EXPORT_FENCE_CREATE_INFO),
        .handleTypes = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT };
    VkFenceCreateInfo fi = { INIT(FENCE_CREATE_INFO), .pNext=&ex };
    CHECK(vkCreateFence(g->dev,&fi,NULL,&g->fence));
    VkSemaphoreTypeCreateInfo type = { INIT(SEMAPHORE_TYPE_CREATE_INFO),
        .semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE };
    VkSemaphoreCreateInfo sem = { INIT(SEMAPHORE_CREATE_INFO), .pNext=&type };
    CHECK(vkCreateSemaphore(g->dev,&sem,NULL,&g->timeline));
    return make_heap(g,true) && make_heap(g,false) &&
        pipeline(g,blur_spv,sizeof blur_spv,&g->blur) &&
        pipeline(g,glass_spv,sizeof glass_spv,&g->glass);
}

static void drop_device(struct pear_gpu *g);

// Adapt the retry loop from Avernella's src/render/vk_ctx.c. Only startup
// tries every class. During a switch the working device is the fallback.
static bool select_device(struct pear_gpu *g,const char *device,unsigned w,unsigned h,
                          enum gpu_source target)
{
    VkPhysicalDevice found[32];
    struct gpu_adapter adapters[LEN(found)];
    uint32_t n=LEN(found);
    CHECK(vkEnumeratePhysicalDevices(g->instance,&n,found));
    bool pinned=device && *device, integrated=false, discrete=false;
    for (uint32_t i=0;i<n;i++) {
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(found[i],&props);
        bool igpu=props.deviceType==VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
        bool dgpu=props.deviceType==VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
        integrated|=igpu;
        discrete|=dgpu;
        adapters[i]=(struct gpu_adapter){found[i],props.deviceType,props.vendorID};
        if ((target==GPU_BATTERY && !igpu) || (target==GPU_MAINS && !dgpu))
            adapters[i].gpu=VK_NULL_HANDLE;
    }
    g->hybrid=!pinned && integrated && discrete;
    enum gpu_source source=target;
    if (g->hybrid && source==GPU_UNKNOWN) source=gpu_power_read();
    const struct pear_gpu initial=*g;
    struct gpu_adapter *adapter;
    while ((adapter=gpu_preferred_adapter(adapters,n,source,pinned))) {
        if (device_open(g,adapter->gpu,device)) {
            // Prepare a replacement without claiming the window. Its current
            // renderer can keep presenting until both pipelines are ready.
            if (initialize(g) && (target!=GPU_UNKNOWN || gpu_resize(g,w,h))) return true;
            drop_device(g);
        }
        *g=initial;
        adapter->gpu=VK_NULL_HANDLE;
    }
    if (target==GPU_UNKNOWN)
        fprintf(stderr,"Pear needs Vulkan 1.4.340, descriptor heaps, untyped pointers and sync_file export\n");
    return false;
}

static struct pear_gpu *open_renderer(struct wl_display *display,struct wl_surface *surface,
                                      const char *device,unsigned w,unsigned h,enum gpu_source target)
{
    if ((display==NULL) != (surface==NULL)) return NULL;
    struct pear_gpu *g = mmap(NULL,sizeof *g,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    if (g==MAP_FAILED) return NULL;
    g->fill=1.f;
    g->optics=(struct glass_optics){
        .refraction=1.f, .dispersion=-1.f, .specular=1.f, .fresnel=1.f,
        .key_x=0.f, .key_y=-1.f, .saturation=1.f, .outer_catch=-1.f,
        .shadow=0.f, .caustic=0.f, .rim_width=1.f, .magnify=0.f,
        .kf_m0={0.97120714f, -0.16421387f, -0.016494242f, 0.12749985f},
        .kf_m1={-0.048786223f, 0.85587746f, -0.016592238f, 0.12749985f},
        .kf_m2={-0.048844453f, -0.1640854f, 1.0034289f, 0.12749985f},
        .kf_lobe0={1.0f, 0.17364818f, 0.0f, 0.75f},
        .kf_lobe1={8.0f, 0.6156615f, 11.333333f, 0.0f} };
    gpu_glass(g,2,100,100,1);
    for (unsigned i=0;i<DMA_COUNT;i++) g->slots[i].fd=-1;
    if (request_direct && display) {
        if (target==GPU_UNKNOWN && (!manager || !format_count)) {
            fprintf(stderr,"Pear: no explicit ABGR8888 compositor modifiers available\n");
            gpu_close(g);
            return NULL;
        }
        g->direct=surface;
    }
    if (!instance_open(g,display,surface) || !select_device(g,device,w,h,target)) {
        gpu_close(g);
        return NULL;
    }
    return g;
}

struct pear_gpu *gpu_open(struct wl_display *display,struct wl_surface *surface,const char *device,
                          unsigned w,unsigned h)
{
    return open_renderer(display,surface,device,w,h,GPU_UNKNOWN);
}

bool gpu_hybrid(const struct pear_gpu *g)
{
    return g && g->hybrid;
}

bool gpu_integrated(const struct pear_gpu *g)
{
    return g && g->integrated;
}

struct pear_gpu *gpu_prepare_switch(struct wl_display *display,struct wl_surface *surface,bool battery)
{
    return open_renderer(display,surface,NULL,0,0,battery ? GPU_BATTERY : GPU_MAINS);
}

// Like Avernella's ui_gpu_suspend/resume, retain the native window while
// replacing the renderer. Vulkan permits only one live swapchain per
// window. Keep the original device until the new one can present, so a
// failed allocation can rebuild the old chain via the normal resize path.
bool gpu_switch(struct pear_gpu **current,struct pear_gpu *next,unsigned w,unsigned h)
{
    struct pear_gpu *old=*current;
    if (old->chain) {
        CHECK(vkDeviceWaitIdle(old->dev));
        vkDestroySwapchainKHR(old->dev,old->chain,NULL);
        old->chain=VK_NULL_HANDLE;
        old->recreate=true;
    }
    if (!gpu_resize(next,w,h)) return false;
    *current=next;
    gpu_close(old);
    return true;
}

static void drop_size(struct pear_gpu *g)
{
    g->valid=g->painted=g->recreate=g->blurred=g->storage=false;
    for (unsigned i=0;i<DMA_COUNT;i++) {
        struct exported *slot = &g->slots[i];
        if (slot->params) zwp_linux_buffer_params_v1_destroy(slot->params);
        if (slot->buffer) wl_buffer_destroy(slot->buffer);
        if (slot->fd>=0) close(slot->fd);
        *slot = (struct exported){.fd=-1};
    }
    vkDestroySemaphore(g->dev,g->acquire,NULL);
    g->acquire=VK_NULL_HANDLE;
    for (unsigned i=0;i<MAX_SWAP;i++) {
        vkDestroySemaphore(g->dev,g->present[i],NULL);
        g->present[i]=VK_NULL_HANDLE;
    }
    if (g->chain) vkDestroySwapchainKHR(g->dev,g->chain,NULL);
    g->chain=VK_NULL_HANDLE;
    for (unsigned i=0;i<N_IMAGES;i++) {
        struct image *t=&g->textures[i];
        vkDestroyImage(g->dev,t->handle,NULL);
        vkFreeMemory(g->dev,t->memory,NULL);
        *t=(struct image){0};
    }
    g->staged=0;
}

void gpu_info_summary(const struct pear_gpu *g, char *out, size_t cap) {
    if (!out || !cap) return;
    if (!g) {
        snprintf(out, cap, "CPU legacy renderer (no Vulkan device)");
        return;
    }
    snprintf(out, cap, "%s · driver %s · VK_EXT_descriptor_heap: %s · %s queue",
             g->device_name[0] ? g->device_name : "Vulkan GPU",
             g->driver_text[0] ? g->driver_text : "unknown",
             g->descriptor_heap_ok ? "enabled" : "unavailable",
             g->blits ? "graphics" : "async compute");
}

static void drop_device(struct pear_gpu *g)
{
    vkDeviceWaitIdle(g->dev);
    vkDestroyCommandPool(g->dev,g->pool,NULL);
    drop_size(g);
    drop_buffer(g,&g->staging);
    vkDestroyPipeline(g->dev,g->glass,NULL);
    vkDestroyPipeline(g->dev,g->blur,NULL);
    vkDestroySemaphore(g->dev,g->timeline,NULL);
    vkDestroyFence(g->dev,g->fence,NULL);
    drop_buffer(g,&g->resources);
    drop_buffer(g,&g->samplers);
    vkDestroyDevice(g->dev,NULL);
}

void gpu_close(struct pear_gpu *g)
{
    if (!g) return;
    if (g->dev) drop_device(g);
    if (g->surface) vkDestroySurfaceKHR(g->instance,g->surface,NULL);
    if (g->instance) vkDestroyInstance(g->instance,NULL);
    munmap(g,sizeof *g);
}

static unsigned clamp_u(unsigned x, unsigned lo, unsigned hi)
{
    return x<lo ? lo : x>hi ? hi : x;
}

void gpu_glass(struct pear_gpu *g,unsigned look,unsigned diffusion,unsigned intensity,unsigned scale)
{
    if (!g) return;
    struct glass_material m=glass_material(look,diffusion,intensity,scale);
    if (m.spread!=g->material.spread) {
        g->blurred=false;
        g->staged=0;
    }
    g->material=m;
}

void gpu_glass_optics(struct pear_gpu *g,const struct glass_optics *o)
{
    if (!g || !o) return;
    g->optics=*o;
}

bool gpu_translucency(struct pear_gpu *g,unsigned opacity)
{
    if (!g) return false;
    g->fill=clamp_u(opacity,0,100)*.01f;
    return !g->surface || g->premultiplied;
}

static bool make_chain(struct pear_gpu *g,unsigned w,unsigned h)
{
    VkSurfaceCapabilitiesKHR caps;
    VkSurfaceFormatKHR formats[256];
    uint32_t n=LEN(formats);
    CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g->physical,g->surface,&caps));
    CHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(g->physical,g->surface,&n,formats));
    // The glass pass can write an RGBA swapchain image itself; otherwise it
    // renders offscreen and the result is blitted into the swapchain.
    VkFormatProperties fmt;
    vkGetPhysicalDeviceFormatProperties(g->physical,rgba,&fmt);
    bool store=(caps.supportedUsageFlags & VK_IMAGE_USAGE_STORAGE_BIT) &&
               (fmt.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
    uint32_t i, pick=n;
    for (i=0;i<n;i++) {
        // Inputs already contain display-referred sRGB values.
        if ((formats[i].format != VK_FORMAT_B8G8R8A8_UNORM && formats[i].format != rgba) ||
            formats[i].colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) continue;
        if (pick==n || (store && formats[i].format==rgba)) pick=i;
    }
    if (pick==n) return false;
    i=pick;
    g->viewport = caps.currentExtent;
    if (caps.currentExtent.width == UINT32_MAX)
        g->viewport = (VkExtent2D){
            clamp_u(w,caps.minImageExtent.width,caps.maxImageExtent.width),
            clamp_u(h,caps.minImageExtent.height,caps.maxImageExtent.height) };
    if (!g->viewport.width || !g->viewport.height) return false;
    g->storage = store && formats[i].format==rgba && !getenv("PEAR_GPU_BLIT") &&
                 g->viewport.width==w && g->viewport.height==h;
    if (!g->storage && !g->blits) {
        fprintf(stderr,"Pear GPU: the compute queue cannot blit to this swapchain\n");
        return false;
    }
    if (!g->storage) {
        vkGetPhysicalDeviceFormatProperties(g->physical,formats[i].format,&fmt);
        if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
            !(fmt.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT)) return false;
    }
    // Always request premultiplied presentation if offered so the window
    // opacity slider never forces swapchain rebuilds while dragging.
    g->premultiplied=(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR)!=0;
    // Frame callbacks already pace every draw. FIFO makes the driver throttle
    // again on top of them, which on Mesa's Wayland WSI held each frame back
    // by several refreshes. MAILBOX presents on the next compositor repaint
    // and never tears; a third image lets it accept a frame at any time.
    VkPresentModeKHR modes[16], mode=VK_PRESENT_MODE_FIFO_KHR;
    uint32_t mode_count=LEN(modes);
    VkResult listed=vkGetPhysicalDeviceSurfacePresentModesKHR(g->physical,g->surface,&mode_count,modes);
    if (listed==VK_SUCCESS || listed==VK_INCOMPLETE)
        for (uint32_t m=0;m<mode_count;m++) if (modes[m]==VK_PRESENT_MODE_MAILBOX_KHR) mode=modes[m];
    uint32_t images=caps.minImageCount;
    if (mode==VK_PRESENT_MODE_MAILBOX_KHR && images<3) images=3;
    if (caps.maxImageCount && images>caps.maxImageCount) images=caps.maxImageCount;
    if (images>MAX_SWAP) images=MAX_SWAP;
    VkSwapchainCreateInfoKHR sc = { INIT(SWAPCHAIN_CREATE_INFO_KHR),
        .surface=g->surface,.minImageCount=images,
        .imageFormat=formats[i].format, .imageColorSpace=formats[i].colorSpace,
        .imageExtent=g->viewport, .imageArrayLayers=1,
        .imageUsage=g->storage ? VK_IMAGE_USAGE_STORAGE_BIT : VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .preTransform=caps.currentTransform,
        .compositeAlpha=g->premultiplied ? VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR :
            caps.supportedCompositeAlpha & (0u-caps.supportedCompositeAlpha),
        .presentMode=mode,.clipped=VK_TRUE };
    VkSwapchainKHR chain;
    CHECK(vkCreateSwapchainKHR(g->dev,&sc,NULL,&chain));
    g->chain=chain;
    g->views=MAX_SWAP;
    CHECK(vkGetSwapchainImagesKHR(g->dev,g->chain,&g->views,g->swap));
    for (i=0;g->storage && i<g->views;i++)
        if (!describe(g,g->swap[i],N_IMAGES+i,false)) return false;
    VkSemaphoreCreateInfo info = { INIT(SEMAPHORE_CREATE_INFO) };
    CHECK(vkCreateSemaphore(g->dev,&info,NULL,&g->acquire));
    // A present wait semaphore can only safely be reused once that particular
    // swapchain image has been acquired again, even if a frame fence fired.
    for (i=0;i<g->views;i++) CHECK(vkCreateSemaphore(g->dev,&info,NULL,&g->present[i]));
    return true;
}

static unsigned groups(unsigned pixels) { return (pixels+LENS_GROUP-1)/LENS_GROUP; }

bool gpu_resize(struct pear_gpu *g,unsigned w,unsigned h)
{
    if (!g || !w || !h || w>MAX_EDGE || h>MAX_EDGE || (uint64_t)w*h > MAX_PIXELS) return false;
    VkExtent3D previous=g->textures[BG].extent;
    if (g->valid && previous.width==w && previous.height==h && !g->recreate) return true;
    // Synchronous teardown is restricted to resize and shutdown.
    if (g->serial) CHECK(vkDeviceWaitIdle(g->dev));
    CHECK(vkResetCommandPool(g->dev,g->pool,0));
    drop_size(g);
    if (g->direct && !choose_modifier(g,w,h)) return false;
    if (g->surface && !make_chain(g,w,h)) return false;
    // Keep the overlay after the lens address. A backwards offset encoded
    // as an unsigned index can be zero-extended to an invalid device address.
    g->lens_offset = align_up((uint64_t)w*h*4,64);
    size_t masks=(groups(w)+groups(h))*sizeof(uint32_t);
    g->light_ready=false;
    g->light_offset=align_up(g->lens_offset + MAX_LENSES*sizeof(struct lens) + sizeof(struct glass_optics) + masks,64);
    // Prefer cached host memory: the overlay is then drawn straight into the
    // upload plane and never copied. The GPU snoops it on integrated parts.
    // The device is idle and a full upload is required after resize.
    // Retain the host mapping only when the spare space is bounded.
    g->overlay_offset=g->light_offset + FADE_SIDE*FADE_SIDE*4;
    size_t needed=g->overlay_offset+g->lens_offset;
    if (g->staging_size < needed || g->staging_size - needed > GLASS_SLACK) {
        drop_buffer(g,&g->staging);
        g->staging_size=0;
        size_t capacity=glass_capacity(needed);
        if (!new_buffer(g,&g->staging,capacity,
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            true) || (g->staging.address & 15)) return false;
        g->staging_size=capacity;
    }
    // Writing swapchain images directly leaves no use for an offscreen output.
    g->textures[OUT].extent = (VkExtent3D){w,h,1};
    for (unsigned i=0;i<(g->direct ? N_IMAGES : g->storage ? OUT : OUT+1);i++) {
        if (i==OLD_LIGHT) {
            if (!make_texture(g,i,FADE_SIDE,FADE_SIDE)) return false;
            continue;
        }
        unsigned scale = (i>=HALF && i<=EIGHTH) ? 1u<<(i-HALF+1) : 1;
        if (!make_texture(g,i,(w+scale-1)/scale,(h+scale-1)/scale)) return false;
    }
    g->valid=true;
    return true;
}

static void transition(struct pear_gpu *g,VkImage image,VkImageLayout before,VkImageLayout after,
                       VkPipelineStageFlags from, VkAccessFlags src,
                       VkPipelineStageFlags to, VkAccessFlags dst)
{
    VkImageMemoryBarrier bar = { INIT(IMAGE_MEMORY_BARRIER),
        .srcAccessMask=src,.dstAccessMask=dst,.oldLayout=before,.newLayout=after,
        .srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,
        .image=image,.subresourceRange=color };
    vkCmdPipelineBarrier(g->cmd,from,to,0,0,NULL,0,NULL,1,&bar);
}

// The glass pass reads the overlay from the upload plane. One drawn in place
// is already there. Otherwise copy the changed rows to their own place in
// the plane, which keeps every other pixel from earlier frames. Do all
// clipping before subtraction or pointer arithmetic, even when the expanded
// bounds are close to INT32_MIN or INT32_MAX.
static void stage_ui(struct pear_gpu *g, const uint32_t *overlay, const int32_t region[4])
{
    uint32_t *plane = (uint32_t *)((unsigned char *)g->staging.mapped + g->overlay_offset);
    if (overlay == plane) return;
    VkExtent3D size = g->textures[OUT].extent;
    size_t x0=0, y0=0, w=size.width, h=size.height;
    if (region) {
        int32_t l=region[0]<0 ? 0 : region[0];
        int32_t t=region[1]<0 ? 0 : region[1];
        int32_t r=region[2]>(int32_t)size.width ? (int32_t)size.width : region[2];
        int32_t b=region[3]>(int32_t)size.height ? (int32_t)size.height : region[3];
        if (r<=l || b<=t) return;
        x0=(size_t)l; y0=(size_t)t; w=(size_t)(r-l); h=(size_t)(b-t);
    }
    size_t start=y0*size.width+x0;
    // Staging memory is write-combined: several cores fill it faster.
    if (w==size.width) raster_copy(plane+start,overlay+start,w*h*sizeof *overlay);
    else for (size_t y=0;y<h;y++)
        memcpy(plane+start+y*size.width,overlay+start+y*size.width,w*sizeof *overlay);
}

// Intersect one horizontal and one vertical bitset per workgroup. Even on a
// 4K display these take less than 3 KiB. The half-pixel fringe deliberately
// overestimates coverage; the shader still evaluates each pixel exactly.
static void mask_span(uint32_t *mask,unsigned size,float center,float half,float pad,uint32_t bit)
{
    float lo=center-half-.5f-pad, hi=center+half+.5f+pad;
    if (!(lo<size && hi>0.f)) return;
    unsigned first=lo>0.f ? (unsigned)lo/LENS_GROUP : 0;
    unsigned end=hi<size ? (unsigned)hi/LENS_GROUP+1 : groups(size);
    for (unsigned j=first;j<end;j++) mask[j]|=bit;
}

static unsigned tiles(unsigned pixels) { return (pixels+TILE-1)/TILE; }

// Only the color bleed samples SOFT away from the current pixel. The
// shader caps its displacement at half the smaller half-extent, scaled
// by .65. Also cover the antialiased edge and the bilinear neighbour.
static bool request_soft(struct pear_gpu *g,VkExtent3D size,const struct lens *s)
{
    float softness=s->hw>2.f*s->hh ? g->material.dock_softness : g->material.softness;
    if (softness<=.00001f) return false;
    float half=s->hw<s->hh ? s->hw : s->hh;
    float halo=.325f*half+2.f;
    float l=s->cx-s->hw-halo, r=s->cx+s->hw+halo;
    float t=s->cy-s->hh-halo, b=s->cy+s->hh+halo;
    if (!(l<size.width && t<size.height && r>0 && b>0)) return false;
    unsigned cols=tiles(size.width), x0=l>0 ? (unsigned)l/TILE : 0, y0=t>0 ? (unsigned)t/TILE : 0;
    unsigned end=r<size.width ? (unsigned)r/TILE+1 : cols;
    unsigned bottom=b<size.height ? (unsigned)b/TILE+1 : tiles(size.height);
    bool pending=false;
    for (unsigned y=y0;y<bottom;y++)
        for (unsigned x=x0;x<end;x++) {
            unsigned char *cell=g->soft+y*cols+x;
            if (*cell==MISSING) {
                *cell=REQUESTED;
                pending=true;
            }
        }
    return pending;
}

static bool stage_lenses(struct pear_gpu *g,const struct lens *lenses,unsigned count)
{
    VkExtent3D size=g->textures[OUT].extent;
    unsigned char *dst=(unsigned char *)g->staging.mapped+g->lens_offset;
    // Never read back the possibly write-combined mapping to compare it.
    if (g->staged==count &&
        !memcmp(g->panes,lenses,count*sizeof *lenses) &&
        !memcmp(&g->staged_material,&g->material,sizeof g->material) &&
        !memcmp(&g->staged_optics,&g->optics,sizeof g->optics)) return false;
    g->staged=count<=MASKED_LENSES ? count : 0;
    memcpy(g->panes,lenses,g->staged*sizeof *lenses);
    g->staged_material=g->material;
    g->staged_optics=g->optics;
    if (!g->blurred) memset(g->soft,MISSING,tiles(size.width)*tiles(size.height));
    uint32_t mask[2*MAX_EDGE/LENS_GROUP];
    unsigned cols=groups(size.width);
    size_t bytes=(cols+groups(size.height))*sizeof *mask;
    memset(mask,0,bytes);
    float pad = g->optics.shadow > .0001f ? 16.f * g->material.scale * g->optics.shadow + 1.f : 0.f;
    bool pending=false;
    for (unsigned i=0;i<count;i++) {
        const struct lens *s=lenses+i;
        // Slots past the bitset are visited unconditionally by the shader.
        if (i<MASKED_LENSES) {
            if (s->opacity<=0.f) continue;
            mask_span(mask,size.width,s->cx,s->hw,pad,1u<<i);
            mask_span(mask+cols,size.height,s->cy,s->hh,pad,1u<<i);
        }
        pending|=request_soft(g,size,s);
    }
    memcpy(dst,lenses,count*sizeof *lenses);
    memcpy(dst+MAX_LENSES*sizeof *lenses,&g->optics,sizeof g->optics);
    memcpy(dst+MAX_LENSES*sizeof *lenses+sizeof g->optics,mask,bytes);
    return pending;
}

static void upload(struct pear_gpu *g,bool changed,bool blur)
{
    for (unsigned i=0;i<(g->direct || g->storage ? OUT : OUT+1);i++) {
        if ((i==BG && !changed) || (i>=HALF && i<=SOFT && !blur)) continue;
        struct image *t=&g->textures[i];
        if (i==OLD_LIGHT && (!changed || !g->light_ready)) continue;
        if (i==BG || i==OLD_LIGHT) {
            transition(g,t->handle,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,0,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_WRITE_BIT);
            VkBufferImageCopy bg = { .bufferOffset=i==OLD_LIGHT ? g->light_offset : 0,
                .imageSubresource=layer,.imageExtent=t->extent };
            vkCmdCopyBufferToImage(g->cmd,g->staging.handle,t->handle,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&bg);
            transition(g,t->handle,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_GENERAL,
                VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT);
        } else {
            transition(g,t->handle,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_GENERAL,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,0,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_WRITE_BIT);
        }
    }
}

// Combine adjacent requested tiles into disjoint rectangles. DispatchBase
// preserves global invocation coordinates and the full-size sampling grid.
static void reconstruct(struct pear_gpu *g,VkExtent3D size)
{
    unsigned cols=tiles(size.width),rows=tiles(size.height);
    for (unsigned y=0;y<rows;y++) {
        unsigned char *line=g->soft+y*cols;
        for (unsigned x=0;x<cols;) {
            if (line[x]!=REQUESTED) { ++x; continue; }
            unsigned start=x++;
            while (x<cols && line[x]==REQUESTED) ++x;
            unsigned end=y+1;
            while (end<rows && !memcmp(line+start,g->soft+end*cols+start,x-start)) ++end;
            for (unsigned j=y;j<end;j++) memset(g->soft+j*cols+start,READY,x-start);
            vkCmdDispatchBase(g->cmd,start*TILE_GROUPS,y*TILE_GROUPS,0,
                              (x-start)*TILE_GROUPS,(end-y)*TILE_GROUPS,1);
        }
    }
}

static void dispatch(struct pear_gpu *g,unsigned src,unsigned dst,unsigned mode,unsigned count)
{
    // Output slots past OUT (exported or swapchain images) share its size.
    VkExtent3D in=g->textures[src].extent, out=g->textures[dst<OUT ? dst : OUT].extent;
    // The overlay word is the byte offset from the lens records.
    struct push args = {
        .src=2*src, .dst=2*dst+1, .overlay=(uint32_t)(g->overlay_offset-g->lens_offset), .sampler_index=0,
        .width=out.width, .height=out.height, .mode=mode, .count=count,
        .dx=1.f/(float)in.width,.dy=1.f/(float)in.height,.radius=mode ? g->material.spread : 1.f,
        .lenses=g->staging.address + g->lens_offset };
    if (dst>=OUT) {
        // Glass uses fixed descriptors for the backdrop and previous light.
        // Pass the mix in the blur pipeline's otherwise unused mode word.
        _Static_assert(BG==0 && OLD_LIGHT==1,"glass backdrop descriptor ABI");
        memcpy(&args.mode,&g->fade,sizeof g->fade);
        args.dx=g->material.softness;
        args.dy=g->material.dock_softness;
        args.radius=g->material.strength;
        args.scale=g->material.look;
        const float surface[2]={!g->surface || g->premultiplied ? g->fill : 1.f,g->material.scale};
        memcpy(&args.pad,surface,sizeof surface);
    }
    _Alignas(16) struct push packet;
    pear_pack_push(&packet,&args);
    VkPushDataInfoEXT push = { INIT(PUSH_DATA_INFO_EXT),.data={&packet,sizeof packet} };
    g->push(g->cmd,&push);
    if (dst==SOFT) reconstruct(g,out);
    else vkCmdDispatch(g->cmd,groups(out.width),groups(out.height),1);
    if (dst<OUT) {
        // The up path reuses level storage after all previous reads.
        VkMemoryBarrier bar = { INIT(MEMORY_BARRIER),.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT,
            .dstAccessMask=VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT };
        vkCmdPipelineBarrier(g->cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&bar,0,NULL,0,NULL);
    }
}

static void finish(struct pear_gpu *g, unsigned index)
{
    if (g->storage) {
        transition(g,g->swap[index],VK_IMAGE_LAYOUT_GENERAL,VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,0);
        return;
    }
    struct image *t=&g->textures[OUT];
    transition(g,t->handle,VK_IMAGE_LAYOUT_GENERAL,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_WRITE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_READ_BIT);
    if (!g->surface) {
        // Only offscreen operation reads pixels back. Reuse the upload plane
        // after both input transfers, instead of a third host allocation.
        VkBufferImageCopy copy = { .imageSubresource=layer,.imageExtent=t->extent };
        vkCmdCopyImageToBuffer(g->cmd,t->handle,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            g->staging.handle,1,&copy);
        VkMemoryBarrier bar = { INIT(MEMORY_BARRIER),.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask=VK_ACCESS_HOST_READ_BIT };
        vkCmdPipelineBarrier(g->cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,
            0,1,&bar,0,NULL,0,NULL);
        return;
    }
    VkImage image=g->swap[index];
    transition(g,image,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_PIPELINE_STAGE_TRANSFER_BIT,0,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_WRITE_BIT);
    VkImageBlit blit={
        .srcSubresource=layer,.srcOffsets[1]={(int32_t)t->extent.width,(int32_t)t->extent.height,1},
        .dstSubresource=layer,.dstOffsets[1]={(int32_t)g->viewport.width,(int32_t)g->viewport.height,1} };
    vkCmdBlitImage(g->cmd,t->handle,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&blit,VK_FILTER_NEAREST);
    transition(g,image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,0);
}

static bool record(struct pear_gpu *g,unsigned index,unsigned count,bool changed,bool pending)
{
    CHECK(vkResetCommandBuffer(g->cmd,0));
    VkCommandBufferBeginInfo begin = { INIT(COMMAND_BUFFER_BEGIN_INFO),
        .flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    CHECK(vkBeginCommandBuffer(g->cmd,&begin));
    // Playback progress, hover and text changes update only the overlay.
    // Keep the background and pyramid entirely device-resident.
    upload(g,changed,pending && !g->blurred);
    g->bind_resources(g->cmd,&g->res_bind);
    g->bind_samplers(g->cmd,&g->samp_bind);
    if (pending) {
        vkCmdBindPipeline(g->cmd,VK_PIPELINE_BIND_POINT_COMPUTE,g->blur);
        if (!g->blurred) {
            dispatch(g,BG,HALF,0,0);
            dispatch(g,HALF,QUARTER,0,0);
            dispatch(g,QUARTER,EIGHTH,0,0);
            dispatch(g,EIGHTH,QUARTER,1,0);
            dispatch(g,QUARTER,HALF,1,0);
        }
        dispatch(g,HALF,SOFT,1,0);
    }
    vkCmdBindPipeline(g->cmd,VK_PIPELINE_BIND_POINT_COMPUTE,g->glass);
    if (g->direct) ownership(g,index,true);
    // The acquire semaphore wait covers compute work: chain the layout
    // change after it.
    else if (g->storage)
        transition(g,g->swap[index],VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_WRITE_BIT);
    unsigned out=g->direct ? OUT+index : g->storage ? N_IMAGES+index : OUT;
    dispatch(g,pending || g->blurred ? SOFT : BG,out,0,count);
    if (g->direct) ownership(g,index,false);
    else finish(g,index);
    CHECK(vkEndCommandBuffer(g->cmd));
    return true;
}

static bool submit(struct pear_gpu *g,unsigned index)
{
    VkPipelineStageFlags stage = g->direct ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT :
        g->storage ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSemaphore signals[] = { g->timeline,g->present[g->direct ? 0 : index] };
    uint64_t values[] = { g->serial+1,0 };
    uint32_t waits = g->surface || g->direct ? 1 : 0;
    VkTimelineSemaphoreSubmitInfo timeline = { INIT(TIMELINE_SEMAPHORE_SUBMIT_INFO),
        .signalSemaphoreValueCount=1+waits, .pSignalSemaphoreValues=values,
        .waitSemaphoreValueCount=waits, .pWaitSemaphoreValues=&values[1] };
    VkSubmitInfo batch = { INIT(SUBMIT_INFO), .pNext=&timeline,
        .waitSemaphoreCount=waits, .pWaitSemaphores=&g->acquire, .pWaitDstStageMask=&stage,
        .commandBufferCount=1,.pCommandBuffers=&g->cmd,
        .signalSemaphoreCount=1+waits,.pSignalSemaphores=signals };
    CHECK(vkQueueSubmit(g->queue,1,&batch,g->fence));
    ++g->serial;
    g->painted=true;
    if (g->direct) return direct_commit(g,index);
    if (g->surface) {
        VkPresentInfoKHR present = { INIT(PRESENT_INFO_KHR),.swapchainCount=1,
            .pSwapchains=&g->chain,.pImageIndices=&index,
            .waitSemaphoreCount=1,.pWaitSemaphores=&g->present[index] };
        VkResult r=vkQueuePresentKHR(g->queue,&present);
        if (r==VK_ERROR_OUT_OF_DATE_KHR || r==VK_SUBOPTIMAL_KHR) g->recreate=true;
        else CHECK(r);
    }
    return true;
}

int gpu_draw(struct pear_gpu *g,const uint32_t *background,const uint32_t *overlay,
             const struct lens *lenses,unsigned count)
{
    return gpu_draw_region(g,background,overlay,lenses,count,NULL,NULL);
}

int gpu_draw_region(struct pear_gpu *g,const uint32_t *background,const uint32_t *overlay,
                    const struct lens *lenses,unsigned count,const int32_t region[4],
                    const struct backdrop_fade *fade)
{
    if (!g || !g->valid || (!background && !g->painted) || !overlay || count>MAX_LENSES || (count && !lenses)) return -2;
    if (!g->material.strength) count=0;
    if (g->recreate) return -3;
    uint64_t completed;
    if (vkGetSemaphoreCounterValue(g->dev,g->timeline,&completed)!=VK_SUCCESS) return -2;
    if (completed<g->serial) return -4;
    uint32_t index=0;
    if (g->direct) {
        int slot=direct_acquire(g);
        if (slot<0) return slot;
        index=(unsigned)slot;
    }
    if (g->chain) {
        VkResult r=vkAcquireNextImageKHR(g->dev,g->chain,0,g->acquire,VK_NULL_HANDLE,&index);
        if (r==VK_TIMEOUT || r==VK_NOT_READY) return -4;
        if (r==VK_ERROR_OUT_OF_DATE_KHR) { g->recreate=true; return -3; }
        if (r==VK_SUBOPTIMAL_KHR) g->recreate=true;
        else if (r!=VK_SUCCESS) return -2;
    }
    unsigned char *dst = g->staging.mapped;
    VkExtent3D size=g->textures[OUT].extent;
    size_t bytes=(size_t)size.width*size.height*4;
    if (background) {
        g->blurred=false;
        g->staged=0;
        raster_copy(dst,background,bytes);
        g->light_ready=fade!=NULL;
        if (fade) memcpy(dst+g->light_offset,fade->field,sizeof fade->field);
    }
    g->fade=fade && g->light_ready ? fade->previous : 0;
    stage_ui(g,overlay,background ? NULL : region);
    bool pending=count && stage_lenses(g,lenses,count);

    if (!record(g,index,count,background!=NULL,pending) || !submit(g,index)) return -2;
    if (pending) g->blurred=true;
    // SYNC_FD exports consume the fence payload. Reuse after completion is
    // safe without resetting the fence or waiting on the queue here.
    VkFenceGetFdInfoKHR fd_info = { INIT(FENCE_GET_FD_INFO_KHR),.fence=g->fence,
        .handleType=VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT };
    int fd;
    if (g->fence_fd(g->dev,&fd_info,&fd)!=VK_SUCCESS) return -2;
    return fd;
}

uint32_t *gpu_ui_memory(struct pear_gpu *g)
{
    if (!g || !g->valid || !g->staging.mapped || !g->staging.cached) return NULL;
    return (uint32_t *)((unsigned char *)g->staging.mapped + g->overlay_offset);
}

bool gpu_readback(struct pear_gpu *g,uint32_t *dst)
{
    if (!g || !g->valid || !dst || g->surface || g->direct || !g->painted) return false;
    VkSemaphoreWaitInfo wait = { INIT(SEMAPHORE_WAIT_INFO),.semaphoreCount=1,
        .pSemaphores=&g->timeline,.pValues=&g->serial };
    CHECK(vkWaitSemaphores(g->dev,&wait,UINT64_C(5000000000)));
    VkExtent3D size=g->textures[OUT].extent;
    memcpy(dst,g->staging.mapped,(size_t)size.width*size.height*4);
    return true;
}
