/* port/wasm/host_frame/gx_vk.c -- the game's 3D picture on Vulkan.
 *
 * The rules are ntr/gx.cpp gx_render's, the arrangement is host_ps3/rsx_gx.c's: an opaque pass, then the
 * translucent and shadow polygons in the order the game sent them. ALPHA of the target says where the 3D drew
 * anything. THE STENCIL: bit 7 the shadow mask; bits 0-6 0x40 | polygon ID where a translucent polygon drew last
 * (it may not draw there again), the bare ID of the opaque polygon otherwise. Depth is reversed (gx.vert).
 *
 * A scene is loaded by the game's thread and may be drawn by another. It holds on to its textures, so a texture
 * the game gives up lives until the last scene that shows it is loaded with something else. */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bleed.h"
#include "gx_vk.h"
#include "host.h"

static const uint32_t gx_vert[] =
#include "gx.vert.inc"
;
static const uint32_t gx_frag[] =
#include "gx.frag.inc"
;
static const uint32_t full_vert[] =
#include "full.vert.inc"
;
static const uint32_t gx_vr_vert[] =
#include "gx_vr.vert.inc"
;
static const uint32_t gx_vr_frag[] =
#include "gx_vr.frag.inc"
;

#define VK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) host_fatal("Vulkan: %s: %d", #x, (int)r_); } while (0)
#define WDEPTH (1.0f / 256.0f)
#define TEX_MAX 2048               /* a power of two */

/* GxTriangle and GxVertex (host/gpu_host.cpp checks these) */
enum { VERTEX = 56, TRI = 204, T_TEX = 168, T_TW = 172, T_TH = 176, T_SCALE = 180, T_ID = 184, T_CULL = 188, T_ALPHA,
       T_WRAP, T_TL, T_MODE, T_POLYID, T_EQ, T_FOG, T_DTL, T_PLACE };

typedef struct { float clip[4], view[3], eq, uv[2]; uint8_t col[4]; } Vert;
typedef struct { float toon[32][4], fogp[4], fogc[4], fogt[36]; } Tables;
typedef struct { float clip[2][16], fade[4], more[4], disc[4]; } View;
_Static_assert(sizeof(View) == GX_CLIP * 4, "gx_vk.h");
typedef struct {                   /* PortGpuFrame, word for word */
    uint32_t tris, count, fb, cover;
    int32_t stride, w, h, clip[4], wdepth;
    uint32_t clear;
    int32_t filter;
    uint32_t gen;
    int32_t toon;
    uint32_t toon_rgb, toon_blend;
    int32_t fog;
    float fog_wscale;
    int32_t fog_shift;
    uint32_t fog_offset;
    float fog_rgb[3];
    uint32_t fog_tab, retired;
    int32_t nretired, keep;
} Frame;
_Static_assert(sizeof(Frame) == 29 * 4, "update Frame from port_host.h");

typedef struct {
    uint32_t id, w, h;
    int refs;                      /* the table's own and one for each scene */
    struct Up *up;                 /* what it was sent to the chip with */
    GxImage img;
    VkDescriptorPool pool;
    VkDescriptorSet set[2][16];    /* flat, VR; by wrap bits */
} Tex;
enum { K_OPAQUE, K_TL, K_TLOP, K_MASK, K_SHADOW, K_CLEAR };   /* K_TL: no pixel can be opaque; K_TLOP: some can */
typedef struct { uint8_t kind, prog, fog, eq, dw, pid, wrap, cull; uint32_t first, count; Tex *t; } Draw;

struct GxScene {
    GxBuffer vtx, tables;
    Draw *draw;
    uint32_t ndraw, cdraw;
    Tex **tex;
    uint32_t ntex, ctex;
    int w, h, stride, clip[4], shadows;
    uint32_t clear;                /* what lies behind the 3D: translucent polygons blend with it */
    VkDescriptorPool pool;
    VkDescriptorSet set[GX_FRAMES];
    GxBuffer view[GX_FRAMES];
};

GxDevice g_vk;
static pthread_mutex_t g_queue_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP, g_pipe_lock = PTHREAD_MUTEX_INITIALIZER;
static VkCommandPool g_pool;       /* the game thread's */
static VkCommandBuffer g_cb;
static VkFence g_fence;
static VkDescriptorSetLayout g_set_scene, g_set_tex;
static VkPipelineLayout g_layout;
static VkSampler g_sampler[2][9];
static VkShaderModule g_mod[2][2], g_full;
static Tex *g_tex[TEX_MAX], *g_white;
static uint32_t g_ntex, g_gen;
static float g_aniso;

static inline float f32at(uint32_t a) { float v; memcpy(&v, mem_at(a, 4), 4); return v; }

/* --------------------------------------------------------------------- small things */
static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want)
{
    VkPhysicalDeviceMemoryProperties m;
    vkGetPhysicalDeviceMemoryProperties(g_vk.phys, &m);
    for (uint32_t i = 0; i < m.memoryTypeCount; ++i)
        if (bits >> i & 1 && (m.memoryTypes[i].propertyFlags & want) == want) return i;
    return want & VK_MEMORY_PROPERTY_HOST_CACHED_BIT ? mem_type(bits, want & ~VK_MEMORY_PROPERTY_HOST_CACHED_BIT) : 0;
}

int gx_buffer(GxBuffer *b, VkDeviceSize size, VkBufferUsageFlags u)
{
    VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = u};
    VkMemoryRequirements r;
    memset(b, 0, sizeof *b);
    VK(vkCreateBuffer(g_vk.dev, &ci, NULL, &b->buf));
    vkGetBufferMemoryRequirements(g_vk.dev, b->buf, &r);
    VkMemoryPropertyFlags p = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (u & VK_BUFFER_USAGE_TRANSFER_DST_BIT) p |= VK_MEMORY_PROPERTY_HOST_CACHED_BIT;   /* read back */
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = mem_type(r.memoryTypeBits, p)};
    VK(vkAllocateMemory(g_vk.dev, &ai, NULL, &b->mem));
    VK(vkBindBufferMemory(g_vk.dev, b->buf, b->mem, 0));
    VK(vkMapMemory(g_vk.dev, b->mem, 0, VK_WHOLE_SIZE, 0, &b->at));
    b->size = size;
    return 1;
}

void gx_buffer_free(GxBuffer *b)
{
    if (!b->buf) return;
    vkDestroyBuffer(g_vk.dev, b->buf, NULL);
    vkFreeMemory(g_vk.dev, b->mem, NULL);
    memset(b, 0, sizeof *b);
}

