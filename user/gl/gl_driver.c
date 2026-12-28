/* The functions that iOS 9's libGFXShared wants from the bundle of an OpenGL driver, all 129. GLEngine only makes contexts through
 * them; for drawing, gl_glue.c puts Mesa's functions straight into the table of each EAGLContext. How GLEngine calls them:
 * docs/NOTES.md, "Mesa behind iOS's own OpenGL". The numbers in the pixel format and the limits are from 5420Xnu's mali_gld.c
 * (GPL-3.0), which found the same iOS content with them. */
#include <stdlib.h>
#include <string.h>
#include "gl_glue.h"

#ifndef GL_PROGRAMS
#define GL_PROGRAMS "ptpd", "backboardd" /* our own test program (user/gltest.c), and the one that draws the screen. All others keep drawing in software */
#endif
enum { NOT_FOR_YOU = 10015 }; /* what GLEngine itself says without a driver */
const char *getprogname(void);

static bool allowed(void) {
    static const char *const names[] = {GL_PROGRAMS};
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++)
        if (!strcmp(getprogname(), names[i])) return true;
    return false;
}

/* ---- loading ---- */
#define EXPORT __attribute__((visibility("default")))
EXPORT void gldInitializeLibrary(void) {}
EXPORT void gldTerminateLibrary(void) {}
EXPORT int gldGetVersion(int *major, int *minor, int *patch, int *id) {
    *major = 4;
    *minor = 1;
    *patch = 16;
    *id = 0x7000; /* only bits of 0xFF00 are allowed */
    return 1;
}
static uint32_t device; /* there is one, for as long as the process runs */
EXPORT int gldCreateDevice(void **out, uint32_t mask, void *about) {
    static int state; /* 1: works, 2: doesn't. libGFXShared has a lock around this */
    (void)about;
    if (!allowed()) { /* QuartzCore asks again at every picture */
        static unsigned asked, next = 1;
        if (++asked == next) {
            say("refused, %u times so far", asked);
            next *= 10;
        }
        return NOT_FOR_YOU;
    }
    if (!state) {
        state = glue_start() ? 1 : 2;
        say("device, screens %x: %s", mask, state == 1 ? "good" : "FAILED");
    }
    if (state == 2) return NOT_FOR_YOU;
    device = mask ? mask : 1;
    *out = &device;
    return 0;
}
EXPORT int gldPopulateRendererInfo(void *of, uint32_t *info) {
    (void)of;
    memset(info, 0, 132);
    info[1] = 0x01027000;
    info[2] = 0xa59b; /* buffer, colour, depth, stencil and sample modes */
    info[3] = 0x1d;
    info[4] = 0x8400;
    info[5] = 0x08000000;
    info[6] = 0x1c01;
    info[7] = 0x80;
    info[8] = device;
    info[18] = info[20] = 56; /* MB of memory, for textures */
    return 0;
}
struct pixel_format {
    struct pixel_format *next;
    uint32_t renderer, support, buffers, colours, accumulation, depths, stencils;
    uint16_t auxiliary, sample_buffers, samples, sample_modes;
    uint32_t unknown;
    uint8_t floating, empty[3];
    uint32_t screens;
};
EXPORT int gldChoosePixelFormat(struct pixel_format **out, const int *wanted) {
    (void)wanted;
    _Static_assert(sizeof(struct pixel_format) == (sizeof(void *) == 4 ? 52 : 56), "GLEngine reads its fields");
    if (!(*out = calloc(1, sizeof **out))) return 10002;
    /* support: EAGLContext needs bit 0x100; without 0x20000 it doesn't offer OpenGL ES 3 and QuartzCore takes 2 */
    **out = (struct pixel_format){.renderer = 0x01027000, .support = 0x301, .buffers = 0xa59b, .colours = 0x8480, .depths = 0x1c01, .stencils = 0x81,
                                  .sample_buffers = 1, .samples = 4, .sample_modes = 1, .screens = 1};
    return 0;
}
EXPORT void gldDestroyPixelFormat(void *format) { free(format); }
EXPORT int gldCreateShareGroup(void *of, void **out, uint32_t flags) {
    (void)of;
    (void)flags;
    return (*out = calloc(1, 16)) ? 0 : 10002;
}
EXPORT void gldDestroyShareGroup(void *group) { free(group); }

