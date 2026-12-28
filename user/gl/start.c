/* Starts Mesa's freedreno and its OpenGL ES in a program that has no EGL: what Mesa's EGL and pipe loader do on Linux. */
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include "drm_program.h"
#include "start.h"
#include "drm-uapi/drm_fourcc.h"
#include "frontend/api.h"
#include "frontend/winsys_handle.h"
#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "freedreno_drm_public.h"
#include "state_tracker/st_context.h"
#include "util/driconf.h"
#include "util/u_inlines.h"
#include "util/xmlconfig.h"

static const driOptionDescription options[] = {
#include "gallium/auxiliary/pipe-loader/driinfo_gallium.h"
#include "gallium/drivers/freedreno/driinfo_freedreno.h"
};
static struct pipe_frontend_screen frontend;
static struct st_context *context;

static int parameter(struct pipe_frontend_screen *screen, enum st_manager_param what) {
    (void)screen;
    (void)what;
    return 0;
}

struct pipe_frontend_screen *mesa_screen(void) {
    static driOptionCache known, values;
    if (frontend.screen) return &frontend;
    driParseOptionInfo(&known, options, sizeof options / sizeof *options);
    driParseConfigFiles(&values, &known, &(driConfigFileParseParams){.driverName = "msm", .kernelDriverName = "msm"});
    const struct pipe_screen_config config = {.options = &values, .options_info = &known};
    int fd = open("/dev/null", O_RDWR); /* drm.c doesn't need one, but Mesa copies and compares it */
    if (fd < 0) return 0;
    frontend.screen = fd_drm_screen_create_renderonly(fd, 0, &config);
    frontend.get_param = parameter;
    if (frontend.screen) return &frontend;
    close(fd);
    return 0;
}

struct st_context *mesa_context(struct st_context *shared) {
    const struct st_context_attribs about = {
        .profile = API_OPENGLES2, .major = 2,
        .visual = {.color_format = PIPE_FORMAT_NONE, .depth_stencil_format = PIPE_FORMAT_NONE, .accum_format = PIPE_FORMAT_NONE}};
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    return st_api_create_context(&frontend, &about, &error, shared);
}

struct pipe_resource *mesa_own_picture(void *memory, uint32_t width, uint32_t height, uint32_t row, uint32_t format, bool target) {
    uint32_t before = (uintptr_t)memory & 4095;
    int token = drmOwnMemory((uint8_t *)memory - before, (before + row * height + 4095) & ~4095u);
    if (token < 0) return 0;
    const struct pipe_resource like = {
        .target = PIPE_TEXTURE_2D, .format = (enum pipe_format)format, .width0 = width, .height0 = (uint16_t)height, .depth0 = 1, .array_size = 1,
        .bind = (target ? PIPE_BIND_RENDER_TARGET : 0) | PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_LINEAR};
    struct winsys_handle handle = {.type = WINSYS_HANDLE_TYPE_FD, .handle = (unsigned)token, .offset = before, .stride = row, .modifier = DRM_FORMAT_MOD_LINEAR};
    struct pipe_resource *resource = frontend.screen->resource_from_handle(frontend.screen, &like, &handle, PIPE_HANDLE_USAGE_FRAMEBUFFER_WRITE);
    drmForget(token);
    return resource;
}

/* ---- for a program of our own ---- */
int mesa_start(void) {
    if (!mesa_screen()) return 1;
    if (!(context = mesa_context(0))) return 3;
    return st_api_make_current(context, 0, 0) ? 0 : 4;
}

int mesa_own_texture(void *memory, uint32_t width, uint32_t height) {
    struct pipe_resource *resource = mesa_own_picture(memory, width, height, width * 4, PIPE_FORMAT_R8G8B8A8_UNORM, true);
    if (!resource) return 1;
    bool good = st_context_teximage(context, GL_TEXTURE_2D, 0, resource->format, resource, false);
    pipe_resource_reference(&resource, 0);
    return good ? 0 : 3;
}