int gx_image(GxImage *i, uint32_t w, uint32_t h, uint32_t mips, uint32_t layers, VkFormat f, VkSampleCountFlagBits s, VkImageUsageFlags u, VkImageAspectFlags a)
{
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f, .extent = {w, h, 1},
                            .mipLevels = mips, .arrayLayers = layers, .samples = s, .usage = u};
    VkMemoryRequirements r;
    memset(i, 0, sizeof *i);
    VK(vkCreateImage(g_vk.dev, &ci, NULL, &i->img));
    vkGetImageMemoryRequirements(g_vk.dev, i->img, &r);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size,
                               .memoryTypeIndex = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    VK(vkAllocateMemory(g_vk.dev, &ai, NULL, &i->mem));
    VK(vkBindImageMemory(g_vk.dev, i->img, i->mem, 0));
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = i->img, .format = f,
                                .viewType = layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
                                .subresourceRange = {a, 0, mips, 0, layers}};
    VK(vkCreateImageView(g_vk.dev, &vi, NULL, &i->view));
    return 1;
}

void gx_image_free(GxImage *i)
{
    if (!i->img) return;
    vkDestroyImageView(g_vk.dev, i->view, NULL);
    vkDestroyImage(g_vk.dev, i->img, NULL);
    vkFreeMemory(g_vk.dev, i->mem, NULL);
    memset(i, 0, sizeof *i);
}

VkShaderModule gx_shader(const uint32_t *code, size_t size)
{
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size, .pCode = code};
    VkShaderModule m;
    VK(vkCreateShaderModule(g_vk.dev, &ci, NULL, &m));
    return m;
}

static void barrier_mips(VkCommandBuffer cb, VkImage img, VkImageAspectFlags a, uint32_t mip, uint32_t mips, VkImageLayout from, VkImageLayout to)
{
    VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
        .oldLayout = from, .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = img, .subresourceRange = {a, mip, mips, 0, VK_REMAINING_ARRAY_LAYERS}};
    VkDependencyInfo d = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b};
    vkCmdPipelineBarrier2(cb, &d);
}

void gx_barrier(VkCommandBuffer cb, VkImage img, VkImageAspectFlags a, VkImageLayout from, VkImageLayout to)
{
    barrier_mips(cb, img, a, 0, VK_REMAINING_MIP_LEVELS, from, to);
}

void gx_vk_lock(void) { pthread_mutex_lock(&g_queue_lock); }
void gx_vk_unlock(void) { pthread_mutex_unlock(&g_queue_lock); }

/* The runtime's sends to the queue. It has one in xrWaitFrame, which a lock around the call would hold for the whole wait, and the chip has no
   second queue: so it gets these from us, with the lock in them. */
static VKAPI_ATTR VkResult VKAPI_CALL locked_submit(VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f) { gx_vk_lock(); const VkResult r = vkQueueSubmit(q, n, s, f); gx_vk_unlock(); return r; }
static VKAPI_ATTR VkResult VKAPI_CALL locked_submit2(VkQueue q, uint32_t n, const VkSubmitInfo2 *s, VkFence f) { gx_vk_lock(); const VkResult r = vkQueueSubmit2(q, n, s, f); gx_vk_unlock(); return r; }
static VKAPI_ATTR VkResult VKAPI_CALL locked_idle(VkQueue q) { gx_vk_lock(); const VkResult r = vkQueueWaitIdle(q); gx_vk_unlock(); return r; }
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL device_proc(VkDevice d, const char *name)
{
    if (!strcmp(name, "vkQueueSubmit")) return (PFN_vkVoidFunction)locked_submit;
    if (!strcmp(name, "vkQueueSubmit2")) return (PFN_vkVoidFunction)locked_submit2;
    if (!strcmp(name, "vkQueueWaitIdle")) return (PFN_vkVoidFunction)locked_idle;
    return vkGetDeviceProcAddr(d, name);
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL gx_vk_proc(VkInstance i, const char *name)
{
    if (!strcmp(name, "vkGetInstanceProcAddr")) return (PFN_vkVoidFunction)gx_vk_proc;
    if (!strcmp(name, "vkGetDeviceProcAddr")) return (PFN_vkVoidFunction)device_proc;
    if (!strncmp(name, "vkQueue", 7)) return device_proc(g_vk.dev, name);
    return vkGetInstanceProcAddr(i, name);
}

void gx_vk_submit(VkCommandBuffer cb, VkSemaphore wait, VkSemaphore signal, VkFence fence)
{
    VkPipelineStageFlags at = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb,
                       .waitSemaphoreCount = wait ? 1 : 0, .pWaitSemaphores = &wait, .pWaitDstStageMask = &at,
                       .signalSemaphoreCount = signal ? 1 : 0, .pSignalSemaphores = &signal};
    pthread_mutex_lock(&g_queue_lock);
    VkResult r = vkQueueSubmit(g_vk.queue, 1, &si, fence);
    pthread_mutex_unlock(&g_queue_lock);
    if (r != VK_SUCCESS) host_fatal("vkQueueSubmit: %d", (int)r);
}

/* the game thread's own work, waited for */
typedef struct Up Up;
static void up_send(void);
static void up_wait(Up *u);
static void now_begin(void)
{
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VK(vkResetCommandBuffer(g_cb, 0));
    VK(vkBeginCommandBuffer(g_cb, &bi));
}
static void now_end(void)
{
    VK(vkEndCommandBuffer(g_cb));
    VK(vkResetFences(g_vk.dev, 1, &g_fence));
    gx_vk_submit(g_cb, VK_NULL_HANDLE, VK_NULL_HANDLE, g_fence);
    VK(vkWaitForFences(g_vk.dev, 1, &g_fence, VK_TRUE, 5000000000ull));
}

/* --------------------------------------------------------------------- start */
static VkResult own_instance(const VkInstanceCreateInfo *ci, VkInstance *out) { return vkCreateInstance(ci, NULL, out); }
static VkResult own_pick(VkInstance i, VkPhysicalDevice *out)
{
    uint32_t n = 1;
    VkResult r = vkEnumeratePhysicalDevices(i, &n, out);
    return r == VK_INCOMPLETE ? VK_SUCCESS : r == VK_SUCCESS && !n ? VK_ERROR_INITIALIZATION_FAILED : r;
}
static VkResult own_device(VkPhysicalDevice p, const VkDeviceCreateInfo *ci, VkDevice *out) { return vkCreateDevice(p, ci, NULL, out); }

static void vk_start(void);