/* ---- contexts ---- */
#define STATE 0x6a0 /* where GLEngine's context has the state that it hands over (0x3042fa0e) */
EXPORT int gldCreateContext(void *group, void **out, void *format, uint8_t *limits, uint8_t *state, void *unknown) {
    (void)format;
    (void)unknown;
    if (!state || !(*out = glue_new_context(state - STATE, group))) return 10002;
    if (!limits) return 0;
    *(uint32_t *)(limits + 4) = *(uint32_t *)(limits + 8) = 4096; /* viewport */
    limits[21] = limits[22] = 1;
    *(uint16_t *)(limits + 154) = *(uint16_t *)(limits + 156) = 8; /* textures at once */
    *(uint16_t *)(limits + 160) = *(uint16_t *)(limits + 166) = *(uint16_t *)(limits + 168) = 4096; /* size of a texture, cube, renderbuffer */
    limits[170] = 4; /* colour attachments */
    limits[175] = 8;
    *(uint16_t *)(limits + 332) = 256; /* uniforms */
    *(uint32_t *)(limits + 344) = 512;
    *(uint32_t *)(limits + 448) = 16;  /* attributes of a corner */
    return 0;
}
EXPORT void gldDestroyContext(void *context) {
    if (context) glue_end_context(context);
}
EXPORT void gldReclaimContext(void *context) { (void)context; }
static void nothing(void) {}
EXPORT void gldPopulateContextDispatch(void *context, void (**table)(void)) {
    (void)context;
    for (int i = 0; table && i < 25; i++) table[i] = nothing;
}
EXPORT void gldUpdateDispatch(void *context, void *table, void *changed) { /* one of GLEngine's own drawing functions runs (0x304a1676), so ours aren't in the table */
    (void)table; /* GLEngine's own, for its functions */
    (void)changed;
    if (context) glue_table(context);
}
EXPORT const char *gldGetDeviceString(void *of, uint32_t what) {
    (void)of;
    return what == 0x1F00 ? "freedreno" : what == 0x1F01 ? "Adreno 320" : what == 0x1F02 ? "OpenGL ES 2.0" : "";
}
EXPORT int gldGetInteger(void *context, uint32_t what, int *value) {
    (void)context;
    (void)what;
    if (value) *value = 0;
    return 0;
}

/* ---- objects of GLEngine's own state: it makes some for every context, and nobody draws with them ---- */
#define MAKES(what)                                                              \
    EXPORT int gldCreate##what(void *in, void **out, void *c, void *d) {         \
        (void)in; (void)c; (void)d;                                              \
        return out && (*out = calloc(1, 64)) ? 0 : 10002;                        \
    }                                                                            \
    EXPORT void gldDestroy##what(void *in, void *object) { (void)in; free(object); }
MAKES(Texture) MAKES(Buffer) MAKES(Framebuffer) MAKES(PipelineProgram) MAKES(Program) MAKES(VertexArray) MAKES(Fence) MAKES(Query) MAKES(Sampler)

