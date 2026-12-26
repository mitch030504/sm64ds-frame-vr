/* port/wasm/host_frame/gx_vk.h -- the game's 3D picture on Vulkan, flat or for two eyes. */
#ifndef GX_VK_H
#define GX_VK_H
#include <stdint.h>
#include <vulkan/vulkan.h>

typedef struct {
    VkInstance inst;
    VkPhysicalDevice phys;
    VkDevice dev;
    uint32_t family;
    int density;                                    /* the chip can draw parts of a picture with fewer points (GxTarget.density) */
    VkQueue queue;
} GxDevice;
extern GxDevice g_vk;
#ifdef __ANDROID__
/* Android's libvulkan names these only from version 13 on: they come from the driver (gx_vk_open) */
#define GX_LATER(X) X(CmdBeginRendering) X(CmdEndRendering) X(CmdPipelineBarrier2) X(CmdSetCullMode) X(CmdSetDepthCompareOp) X(CmdSetDepthWriteEnable) X(CmdSetStencilOp) X(QueueSubmit2)
#define X(f) extern PFN_vk##f gx_vk##f;
GX_LATER(X)
#undef X
#define vkCmdBeginRendering gx_vkCmdBeginRendering
#define vkCmdEndRendering gx_vkCmdEndRendering
#define vkCmdPipelineBarrier2 gx_vkCmdPipelineBarrier2
#define vkCmdSetCullMode gx_vkCmdSetCullMode
#define vkCmdSetDepthCompareOp gx_vkCmdSetDepthCompareOp
#define vkCmdSetDepthWriteEnable gx_vkCmdSetDepthWriteEnable
#define vkCmdSetStencilOp gx_vkCmdSetStencilOp
#define vkQueueSubmit2 gx_vkQueueSubmit2
#endif

/* One picture's 3D: the triangles as the module made them, copied, so that it can be drawn again and again. */
typedef struct GxScene GxScene;

/* Who makes the device: the headset's runtime wants to do it itself. */
typedef struct {
    VkResult (*instance)(const VkInstanceCreateInfo *ci, VkInstance *out);
    VkResult (*pick)(VkInstance i, VkPhysicalDevice *out);
    VkResult (*device)(VkPhysicalDevice p, const VkDeviceCreateInfo *ci, VkDevice *out);
} GxMaker;
int gx_vk_open(const GxMaker *m);                   /* NULL: Vulkan itself; 1 or 0 */
void gx_vk_lock(void);                              /* the queue: for OpenXR's calls that use it too */
void gx_vk_unlock(void);
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL gx_vk_proc(VkInstance i, const char *name);   /* vkGetInstanceProcAddr for the headset's runtime: its use of the queue takes the lock */
void gx_vk_submit(VkCommandBuffer cb, VkSemaphore wait, VkSemaphore signal, VkFence fence);  /* the queue, one thread at a time */

GxScene *gx_scene_new(void);
int gx_scene_load(GxScene *s, uint32_t frame, int vr);   /* from a PortGpuFrame in the module's memory, vr: vr_scene's; 0: can't be drawn */

/* The next solid triangle of the world in a PortGpuFrame, in the game camera's space, from *i on; 0: no more. The frame was loaded before. */
int gx_frame_solid(uint32_t frame, uint32_t *i, float t[3][3]);

enum { GX_CLIP = 44 };
/* Where it is drawn. The images are the caller's, in the layouts of an attachment. views: 1, or 2 with a clip matrix for each eye. */
typedef struct {
    VkImageView colour, resolve, depth;
    VkFormat format;
    VkSampleCountFlagBits samples;
    uint32_t w, h, views;
    const float *clip;                              /* GX_CLIP numbers: 2 column-major matrices, the game camera's space to clip space; rgb to add
                                                       to every pixel and what to multiply it with first; how dark the edges are, 2 over width and height, -;
                                                       a ball in the game camera's space: only what is in it is drawn, without the sky; its size 0: everything */
    int frame;                                      /* 0..GX_FRAMES-1: which of the caller's frames in flight this is */
    VkImageView density;                            /* fragment density map for the whole picture, or none */
} GxTarget;
#define GX_FRAMES 4
void gx_scene_draw(GxScene *s, VkCommandBuffer cb, const GxTarget *t);

/* the picture as the DS shows it, at the module's size: 0xAARRGGBB rows, alpha 0 where the 3D drew nothing */
const uint32_t *gx_scene_flat(GxScene *s, int *w, int *h);
const uint32_t *gx_scene_eyes(GxScene *s, uint32_t w, uint32_t h, const float *clip);   /* a vr one, left eye's rows, then the right's */
int gx_scene_stride(const GxScene *s);              /* of the module's framebuffer, in pixels */
uint32_t gx_scene_clear(const GxScene *s);          /* 0xRRGGBB: what shows where nothing is drawn */

/* small things the VR side needs as well */
typedef struct { VkImage img; VkDeviceMemory mem; VkImageView view; } GxImage;
typedef struct { VkBuffer buf; VkDeviceMemory mem; void *at; VkDeviceSize size; } GxBuffer;
int gx_image(GxImage *i, uint32_t w, uint32_t h, uint32_t mips, uint32_t layers, VkFormat f, VkSampleCountFlagBits s, VkImageUsageFlags u, VkImageAspectFlags a);
void gx_image_free(GxImage *i);
int gx_buffer(GxBuffer *b, VkDeviceSize size, VkBufferUsageFlags u);
void gx_buffer_free(GxBuffer *b);
VkShaderModule gx_shader(const uint32_t *code, size_t size);
void gx_barrier(VkCommandBuffer cb, VkImage img, VkImageAspectFlags a, VkImageLayout from, VkImageLayout to);
#define GX_DEPTH VK_FORMAT_D32_SFLOAT_S8_UINT
#endif