static int extension_has(const char *name)
{
    uint32_t n = 0;
    int has = 0;
    vkEnumerateDeviceExtensionProperties(g_vk.phys, NULL, &n, NULL);
    VkExtensionProperties *p = calloc(n + 1, sizeof *p);
    if (p && vkEnumerateDeviceExtensionProperties(g_vk.phys, NULL, &n, p) == VK_SUCCESS)
        for (uint32_t i = 0; i < n; ++i) has |= !strcmp(p[i].extensionName, name);
    free(p);
    return has;
}
/* with ordinary images too: the runtime's are not made for it */
static int density_has(const char *name, VkPhysicalDeviceFragmentDensityMapFeaturesEXT *fd)
{
    const int has = extension_has(name);
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = fd};
    if (has) vkGetPhysicalDeviceFeatures2(g_vk.phys, &f2);
    return has && fd->fragmentDensityMap && fd->fragmentDensityMapNonSubsampledImages;
}

#ifdef __ANDROID__
#define X(f) PFN_vk##f gx_vk##f;
GX_LATER(X)
#undef X
static int later(void)
{
    int ok = 1;
#define X(f) if (!(gx_vk##f = (PFN_vk##f)vkGetDeviceProcAddr(g_vk.dev, "vk" #f)) && !(gx_vk##f = (PFN_vk##f)vkGetDeviceProcAddr(g_vk.dev, "vk" #f "KHR")) && \
        !(gx_vk##f = (PFN_vk##f)vkGetDeviceProcAddr(g_vk.dev, "vk" #f "EXT"))) { fprintf(stderr, "[gx] no vk" #f "\n"); ok = 0; }
    GX_LATER(X)
#undef X
    return ok;
}
#else
static int later(void) { return 1; }
#endif

int gx_vk_open(const GxMaker *m)
{
    static const GxMaker own = {own_instance, own_pick, own_device};
    if (!m) m = &own;
#ifdef __ANDROID__
    const int pretend = getenv("SM64_HOST_VK_OLD") != NULL;                  /* tests: a driver from before Vulkan 1.3 */
#else
    enum { pretend = 0 };
#endif
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "SM64DS", .apiVersion = pretend ? VK_API_VERSION_1_1 : VK_API_VERSION_1_3};
    VkInstanceCreateInfo ii = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    if (m->instance(&ii, &g_vk.inst) != VK_SUCCESS || m->pick(g_vk.inst, &g_vk.phys) != VK_SUCCESS) return 0;
    VkPhysicalDeviceProperties pr;
    vkGetPhysicalDeviceProperties(g_vk.phys, &pr);
    fprintf(stderr, "[gx] %s, Vulkan %u.%u.%u\n", pr.deviceName, VK_API_VERSION_MAJOR(pr.apiVersion), VK_API_VERSION_MINOR(pr.apiVersion), VK_API_VERSION_PATCH(pr.apiVersion));
    float one = 1;
    VkDeviceQueueCreateInfo q = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &one};
    VkPhysicalDeviceShaderDemoteToHelperInvocationFeatures fh = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DEMOTE_TO_HELPER_INVOCATION_FEATURES, .shaderDemoteToHelperInvocation = 1};
    VkPhysicalDeviceSynchronization2Features fs = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES, .synchronization2 = 1};
    VkPhysicalDeviceDynamicRenderingFeatures fr = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES, .pNext = &fs, .dynamicRendering = 1};
    VkPhysicalDeviceMultiviewFeatures fm = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES, .pNext = &fr, .multiview = 1};
    /* before 1.3 the same things have names of their own (Android only: later()) */
    static const char *const before[] = {"VK_KHR_create_renderpass2", "VK_KHR_depth_stencil_resolve", "VK_KHR_dynamic_rendering", "VK_KHR_synchronization2",
        "VK_EXT_shader_demote_to_helper_invocation", "VK_EXT_extended_dynamic_state"};
    enum { BEFORE = sizeof before / sizeof *before };
    const char *ext[BEFORE + 1];
    uint32_t ne = 0;
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT fe = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT, .extendedDynamicState = 1};
    const int old = pretend || pr.apiVersion < VK_API_VERSION_1_3;
    for (int i = 0; old && i < BEFORE; ++i) if (extension_has(before[i])) ext[ne++] = before[i]; else fprintf(stderr, "[gx] no %s\n", before[i]);
    void **end = &fs.pNext;
    if (!old || extension_has(before[4])) { *end = &fh; end = &fh.pNext; }
    if (old) { *end = &fe; end = &fe.pNext; }
    VkPhysicalDeviceFeatures f = {.samplerAnisotropy = 1};
    static const char *const density = VK_EXT_FRAGMENT_DENSITY_MAP_EXTENSION_NAME;
    VkPhysicalDeviceFragmentDensityMapFeaturesEXT fd = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_DENSITY_MAP_FEATURES_EXT};
    g_vk.density = density_has(density, &fd);
    fd.fragmentDensityMapDynamic = 0;
    if (g_vk.density) { *end = &fd; ext[ne++] = density; }
    VkDeviceCreateInfo di = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &fm, .queueCreateInfoCount = 1, .pQueueCreateInfos = &q, .pEnabledFeatures = &f,
                             .enabledExtensionCount = ne, .ppEnabledExtensionNames = ext};
    if (m->device(g_vk.phys, &di, &g_vk.dev) != VK_SUCCESS || !later()) { fprintf(stderr, "[gx] the chip or its driver lacks something of Vulkan\n"); return 0; }
    vkGetDeviceQueue(g_vk.dev, 0, 0, &g_vk.queue);
    vk_start();
    return 1;
}

static Tex *tex_make(uint32_t id, const uint32_t *px, uint32_t w, uint32_t h);

static void vk_start(void)
{
    VkPhysicalDeviceProperties pr;
    vkGetPhysicalDeviceProperties(g_vk.phys, &pr);
    g_aniso = pr.limits.maxSamplerAnisotropy < 8 ? pr.limits.maxSamplerAnisotropy : 8;
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = g_vk.family};
    VK(vkCreateCommandPool(g_vk.dev, &pi, NULL, &g_pool));
    VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g_pool, .commandBufferCount = 1};
    VK(vkAllocateCommandBuffers(g_vk.dev, &ca, &g_cb));
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VK(vkCreateFence(g_vk.dev, &fi, NULL, &g_fence));

    VkDescriptorSetLayoutBinding sb[2] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
                                          {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, NULL}};
    VkDescriptorSetLayoutBinding tb = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = sb};
    VK(vkCreateDescriptorSetLayout(g_vk.dev, &li, NULL, &g_set_scene));
    li.bindingCount = 1;
    li.pBindings = &tb;
    VK(vkCreateDescriptorSetLayout(g_vk.dev, &li, NULL, &g_set_tex));
    VkDescriptorSetLayout sets[2] = {g_set_scene, g_set_tex};
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 2, .pSetLayouts = sets};
    VK(vkCreatePipelineLayout(g_vk.dev, &pl, NULL, &g_layout));

    static const VkSamplerAddressMode mode[3] = {VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT};
    for (int vr = 0; vr < 2; ++vr)
        for (int i = 0; i < 9; ++i) {
            VkFilter f = vr ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
            VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = f, .minFilter = f,
                .mipmapMode = vr ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST, .maxLod = vr ? VK_LOD_CLAMP_NONE : 0,
                .addressModeU = mode[i % 3], .addressModeV = mode[i / 3], .anisotropyEnable = vr, .maxAnisotropy = g_aniso};
            VK(vkCreateSampler(g_vk.dev, &si, NULL, &g_sampler[vr][i]));
        }
    g_mod[0][0] = gx_shader(gx_vert, sizeof gx_vert);
    g_mod[0][1] = gx_shader(gx_frag, sizeof gx_frag);
    g_mod[1][0] = gx_shader(gx_vr_vert, sizeof gx_vr_vert);
    g_mod[1][1] = gx_shader(gx_vr_frag, sizeof gx_vr_frag);
    g_full = gx_shader(full_vert, sizeof full_vert);
    static const uint32_t white = 0xFFFFFFFFu;
    g_white = tex_make(0, &white, 1, 1);
    up_send();
    host_log("[vk] %s draws the 3D picture\n", pr.deviceName);
}