/* ---- the rest: nothing to do, and good ---- */
#define GOOD(name) EXPORT int name(void) { return 0; }
GOOD(gldDestroyDevice) GOOD(gldCreateDevicePartitionGroup) GOOD(gldDestroyDevicePartitionGroup) GOOD(gldCreateDevicePartition) GOOD(gldDestroyDevicePartition)
GOOD(gldGetDevicePartitionInfo) GOOD(gldAttachDrawable) GOOD(gldGetError) GOOD(gldSetInteger)
GOOD(gldUpdateReadFramebuffer) GOOD(gldUpdateDrawFramebuffer) GOOD(gldUpdateTransformFeedbackState) GOOD(gldClearFramebufferData) GOOD(gldBlitFramebufferData)
GOOD(gldReadFramebufferData) GOOD(gldPresentFramebufferData) GOOD(gldFlushContext) GOOD(gldFinishContext) GOOD(gldWaitForContext)
GOOD(gldTestObject) GOOD(gldFlushObject) GOOD(gldFinishObject) GOOD(gldWaitForObject)
GOOD(gldIsTextureResident) GOOD(gldModifyTexture) GOOD(gldGenerateTexMipmaps) GOOD(gldLoadTexture) GOOD(gldUnbindTexture) GOOD(gldReclaimTexture)
GOOD(gldCopyTexSubImage) GOOD(gldModifyTexSubImage) GOOD(gldGetTextureLevelInfo) GOOD(gldRestoreTextureData) GOOD(gldGetTextureAllocationIdentifiers) GOOD(gldCopyTextureData)
GOOD(gldBufferSubData) GOOD(gldCopyBufferSubData) GOOD(gldLoadBuffer) GOOD(gldRestoreBufferData) GOOD(gldUnbindBuffer) GOOD(gldReclaimBuffer) GOOD(gldGetBufferAllocationIdentifiers)
GOOD(gldGetMemoryPlugin) GOOD(gldSetMemoryPlugin) GOOD(gldTestMemoryPlugin) GOOD(gldFlushMemoryPlugin) GOOD(gldDestroyMemoryPlugin)
GOOD(gldLoadFramebuffer) GOOD(gldUnbindFramebuffer) GOOD(gldDiscardFramebuffer) GOOD(gldReclaimFramebuffer)
GOOD(gldGetPipelineProgramInfo) GOOD(gldModifyPipelineProgram) GOOD(gldUnbindPipelineProgram)
GOOD(gldModifyVertexArray) GOOD(gldFlushVertexArray) GOOD(gldUnbindVertexArray) GOOD(gldReclaimVertexArray)
GOOD(gldSetFenceOnContext) GOOD(gldSetFenceOnQueue) GOOD(gldClearFence) GOOD(gldFlushFenceOnQueue) GOOD(gldFinishFenceOnQueue) GOOD(gldWaitForFenceOnContext)
GOOD(gldWaitForFenceOnQueue) GOOD(gldGetFenceStatus) GOOD(gldGetFenceProfilingInfo) GOOD(gldModifyQuery) GOOD(gldGetQueryInfo)
GOOD(gldObjectPurgeable) GOOD(gldObjectUnpurgeable)
GOOD(gldCreateComputeContext) GOOD(gldDestroyComputeContext) GOOD(gldCreateQueue) GOOD(gldDestroyQueue) GOOD(gldFlushQueue) GOOD(gldFinishQueue)
GOOD(gldCreateComputeModule) GOOD(gldDestroyComputeModule) GOOD(gldCompileComputeModule) GOOD(gldLinkComputeModules) GOOD(gldWriteComputeModuleBinary)
GOOD(gldCreateComputeProgram) GOOD(gldDestroyComputeProgram) GOOD(gldLinkComputeProgram) GOOD(gldBuildComputeProgram) GOOD(gldWriteComputeProgramBinary)
GOOD(gldCreateKernel) GOOD(gldDestroyKernel) GOOD(gldExecuteKernel) GOOD(gldExecuteNativeKernel)
GOOD(gldCopyBufferDataWithQueue) GOOD(gldCopyTextureDataWithQueue) GOOD(gldCopyBufferDataToTextureWithQueue) GOOD(gldCopyTextureDataToBufferWithQueue)
GOOD(gldReadTextureData) GOOD(gldFinishBufferCPUAccess)