/* ------------------------------------------------------------------- pipelines */
typedef struct { uint32_t key; VkFormat format; VkPipeline p; } Pipe;
static Pipe g_pipe[256];
static int g_npipe;

/* pass: gx.frag's, or 5 the stencil alone, everywhere; prog: 0 none, 1 toon, 2 smooth toon, 3 highlight, 4 smooth highlight */
static VkPipeline pipe_get(int pass, int prog, int fog, const GxTarget *t)
{
    const int vr = t->clip != NULL;
    uint32_t key = (uint32_t)(pass | prog << 3 | fog << 6 | vr << 7 | (t->views > 1) << 8 | (int)t->samples << 9 | (t->density != VK_NULL_HANDLE) << 16);
    pthread_mutex_lock(&g_pipe_lock);
    for (int i = 0; i < g_npipe; ++i)
        if (g_pipe[i].key == key && g_pipe[i].format == t->format) {
            VkPipeline p = g_pipe[i].p;
            pthread_mutex_unlock(&g_pipe_lock);
            return p;
        }
    int32_t spec[4] = {pass, prog ? prog <= 2 ? 1 : 2 : 0, prog == 2 || prog == 4, fog};
    static const VkSpecializationMapEntry me[4] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}, {3, 12, 4}};
    VkSpecializationInfo sp = {4, me, sizeof spec, spec};
    VkPipelineShaderStageCreateInfo st[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = g_mod[vr][0], .pName = "main"},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = g_mod[vr][1], .pName = "main", .pSpecializationInfo = &sp}};
    if (pass == 5) st[0].module = g_full;
    VkVertexInputBindingDescription vb = {0, sizeof(Vert), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription va[4] = {{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Vert, clip)}, {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Vert, view)},
                                               {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vert, uv)}, {3, 0, VK_FORMAT_R8G8B8A8_UINT, offsetof(Vert, col)}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, .vertexBindingDescriptionCount = 1,
        .pVertexBindingDescriptions = &vb, .vertexAttributeDescriptionCount = pass == 5 ? 0 : 4, .pVertexAttributeDescriptions = va};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .frontFace = VK_FRONT_FACE_CLOCKWISE, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = t->samples};
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = 1, .stencilTestEnable = 1};
    VkPipelineColorBlendAttachmentState at = {.blendEnable = pass == 1 || pass == 3, .srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
        .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .colorBlendOp = VK_BLEND_OP_ADD, .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
        .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .alphaBlendOp = VK_BLEND_OP_MAX, .colorWriteMask = pass >= 4 ? 0 : 15};
    VkPipelineColorBlendStateCreateInfo bl = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &at};
    static const VkDynamicState dy[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
        VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    VkPipelineDynamicStateCreateInfo dyn = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = sizeof dy / sizeof *dy, .pDynamicStates = dy};
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .viewMask = t->views > 1 ? 3 : 0, .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &t->format, .depthAttachmentFormat = GX_DEPTH, .stencilAttachmentFormat = GX_DEPTH};
    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri, .stageCount = pass == 5 ? 1 : 2, .pStages = st, .pVertexInputState = &vi,
        .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &ds,
        .pColorBlendState = &bl, .pDynamicState = &dyn, .layout = g_layout};
    if (t->density) ci.flags = VK_PIPELINE_CREATE_RENDERING_FRAGMENT_DENSITY_MAP_ATTACHMENT_BIT_EXT;
    VkPipeline p;
    VK(vkCreateGraphicsPipelines(g_vk.dev, VK_NULL_HANDLE, 1, &ci, NULL, &p));
    if (g_npipe == (int)(sizeof g_pipe / sizeof *g_pipe)) host_fatal("too many pipelines");
    g_pipe[g_npipe++] = (Pipe){key, t->format, p};
    pthread_mutex_unlock(&g_pipe_lock);
    return p;
}

/* ------------------------------------------------------------------- textures */
static uint32_t tex_slot(uint32_t id)
{
    uint32_t i = id * 2654435761u >> 21;
    while (g_tex[i] && g_tex[i]->id != id) i = (i + 1) & (TEX_MAX - 1);
    return i;
}

static void tex_drop(Tex *t)
{
    if (--t->refs) return;
    up_wait(t->up);
    vkDestroyDescriptorPool(g_vk.dev, t->pool, NULL);
    gx_image_free(&t->img);
    free(t);
}

static void tex_forget(uint32_t id)
{
    uint32_t i = tex_slot(id);
    if (!g_tex[i]) return;
    tex_drop(g_tex[i]);
    g_tex[i] = NULL;
    --g_ntex;
    /* whoever was pushed past this place by it moves up */
    for (i = (i + 1) & (TEX_MAX - 1); g_tex[i]; i = (i + 1) & (TEX_MAX - 1)) {
        Tex *m = g_tex[i];
        g_tex[i] = NULL;
        g_tex[tex_slot(m->id)] = m;
    }
}

static void tex_forget_all(void)
{
    for (uint32_t i = 0; i < TEX_MAX; ++i)
        if (g_tex[i]) {
            tex_drop(g_tex[i]);
            g_tex[i] = NULL;
        }
    g_ntex = 0;
}

/* New textures go to the chip together, without a wait: what draws with them is sent to the same queue later. A level's new ones were 50 ms of waits. */
struct Up { VkCommandBuffer cb; VkFence fence; GxBuffer *from; uint32_t n, room; int sent; };
static Up g_up[4], *g_up_open;
static void up_done(Up *u)                       /* waits, if need be */
{
    if (!u->sent) return;
    VK(vkWaitForFences(g_vk.dev, 1, &u->fence, VK_TRUE, 5000000000ull));
    for (uint32_t i = 0; i < u->n; ++i) gx_buffer_free(&u->from[i]);
    u->n = 0;
    u->sent = 0;
}
static Up *up_begin(void)
{
    static uint32_t next;
    if (g_up_open) return g_up_open;
    Up *u = &g_up[next++ % (sizeof g_up / sizeof *g_up)];
    if (!u->cb) {
        VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g_pool, .commandBufferCount = 1};
        VK(vkAllocateCommandBuffers(g_vk.dev, &ca, &u->cb));
        VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VK(vkCreateFence(g_vk.dev, &fi, NULL, &u->fence));
    }
    up_done(u);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VK(vkResetCommandBuffer(u->cb, 0));
    VK(vkBeginCommandBuffer(u->cb, &bi));
    return g_up_open = u;
}
static void up_send(void)
{
    Up *u = g_up_open;
    if (!u) return;
    VK(vkEndCommandBuffer(u->cb));
    VK(vkResetFences(g_vk.dev, 1, &u->fence));
    gx_vk_submit(u->cb, VK_NULL_HANDLE, VK_NULL_HANDLE, u->fence);
    u->sent = 1;
    g_up_open = NULL;
}
static void up_wait(Up *u) { if (u == g_up_open) up_send(); up_done(u); }        /* before one of its textures may go */
static void up_tidy(void)
{
    for (size_t i = 0; i < sizeof g_up / sizeof *g_up; ++i) if (g_up[i].sent && vkGetFenceStatus(g_vk.dev, g_up[i].fence) == VK_SUCCESS) up_done(&g_up[i]);
}
static GxBuffer *up_from(Up *u, VkDeviceSize size)
{
    if (u->n == u->room) { u->room = u->room ? 2 * u->room : 32; u->from = realloc(u->from, u->room * sizeof *u->from); if (!u->from) host_fatal("out of memory"); }
    GxBuffer *b = &u->from[u->n++];
    *b = (GxBuffer){0};
    gx_buffer(b, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    return b;
}

static Tex *tex_make(uint32_t id, const uint32_t *px, uint32_t w, uint32_t h)
{
    Tex *t = calloc(1, sizeof *t);
    uint32_t mips = 1;
    while ((w | h) >> mips) ++mips;
    t->id = id; t->w = w; t->h = h; t->refs = 1;
    Up *u = t->up = up_begin();
    const VkCommandBuffer cb = u->cb;
    const GxBuffer up = *up_from(u, 4ull * w * h);
    uint32_t *mine = malloc(4ull * w * h);
    memcpy(mine, px, 4ull * w * h);
    bleed(mine, w, h);
    memcpy(up.at, mine, 4ull * w * h);
    free(mine);
    gx_image(&t->img, w, h, mips, 1, VK_FORMAT_B8G8R8A8_UNORM, VK_SAMPLE_COUNT_1_BIT,
             VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    gx_barrier(cb, t->img.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy c = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
    vkCmdCopyBufferToImage(cb, up.buf, t->img.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    for (uint32_t m = 1; m < mips; ++m) {
        barrier_mips(cb, t->img.img, VK_IMAGE_ASPECT_COLOR_BIT, m - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
#define SIDE(s, k) ((int32_t)((s) >> (k) ? (s) >> (k) : 1))
        VkImageBlit b = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m - 1, 0, 1}, .srcOffsets = {{0}, {SIDE(w, m - 1), SIDE(h, m - 1), 1}},
                         .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1}, .dstOffsets = {{0}, {SIDE(w, m), SIDE(h, m), 1}}};
        vkCmdBlitImage(cb, t->img.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t->img.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_LINEAR);
    }
    if (mips > 1) barrier_mips(cb, t->img.img, VK_IMAGE_ASPECT_COLOR_BIT, 0, mips - 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    barrier_mips(cb, t->img.img, VK_IMAGE_ASPECT_COLOR_BIT, mips - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32};
    VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 32, .poolSizeCount = 1, .pPoolSizes = &ps};
    VK(vkCreateDescriptorPool(g_vk.dev, &pi, NULL, &t->pool));
    for (int vr = 0; vr < 2; ++vr)
        for (int wrap = 0; wrap < 16; ++wrap) {
            VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = t->pool, .descriptorSetCount = 1, .pSetLayouts = &g_set_tex};
            VK(vkAllocateDescriptorSets(g_vk.dev, &ai, &t->set[vr][wrap]));
            int u = wrap & 1 ? wrap & 4 ? 2 : 1 : 0, v = wrap & 2 ? wrap & 8 ? 2 : 1 : 0;
            VkDescriptorImageInfo ii = {g_sampler[vr][v * 3 + u], t->img.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = t->set[vr][wrap], .descriptorCount = 1,
                                       .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii};
            vkUpdateDescriptorSets(g_vk.dev, 1, &wr, 0, NULL);
        }
    return t;
}

static Tex *tex_get(uint32_t id, uint32_t at, uint32_t w, uint32_t h)
{
    uint32_t i = tex_slot(id);
    if (g_tex[i]) return g_tex[i];
    if (g_ntex > TEX_MAX * 3 / 4 || w > 4096 || h > 4096 || !mem_ok(at, 4ull * w * h)) return NULL;
    ++g_ntex;
    return g_tex[i] = tex_make(id, (const uint32_t *)(const void *)mem_at(at, 4), w, h);
}

/* ---------------------------------------------------------------------- scenes */
GxScene *gx_scene_new(void)
{
    GxScene *s = calloc(1, sizeof *s);
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2 * GX_FRAMES};
    VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = GX_FRAMES, .poolSizeCount = 1, .pPoolSizes = &ps};
    VK(vkCreateDescriptorPool(g_vk.dev, &pi, NULL, &s->pool));
    gx_buffer(&s->tables, sizeof(Tables), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    for (int i = 0; i < GX_FRAMES; ++i) {
        gx_buffer(&s->view[i], sizeof(View), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = s->pool, .descriptorSetCount = 1, .pSetLayouts = &g_set_scene};
        VK(vkAllocateDescriptorSets(g_vk.dev, &ai, &s->set[i]));
        VkDescriptorBufferInfo bi[2] = {{s->tables.buf, 0, VK_WHOLE_SIZE}, {s->view[i].buf, 0, VK_WHOLE_SIZE}};
        VkWriteDescriptorSet wr[2];
        for (uint32_t k = 0; k < 2; ++k)
            wr[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s->set[i], .dstBinding = k, .descriptorCount = 1,
                                           .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bi[k]};
        vkUpdateDescriptorSets(g_vk.dev, 2, wr, 0, NULL);
    }
    return s;
}

/* the tolerance of the "equal" depth test: hal/gpu_raster.cpp, eq_w_step */
static float w_step(uint32_t t)
{
    float m = 0;
    for (uint32_t k = 0; k < 3; ++k) m = fmaxf(m, fabsf(f32at(t + VERTEX * k + 12)));
    float raw = m * 4096.0f;
    uint32_t r = raw >= 4294967040.0f ? 0xFFFFFFFFu : (uint32_t)raw, size = 0;
    while (size < 32 && r >> size) size += 4;
    return (float)(1u << (size > 16 ? size - 16 : 0)) * (1.0f / 4096.0f);
}

static void tri_put(const Frame *f, uint32_t t, Vert *o, const Tex *x, int eq, int vr, int sky)
{
    const int round = vr && ld8(t + T_PLACE) & 4;          /* x: how far along its line of sight the depth it goes by is */
    float tu = 0, tv = 0, q = eq && f->wdepth ? 255.0f * w_step(t) : 0;
    uint8_t pa = ld8(t + T_ALPHA), s = ld8(t + T_SCALE);
    if (pa == 0 || pa > 31) pa = 31;
    if (x) {
        tu = (float)(s ? s : 1) / (float)x->w;
        tv = (float)(s ? s : 1) / (float)x->h;
    }
    for (int k = 0; k < 3; ++k, ++o, t += VERTEX) {
        float p[14];
        uint32_t col = ld32(t + 24);
        memcpy(p, mem_at(t, VERTEX), VERTEX);
        const float w = p[3];
        o->clip[0] = (p[0] * 2.0f / (float)f->w - 1.0f) * w;
        o->clip[1] = (p[1] * 2.0f / (float)f->h - 1.0f) * w;
        o->clip[2] = f->wdepth ? WDEPTH * (1.0f + (eq ? q / w : 0)) : (1.0f - p[2] + (eq ? 1024.0f / 16777216.0f : 0)) * w;
        o->clip[3] = w;
        if (vr) o->clip[0] = round ? p[0] : 1;
        memcpy(o->view, p + 7, 12);
        o->eq = sky ? -1 : q;
        o->uv[0] = p[4] * tu;
        o->uv[1] = p[5] * tv;
        o->col[0] = (uint8_t)(col >> 16);
        o->col[1] = (uint8_t)(col >> 8);
        o->col[2] = (uint8_t)col;
        o->col[3] = pa;
    }
}

static Draw *draw_new(GxScene *s)
{
    if (s->ndraw == s->cdraw) s->draw = realloc(s->draw, (s->cdraw = s->cdraw ? s->cdraw * 2 : 1024) * sizeof *s->draw);
    if (!s->draw) host_fatal("out of memory");
    Draw *d = &s->draw[s->ndraw++];
    memset(d, 0, sizeof *d);
    return d;
}

static void scene_hold(GxScene *s, Tex *t)
{
    for (uint32_t i = s->ntex; i-- > 0;) if (s->tex[i] == t) return;
    if (s->ntex == s->ctex) s->tex = realloc(s->tex, (s->ctex = s->ctex ? s->ctex * 2 : 256) * sizeof *s->tex);
    if (!s->tex) host_fatal("out of memory");
    s->tex[s->ntex++] = t;
    ++t->refs;
}

/* The list as vertices and runs of triangles that are drawn alike; 0 if it can't be drawn here. */
static int list_make(GxScene *s, const Frame *f, int vr)
{
    Vert *vtx = s->vtx.at;
    uint32_t n = 0;
    int was_mask = 0, groups = 0, later = 0;
    s->ndraw = 0;
    s->shadows = 0;
    for (int pass = 0; pass < 2; ++pass) {
        Draw *d = NULL;
        if (pass && !later) break;
        for (uint32_t i = 0, t = f->tris; i < f->count; ++i, t += TRI) {
            const int tl = ld8(t + T_TL) != 0, mode = ld8(t + T_MODE), pid = ld8(t + T_POLYID) & 63;
            if (tl != pass) {
                later |= tl;
                if (tl && mode == 3) s->shadows = 1;
                continue;
            }
            if (!pass && mode == 3) continue;
            const int place = vr ? ld8(t + T_PLACE) & 3 : 0;
            if (place == 2) continue;      /* drawn onto the DS's screen, not into the world */
            const int mask = mode == 3 && !pid;
            if (pass) {
                if (mask && !was_mask && groups++) {
                    draw_new(s)->kind = K_CLEAR;
                    d = NULL;
                }
                was_mask = mask;
            }
            const uint8_t cull = ld8(t + T_CULL) & 3;
            /* which way it faces depends on the eye in VR: the chip looks */
            const float ax = f32at(t), ay = f32at(t + 4), bx = f32at(t + VERTEX), by = f32at(t + VERTEX + 4), cx = f32at(t + 2 * VERTEX), cy = f32at(t + 2 * VERTEX + 4);
            const float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
            if (vr ? !cull : fabsf(area) < 1e-6f || !(cull & (area > 0 ? 1 : 2))) continue;
            Tex *x = NULL;
            const uint32_t tex = mask ? 0 : ld32(t + T_TEX);
            if (tex) {
                const uint32_t w = ld32(t + T_TW), h = ld32(t + T_TH), id = ld32(t + T_ID);
                if ((int32_t)w > 0 && (int32_t)h > 0) {
                    x = id ? tex_get(id, tex, w, h) : NULL;
                    if (!x) return 0;
                }
            }
            const uint8_t alpha = ld8(t + T_ALPHA);
            const uint8_t kind = !pass ? K_OPAQUE : mode == 3 ? mask ? K_MASK : K_SHADOW : alpha == 0 || alpha >= 31 ? K_TLOP : K_TL;
            uint8_t toon = mode == 2 && f->toon ? f->toon == 1 ? 1 : 3 : 0;
            if (toon && f->toon_blend && f32at(f->toon_blend + 31 * 4) > 0.5f) ++toon;
            const uint8_t fog = f->fog && kind <= K_TLOP && ld8(t + T_FOG);
            const uint8_t eq = mode != 3 && ld8(t + T_EQ), dw = kind <= K_TLOP && ld8(t + T_DTL), wrap = x ? ld8(t + T_WRAP) & 15 : 0;
            if (!d || d->kind != kind || d->prog != toon || d->fog != fog || d->eq != eq || d->dw != dw || d->pid != pid ||
                d->wrap != wrap || d->t != x || d->cull != cull) {
                d = draw_new(s);
                d->kind = kind; d->prog = toon; d->fog = fog; d->eq = eq; d->dw = dw; d->pid = (uint8_t)pid; d->wrap = wrap; d->cull = cull;
                d->t = x;
                d->first = n;
                if (x) scene_hold(s, x);
            }
            tri_put(f, t, &vtx[n], x, eq, vr, place == 1);
            n += 3;
            d->count += 3;
        }
    }
    return 1;
}

int gx_frame_solid(uint32_t frame, uint32_t *i, float out[3][3])
{
    const uint32_t tris = ld32(frame), count = ld32(frame + 4);
    for (; *i < count; ++*i) {
        const uint32_t t = tris + *i * TRI;
        if (ld8(t + T_PLACE) & 3 || ld8(t + T_MODE) == 3) continue;         /* the sky, shadows. Water and lava count: nobody wants their eyes in there */
        for (uint32_t k = 0; k < 3; ++k) memcpy(out[k], mem_at(t + VERTEX * k + 28, 12), 12);
        ++*i;
        return 1;
    }
    return 0;
}

static int scene_load(GxScene *s, uint32_t at, int vr);
int gx_scene_load(GxScene *s, uint32_t at, int vr)
{
    const int ok = scene_load(s, at, vr);
    up_send();
    up_tidy();
    return ok;
}
static int scene_load(GxScene *s, uint32_t at, int vr)
{
    Frame f;
    if (!mem_ok(at, sizeof f)) return 0;
    memcpy(&f, mem_at(at, sizeof f), sizeof f);
    if (f.w <= 0 || f.h <= 0 || f.w > 8192 || f.h > 8192 || !mem_ok(f.tris, (uint64_t)f.count * TRI)) return 0;
    for (uint32_t i = 0; i < s->ntex; ++i) tex_drop(s->tex[i]);
    s->ntex = 0;
    if (f.gen != g_gen) {
        tex_forget_all();
        g_gen = f.gen;
    }
    for (int32_t i = 0; i < f.nretired; ++i) tex_forget(ld32(f.retired + 4 * (uint32_t)i));
    const VkDeviceSize need = (VkDeviceSize)(f.count ? f.count : 1) * 3 * sizeof(Vert);
    if (s->vtx.size < need) {
        gx_buffer_free(&s->vtx);
        gx_buffer(&s->vtx, need + need / 2, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    }
    if (!list_make(s, &f, vr)) {
        /* too many textures at once: start over with none kept */
        for (uint32_t i = 0; i < s->ntex; ++i) tex_drop(s->tex[i]);
        s->ntex = 0;
        tex_forget_all();
        if (!list_make(s, &f, vr)) return 0;
    }
    s->w = f.w;
    s->h = f.h;
    s->stride = f.stride;
    s->clear = f.clear;
    memcpy(s->clip, f.clip, sizeof s->clip);
    Tables *t = s->tables.at;
    if (f.toon)
        for (uint32_t i = 0; i < 32; ++i) {
            for (uint32_t k = 0; k < 3; ++k) t->toon[i][k] = f32at(f.toon_rgb + 12 * i + 4 * k);
            t->toon[i][3] = f.toon_blend ? f32at(f.toon_blend + 4 * i) : 0;
        }
    if (f.fog) {
        t->fogp[0] = (float)(1u << f.fog_shift);
        t->fogp[1] = (float)f.fog_offset;
        t->fogp[2] = f.wdepth ? f.fog_wscale : 0;
        for (int i = 0; i < 3; ++i) t->fogc[i] = f.fog_rgb[i];
        for (uint32_t i = 0; i < 34; ++i) t->fogt[i] = (float)(int32_t)ld32(f.fog_tab + 4 * i);
    }
    return 1;
}

/* --------------------------------------------------------------------- drawing */
static void stencil(VkCommandBuffer c, VkCompareOp func, uint32_t ref, uint32_t read, uint32_t write, VkStencilOp fail, VkStencilOp zfail, VkStencilOp pass)
{
    vkCmdSetStencilOp(c, VK_STENCIL_FACE_FRONT_AND_BACK, fail, pass, zfail, func);
    vkCmdSetStencilReference(c, VK_STENCIL_FACE_FRONT_AND_BACK, ref);
    vkCmdSetStencilCompareMask(c, VK_STENCIL_FACE_FRONT_AND_BACK, read);
    vkCmdSetStencilWriteMask(c, VK_STENCIL_FACE_FRONT_AND_BACK, write);
}
#define KEEP VK_STENCIL_OP_KEEP
#define ZERO VK_STENCIL_OP_ZERO
#define REPL VK_STENCIL_OP_REPLACE

static void draw_run(const GxScene *s, VkCommandBuffer c, const GxTarget *t, const Draw *d, VkPipeline *bound)
{
#define PIPE(pass, prog, fog) do { VkPipeline p_ = pipe_get(pass, prog, fog, t); if (p_ != *bound) vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, *bound = p_); } while (0)
#define DRAW() vkCmdDraw(c, d->count, 1, d->first, 0)
    const VkCompareOp nearer = d->eq ? VK_COMPARE_OP_GREATER_OR_EQUAL : VK_COMPARE_OP_GREATER;
    if (d->kind == K_CLEAR) {      /* the shadow mask, everywhere; the polygon IDs beside it stay */
        PIPE(5, 0, 0);
        vkCmdSetCullMode(c, VK_CULL_MODE_NONE);
        vkCmdSetDepthWriteEnable(c, 0);
        vkCmdSetDepthCompareOp(c, VK_COMPARE_OP_ALWAYS);
        stencil(c, VK_COMPARE_OP_ALWAYS, 0, 0xFF, 0x80, ZERO, ZERO, ZERO);
        vkCmdDraw(c, 3, 1, 0, 0);
        return;
    }
    const Tex *x = d->t ? d->t : g_white;
    vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, g_layout, 1, 1, &x->set[t->clip != NULL][d->wrap], 0, NULL);
    vkCmdSetCullMode(c, (d->cull & 1 ? 0 : VK_CULL_MODE_FRONT_BIT) | (d->cull & 2 ? 0 : VK_CULL_MODE_BACK_BIT));
    vkCmdSetDepthCompareOp(c, nearer);
    switch (d->kind) {
    case K_OPAQUE:
        PIPE(0, d->prog, d->fog);
        vkCmdSetDepthWriteEnable(c, 1);
        stencil(c, VK_COMPARE_OP_ALWAYS, d->pid, 0xFF, 0x7F, KEEP, KEEP, REPL);
        DRAW();
        break;
    case K_TL:
    case K_TLOP:
        PIPE(1, d->prog, d->fog);
        vkCmdSetDepthWriteEnable(c, d->dw);
        stencil(c, VK_COMPARE_OP_NOT_EQUAL, 0x40u | d->pid, 0x7F, 0x7F, KEEP, KEEP, REPL);
        DRAW();
        if (d->kind == K_TLOP) {
            PIPE(2, d->prog, d->fog);
            vkCmdSetDepthWriteEnable(c, 1);
            stencil(c, VK_COMPARE_OP_ALWAYS, d->pid, 0xFF, 0x7F, KEEP, KEEP, REPL);
            DRAW();
        }
        break;
    case K_MASK:
        PIPE(4, 0, 0);
        vkCmdSetDepthWriteEnable(c, 0);
        stencil(c, VK_COMPARE_OP_ALWAYS, 0x80, 0xFF, 0x80, KEEP, REPL, KEEP);
        DRAW();
        break;
    case K_SHADOW:                 /* take the mask off the caster itself, then draw where it is left and take it off there */
        PIPE(4, 0, 0);
        vkCmdSetDepthWriteEnable(c, 0);
        vkCmdSetDepthCompareOp(c, VK_COMPARE_OP_ALWAYS);
        stencil(c, VK_COMPARE_OP_EQUAL, d->pid, 0x7F, 0x80, KEEP, ZERO, ZERO);
        DRAW();
        PIPE(3, 0, 0);
        vkCmdSetDepthCompareOp(c, nearer);
        stencil(c, VK_COMPARE_OP_EQUAL, 0x80, 0x80, 0x80, KEEP, ZERO, ZERO);
        DRAW();
        break;
    }
}

void gx_scene_draw(GxScene *s, VkCommandBuffer cb, const GxTarget *t)
{
    if (t->clip) memcpy(s->view[t->frame].at, t->clip, sizeof(View));
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = t->colour, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = t->resolve ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE};
    for (int i = 0; i < 3; ++i) {
        float v = (float)(s->clear >> (16 - 8 * i) & 255) / 255.0f;
        if (t->clip) v = t->clip[43] > 0 ? 0 : v * t->clip[35] + t->clip[32 + i];
        ca.clearValue.color.float32[i] = v;
    }
    if (t->resolve) {
        ca.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
        ca.resolveImageView = t->resolve;
        ca.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }
    VkRenderingAttachmentInfo da = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = t->depth, .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {t->w, t->h}}, .layerCount = 1, .viewMask = t->views > 1 ? 3 : 0,
        .colorAttachmentCount = 1, .pColorAttachments = &ca, .pDepthAttachment = &da, .pStencilAttachment = &da};
    VkRenderingFragmentDensityMapAttachmentInfoEXT fa = {VK_STRUCTURE_TYPE_RENDERING_FRAGMENT_DENSITY_MAP_ATTACHMENT_INFO_EXT, .imageView = t->density,
        .imageLayout = VK_IMAGE_LAYOUT_FRAGMENT_DENSITY_MAP_OPTIMAL_EXT};
    if (t->density) ri.pNext = &fa;
    vkCmdBeginRendering(cb, &ri);
    VkViewport vp = {0, 0, (float)t->w, (float)t->h, 0, 1};
    VkRect2D sc = {{0, 0}, {t->w, t->h}};
    if (!t->clip) {                /* the game's own cut, scaled with the picture */
        const int32_t x0 = s->clip[0] * (int32_t)t->w / s->w, y0 = s->clip[1] * (int32_t)t->h / s->h;
        const int32_t x1 = s->clip[2] * (int32_t)t->w / s->w, y1 = s->clip[3] * (int32_t)t->h / s->h;
        sc = (VkRect2D){{x0 > 0 ? x0 : 0, y0 > 0 ? y0 : 0}, {x1 > x0 ? (uint32_t)(x1 - x0) : 0, y1 > y0 ? (uint32_t)(y1 - y0) : 0}};
    }
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_layout, 0, 1, &s->set[t->frame], 0, NULL);
    const VkDeviceSize zero = 0;
    vkCmdBindVertexBuffers(cb, 0, 1, &s->vtx.buf, &zero);
    VkPipeline bound = VK_NULL_HANDLE;
    for (uint32_t i = 0; i < s->ndraw; ++i) draw_run(s, cb, t, &s->draw[i], &bound);
    vkCmdEndRendering(cb);
}

/* the scene drawn now, waited for and read back */
static const uint32_t *drawn(GxScene *s, uint32_t w, uint32_t h, uint32_t views, VkSampleCountFlagBits samples, const float *clip)
{
    static GxImage col, ms, zs;
    static GxBuffer back;
    static uint32_t mw, mh, mv;
    const VkImageAspectFlags both = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    const int soft = samples != VK_SAMPLE_COUNT_1_BIT;
    if (mw != w || mh != h || mv != views) {
        gx_image_free(&col);
        gx_image_free(&ms);
        gx_image_free(&zs);
        gx_buffer_free(&back);
        mw = w; mh = h; mv = views;
        gx_image(&col, w, h, 1, views, VK_FORMAT_B8G8R8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
        if (soft) gx_image(&ms, w, h, 1, views, VK_FORMAT_B8G8R8A8_UNORM, samples, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
        gx_image(&zs, w, h, 1, views, GX_DEPTH, samples, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, both);
        gx_buffer(&back, 4ull * w * h * views, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    }
    now_begin();
    gx_barrier(g_cb, col.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    if (soft) gx_barrier(g_cb, ms.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    gx_barrier(g_cb, zs.img, both, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    GxTarget t = {.colour = soft ? ms.view : col.view, .resolve = soft ? col.view : VK_NULL_HANDLE, .depth = zs.view, .format = VK_FORMAT_B8G8R8A8_UNORM,
                  .samples = samples, .w = w, .h = h, .views = views, .clip = clip};
    gx_scene_draw(s, g_cb, &t);
    gx_barrier(g_cb, col.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy c = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, views}, .imageExtent = {w, h, 1}};
    vkCmdCopyImageToBuffer(g_cb, col.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, back.buf, 1, &c);
    now_end();
    return back.at;
}

const uint32_t *gx_scene_flat(GxScene *s, int *w, int *h)
{
    *w = s->w;
    *h = s->h;
    return drawn(s, (uint32_t)s->w, (uint32_t)s->h, 1, VK_SAMPLE_COUNT_1_BIT, NULL);
}
const uint32_t *gx_scene_eyes(GxScene *s, uint32_t w, uint32_t h, const float *clip) { return drawn(s, w, h, 2, VK_SAMPLE_COUNT_4_BIT, clip); }

int gx_scene_stride(const GxScene *s) { return s->stride; }
uint32_t gx_scene_clear(const GxScene *s) { return s->clear & 0xFFFFFFu; }
