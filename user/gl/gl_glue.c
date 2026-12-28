/* Mesa in place of GLEngine's drawing functions, for iOS's own EAGLContext (docs/NOTES.md, "Mesa behind iOS's own OpenGL").
 *
 * gl_table.py makes gl_table.h: for every place in an EAGLContext's table a function that makes the right Mesa context current in
 * this thread and calls Mesa. +setCurrentContext: tells nobody, so each call looks. A surface of iOS becomes a texture without a copy,
 * whoever draws into it later. The idea of going around GLEngine is m0xnu's and 5420Xnu's (GPL-3.0). */
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>
#include "apple_shader.h"
#include "drm_program.h"
#include "gl_glue.h"
#include "start.h"
#include "frontend/api.h"
#include "main/mtypes.h"
#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "state_tracker/st_context.h"
#include "util/u_inlines.h"

#define MACRO 16 /* EAGLContext's private memory: GLEngine's context, then the table. getMacroContextPrivate gives this place */

void say(const char *format, ...) {
    char line[128];
    int start = snprintf(line, sizeof line, "gl: %.16s: ", getprogname());
    va_list rest;
    va_start(rest, format);
    vsnprintf(line + start, sizeof line - (size_t)start, format, rest);
    va_end(rest);
    sysctlbyname("kern.n4log", 0, 0, line, sizeof line);
}
static void not_there(const char *name) {
    static unsigned times;
    if (times++ < 20) say("MISSING: gl%s", name);
}

/* ---- which context is current ---- */
struct context {
    struct context *next;
    void *engine, *group;
    uint8_t *macro;   /* place of the table, once it is known */
    struct st_context *st;
    unsigned threads; /* that have it current. Mesa looks at the old context when it changes, so it must live until then */
    bool explains;    /* GL_DEBUG_OUTPUT is on */
};
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER; /* contexts and surfaces */
static struct context *contexts;
static _Thread_local struct context *here;
static bool pictures; /* one is done. Until then Mesa says which function an error comes from; that costs time */
/* Switching that, even off when it is off, waits until Mesa's thread for shaders has nothing left to do (util_queue_finish in
 * fd_set_debug_callback, freedreno_context.c:467). So never once per picture: that was logs/m6-m-1.txt. */
static void explain(bool on) {
    if (here->explains == on) return;
    here->explains = on;
    (on ? glEnable : glDisable)(GL_DEBUG_OUTPUT);
}

static void leave(struct context *c) { /* this thread has another one by now */
    pthread_mutex_lock(&lock);
    bool last = !--c->threads && !c->engine;
    pthread_mutex_unlock(&lock);
    if (!last) return;
    st_destroy_context(c->st);
    free(c);
}
static bool change(void *engine) {
    pthread_mutex_lock(&lock);
    struct context *c = contexts, *old = here;
    while (c && c->engine != engine) c = c->next;
    if (c) c->threads++;
    pthread_mutex_unlock(&lock);
    if (!c) {
        static unsigned times;
        if (times++ < 5) say("MISSING: context %p", engine);
        return false;
    }
    st_api_make_current(c->st, 0, 0);
    here = c;
    if (old) leave(old);
    if (!pictures) explain(true);
    return true;
}
static inline bool enter(void *engine) { return __builtin_expect(here && here->engine == engine, 1) || change(engine); }

/* ---- surfaces of iOS that are textures ---- */
typedef const void *IOSurfaceRef;
void *IOSurfaceGetBaseAddress(IOSurfaceRef), *IOSurfaceGetBaseAddressOfPlane(IOSurfaceRef, size_t);
size_t IOSurfaceGetBytesPerRow(IOSurfaceRef), IOSurfaceGetBytesPerRowOfPlane(IOSurfaceRef, size_t), IOSurfaceGetPlaneCount(IOSurfaceRef);
size_t IOSurfaceGetHeight(IOSurfaceRef), IOSurfaceGetHeightOfPlane(IOSurfaceRef, size_t);
uint32_t IOSurfaceGetSeed(IOSurfaceRef); /* counts the times somebody wrote */
const void *CFRetain(const void *);
void CFRelease(const void *);

struct surface {
    struct surface *next;
    void *group;
    GLuint texture;
    IOSurfaceRef from;
    uint32_t width, height, plane, format, seed;
    struct pipe_resource *copy; /* only where the GPU can't read the surface itself */
};
static struct surface *surfaces;
static unsigned shared, copied;
/* Textures that are gone, while commands with them may still wait in Mesa or run. iOS gets the surface back when they are done,
 * or it would give its memory to the next one too early. */
static struct leaving { struct leaving *next; IOSurfaceRef from; struct context *by; } *leaving;
static unsigned leaving_count;
static void let_leave(const struct context *by) {
    struct leaving *mine = 0;
    pthread_mutex_lock(&lock);
    for (struct leaving **at = &leaving; *at;) {
        struct leaving *l = *at;
        if (l->by != by) {
            at = &l->next;
            continue;
        }
        *at = l->next;
        l->next = mine;
        mine = l;
        leaving_count--;
    }
    pthread_mutex_unlock(&lock);
    while (mine) {
        struct leaving *l = mine;
        mine = l->next;
        CFRelease(l->from);
        free(l);
    }
}

static struct surface **find(GLuint texture) { /* with the lock */
    struct surface **s = &surfaces;
    while (*s && ((*s)->texture != texture || (*s)->group != here->group)) s = &(*s)->next;
    return s;
}
static void drop(struct surface **at) { /* with the lock. Mesa's texture keeps its own hold of the memory */
    struct surface *s = *at;
    *at = s->next;
    struct leaving *l = s->copy || !here ? 0 : malloc(sizeof *l);
    if (s->copy) {
        copied--;
        pipe_resource_reference(&s->copy, 0);
    } else shared--;
    if (l) {
        *l = (struct leaving){leaving, s->from, here};
        leaving = l;
        leaving_count++;
    } else CFRelease(s->from);
    free(s);
}
static void lose(GLuint texture) {
    pthread_mutex_lock(&lock);
    struct surface **at = find(texture);
    if (*at) drop(at);
    pthread_mutex_unlock(&lock);
}
static uint8_t *memory_of(const struct surface *s, uint32_t *row, uint32_t *rows) {
    bool planes = IOSurfaceGetPlaneCount(s->from) != 0;
    *row = (uint32_t)(planes ? IOSurfaceGetBytesPerRowOfPlane(s->from, s->plane) : IOSurfaceGetBytesPerRow(s->from));
    *rows = (uint32_t)(planes ? IOSurfaceGetHeightOfPlane(s->from, s->plane) : IOSurfaceGetHeight(s->from));
    return planes ? IOSurfaceGetBaseAddressOfPlane(s->from, s->plane) : IOSurfaceGetBaseAddress(s->from);
}
static void copy_again(struct surface *s) {
    uint32_t row, rows;
    const uint8_t *memory = memory_of(s, &row, &rows);
    s->seed = IOSurfaceGetSeed(s->from);
    struct pipe_box all;
    u_box_2d(0, 0, (int)s->width, (int)s->height, &all);
    struct pipe_context *pipe = here->st->pipe;
    pipe->texture_subdata(pipe, s->copy, 0, PIPE_MAP_WRITE, &all, memory, row, 0);
}

static enum pipe_format format_of(GLint inside, GLenum format, GLenum type) {
    if (type == GL_UNSIGNED_INT_8_8_8_8_REV) type = GL_UNSIGNED_BYTE; /* the same bytes here */
    if (type == GL_UNSIGNED_SHORT_5_6_5 && format == GL_RGB) return PIPE_FORMAT_B5G6R5_UNORM;
    if (type != GL_UNSIGNED_BYTE) return PIPE_FORMAT_NONE;
    switch (format) {
    case GL_BGRA: return inside == GL_RGB ? PIPE_FORMAT_B8G8R8X8_UNORM : PIPE_FORMAT_B8G8R8A8_UNORM;
    case GL_RGBA: return inside == GL_RGB ? PIPE_FORMAT_R8G8B8X8_UNORM : PIPE_FORMAT_R8G8B8A8_UNORM;
    case GL_ALPHA: return PIPE_FORMAT_A8_UNORM;
    case GL_LUMINANCE: return PIPE_FORMAT_L8_UNORM;
    case GL_LUMINANCE_ALPHA: return PIPE_FORMAT_L8A8_UNORM;
    case GL_RED: return PIPE_FORMAT_R8_UNORM;
    case GL_RG: return PIPE_FORMAT_R8G8_UNORM;
    default: return PIPE_FORMAT_NONE;
    }
}

static bool surface_into_texture(IOSurfaceRef from, GLenum target, GLint inside, uint32_t width, uint32_t height, GLenum format, GLenum type, uint32_t plane) {
    static unsigned refused, told;
    struct st_context *st = here->st;
    enum pipe_format pipe_format = format_of(inside, format, type);
    struct surface like = {.group = here->group, .from = from, .width = width, .height = height, .plane = plane, .format = pipe_format};
    uint32_t row, rows, size = util_format_get_blocksize(pipe_format);
    uint8_t *memory = memory_of(&like, &row, &rows);
    if (target != GL_TEXTURE_2D || !pipe_format || !memory || !width || !height || height > rows || (uint64_t)width * size > row ||
        !st->screen->is_format_supported(st->screen, pipe_format, PIPE_TEXTURE_2D, 0, 0, PIPE_BIND_SAMPLER_VIEW)) {
        if (refused++ < 20) say("REFUSED: surface %u x %u, row %u, %x %x %x %x, plane %u", width, height, row, target, inside, format, type, plane);
        return false;
    }
    GLint texture = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
    like.texture = (GLuint)texture;

    pthread_mutex_lock(&lock);
    struct surface *s = *find(like.texture);
    if (s && s->from == from && s->width == width && s->height == height && s->plane == plane && s->format == like.format) {
        if (s->copy && s->seed != IOSurfaceGetSeed(from)) copy_again(s);
        pthread_mutex_unlock(&lock);
        return true;
    }
    pthread_mutex_unlock(&lock);

    struct pipe_resource *resource = 0;
    bool target_too = !(row % (32 * size));
    if (!((uintptr_t)memory & 31 || row & 31)) resource = mesa_own_picture(memory, width, height, row, pipe_format, target_too);
    if (!resource) {
        const struct pipe_resource about = {.target = PIPE_TEXTURE_2D, .format = pipe_format, .width0 = width, .height0 = (uint16_t)height, .depth0 = 1, .array_size = 1,
                                            .bind = PIPE_BIND_SAMPLER_VIEW};
        if (!(resource = st->screen->resource_create(st->screen, &about))) {
            if (refused++ < 20) say("REFUSED: no memory for a surface of %u x %u", width, height);
            return false;
        }
        pipe_resource_reference(&like.copy, resource);
    }
    st_context_teximage(st, GL_TEXTURE_2D, 0, pipe_format, resource, false);
    pipe_resource_reference(&resource, 0);
    if (like.copy) copy_again(&like);
    CFRetain(from);
    if (!(s = malloc(sizeof *s))) abort();
    pthread_mutex_lock(&lock);
    struct surface **old = find(like.texture);
    if (*old) drop(old);
    *s = like;
    s->next = surfaces;
    surfaces = s;
    if (like.copy) copied++;
    else shared++;
    if (told < 24 || like.copy) {
        if (told++ < 60) say("surface %u x %u, row %u, at %p, %x: %s; %u shared, %u copied", width, height, row, memory, format, like.copy ? "COPIED" : "shared", shared, copied);
    }
    pthread_mutex_unlock(&lock);
    return true;
}

/* ---- functions that need more than Mesa's of the same name ---- */
static uint64_t now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}
/* QuartzCore asks for hardly any of its errors, so they are told here. */
static void tell_error(GLenum error, const char *where) {
    static unsigned told;
    if (!error || told++ >= 20) return;
    say("ERROR %x, seen at %s", error, where);
    char text[100];
    for (int n = 0; n < 8 && glGetDebugMessageLog(1, sizeof text, 0, 0, 0, 0, 0, text); n++) say("| %s", text);
}
static GLenum our_GetError(void) {
    GLenum error = glGetError();
    tell_error(error, "glGetError");
    return error;
}

struct count { unsigned times, empty, jobs; uint64_t waited, longest, sending; }; /* sending: the part of waited before Mesa has given everything to the GPU */
static void tell_count(const char *what, uint64_t time, const struct count *c) {
    unsigned full = c->times - c->empty;
    say("%s %u ms: %u done, %u empty; %u us each, %u of it sending, %u at most; %u jobs", what, (uint32_t)(time / 1000), full, c->empty,
        (uint32_t)(c->waited / (full ? full : 1)), (uint32_t)(c->sending / (full ? full : 1)), (uint32_t)c->longest, c->jobs);
}
/* iOS shows a surface right after glFlush, without asking whether the GPU is done, and reads with the processor. */
static void all_done(void) {
    static struct count all, some; /* since the start, and since the last line in the log */
    static uint64_t since, began;
    static unsigned bad, jobs;
    static GLenum error;
    if (here->st->ctx->ErrorValue != error) tell_error(error = here->st->ctx->ErrorValue, "the end of a picture"); /* it stays for glGetError */
    explain(false);
    pictures = true;
    uint64_t from = now();
    if (!began) began = since = from;
    glFlush();
    uint64_t sent = now();
    glFinish();
    drmAwaitJobs();
    if (leaving) let_leave(here);
    uint64_t to = now(), took = to - from;
    struct drm_state d;
    drmState(&d);
    pthread_mutex_lock(&lock);
    unsigned more = d.jobs - jobs;
    jobs = d.jobs;
    struct count *const both[] = {&all, &some};
    for (int i = 0; i < 2; i++) {
        struct count *c = both[i];
        c->times++;
        c->empty += !more;
        c->jobs += more;
        if (more) c->waited += took, c->sending += sent - from;
        if (more && took > c->longest) c->longest = took;
    }
    const struct count total = all, last = some;
    uint64_t span = to - since;
    bool tell = total.times == 1 || total.times == 100 || span >= 10000000, worse = d.problems != bad;
    if (tell) {
        since = to;
        some = (struct count){0};
    }
    bad = d.problems;
    pthread_mutex_unlock(&lock);
    static unsigned told;
    if (worse && told++ < 20) say("BAD JOB: %u of %u, the first: %x at %x", d.problems, d.jobs, d.first_problem, d.wrong);
    if (!tell) return;
    tell_count("last", span, &last);
    tell_count("all", to - began, &total);
    say("%u shared, %u copied; %u buffers, %u KB, %u at most, %u refused; %u bad", shared, copied, d.buffers, d.bytes >> 10, d.most_bytes >> 10, d.refused, d.problems);
}
static void our_Flush(void) { all_done(); }
static void our_Finish(void) { all_done(); }

/* Fences: everything before one is done as soon as it is there. */
static GLsync our_FenceSync(GLenum condition, GLbitfield flags) {
    (void)condition;
    (void)flags;
    all_done();
    return (GLsync)(uintptr_t)16;
}
static GLenum our_ClientWaitSync(GLsync sync, GLbitfield flags, GLuint64 timeout) { (void)sync; (void)flags; (void)timeout; return GL_ALREADY_SIGNALED; }
static void our_WaitSync(GLsync sync, GLbitfield flags, GLuint64 timeout) { (void)sync; (void)flags; (void)timeout; }
static void our_DeleteSync(GLsync sync) { (void)sync; }
static GLboolean our_IsSync(GLsync sync) { return sync == (GLsync)(uintptr_t)16; }
static void our_GetSynciv(GLsync sync, GLenum what, GLsizei room, GLsizei *length, GLint *values) {
    (void)sync;
    if (room > 0) *values = what == GL_OBJECT_TYPE ? GL_SYNC_FENCE : what == GL_SYNC_STATUS ? GL_SIGNALED : what == GL_SYNC_CONDITION ? GL_SYNC_GPU_COMMANDS_COMPLETE : 0;
    if (length) *length = room > 0;
}
static GLuint fences;
static void our_GenFencesAPPLE(GLsizei n, GLuint *names) { while (n-- > 0) *names++ = ++fences; }
static void our_DeleteFencesAPPLE(GLsizei n, const GLuint *names) { (void)n; (void)names; }
static void our_SetFenceAPPLE(GLuint fence) { (void)fence; all_done(); }
static GLboolean our_IsFenceAPPLE(GLuint fence) { return fence && fence <= fences; }
static GLboolean our_TestFenceAPPLE(GLuint fence) { (void)fence; return GL_TRUE; }
static void our_FinishFenceAPPLE(GLuint fence) { (void)fence; }
static GLboolean our_TestObjectAPPLE(GLenum kind, GLuint name) { (void)kind; (void)name; all_done(); return GL_TRUE; }
static void our_FinishObjectAPPLE(GLenum kind, GLint name) { (void)kind; (void)name; all_done(); }

static const GLubyte *our_GetString(GLenum what) {
    if (what == 0x8A1E) return (const GLubyte *)""; /* a second list of extensions, which QuartzCore looks through after GL_EXTENSIONS (0x22f3e238, 0x22f3e716) */
    const GLubyte *mesas = glGetString(what);
    static const char more[] = " GL_APPLE_texture_format_BGRA8888";
    static char *all;
    if (what != GL_EXTENSIONS || !mesas) return mesas;
    pthread_mutex_lock(&lock);
    if (!all && (all = malloc(strlen((const char *)mesas) + sizeof more))) strcat(strcpy(all, (const char *)mesas), more);
    pthread_mutex_unlock(&lock);
    return all ? (const GLubyte *)all : mesas;
}

/* Apple's glDeleteShader and glDeleteProgram go through the same place in the table (0x22687972, 0x2268793a), and Mesa's glDeleteProgram
 * refuses a shader with GL_INVALID_OPERATION (shaderobj.c:454). Both kinds share their names, so there is only one it can be. */
static void our_DeleteProgram(GLuint name) {
    if (glIsShader(name)) glDeleteShader(name);
    else glDeleteProgram(name);
}

/* Shaders. QuartzCore doesn't look whether they work: then a layer would just be missing. */
static void our_ShaderSource(GLuint shader, GLsizei count, const GLchar *const *parts, const GLint *lengths) {
    GLint kind = 0;
    glGetShaderiv(shader, GL_SHADER_TYPE, &kind);
    char *text = parts && count > 0 ? apple_shader(kind == GL_FRAGMENT_SHADER, count, parts, lengths) : 0;
    if (text) glShaderSource(shader, 1, (const GLchar *const *)&text, 0);
    else glShaderSource(shader, count, parts, lengths);
    free(text);
}
static void tell_lines(const char *text, unsigned most) { /* as many as fit into a line of the log each */
    for (unsigned n = 0; *text && n < most; n++) {
        size_t length = strcspn(text, "\n"), part = length > 90 ? 90 : length;
        say("| %.*s", (int)part, text);
        text += part;
        if (*text == '\n') text++;
    }
}
static void our_CompileShader(GLuint shader) {
    static unsigned told;
    GLint good = 0;
    glCompileShader(shader);
    glGetShaderiv(shader, GL_COMPILE_STATUS, &good);
    if (good || told++ >= 8) return;
    char text[4096] = "";
    say("BAD SHADER: %u doesn't compile", shader);
    glGetShaderInfoLog(shader, sizeof text, 0, text);
    tell_lines(text, 4);
    glGetShaderSource(shader, sizeof text, 0, text);
    tell_lines(text, 60);
}
static void our_LinkProgram(GLuint program) {
    static unsigned told;
    GLint good = 0;
    glLinkProgram(program);
    glGetProgramiv(program, GL_LINK_STATUS, &good);
    if (good || told++ >= 8) return;
    char text[512] = "";
    say("BAD PROGRAM: %u doesn't link", program);
    glGetProgramInfoLog(program, sizeof text, 0, text);
    tell_lines(text, 4);
}

/* Apple's rules for textures: BGRA is a format of the data, RGBA the one inside; and with a size, as in OpenGL ES 3. */
static void as_mesa_wants(GLint *inside, GLenum format, GLenum *type) {
    if (*type == GL_UNSIGNED_INT_8_8_8_8_REV) *type = GL_UNSIGNED_BYTE;
    if (!inside) return;
    switch (*inside) {
    case GL_RGBA: case GL_RGBA8: case GL_BGRA8_EXT: case GL_RGBA4: case GL_RGB5_A1: *inside = format == GL_BGRA ? GL_BGRA : GL_RGBA; break;
    case GL_RGB8: case GL_RGB565: *inside = GL_RGB; break;
    case GL_R8: *inside = GL_RED; break;
    case GL_RG8: *inside = GL_RG; break;
    case GL_ALPHA8: *inside = GL_ALPHA; break;
    case GL_LUMINANCE8: *inside = GL_LUMINANCE; break;
    case GL_LUMINANCE8_ALPHA8: *inside = GL_LUMINANCE_ALPHA; break;
    }
}
static void our_TexImage2D(GLenum target, GLint level, GLint inside, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const void *pixels) {
    if (surfaces && target == GL_TEXTURE_2D) {
        GLint texture = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
        lose((GLuint)texture);
    }
    as_mesa_wants(&inside, format, &type);
    glTexImage2D(target, level, inside, width, height, border, format, type, pixels);
}
static void our_TexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, const void *pixels) {
    as_mesa_wants(0, format, &type);
    glTexSubImage2D(target, level, x, y, width, height, format, type, pixels);
}
static void our_BindTexture(GLenum target, GLuint texture) {
    if (__builtin_expect(copied, 0) && target == GL_TEXTURE_2D) { /* has somebody written into the surface? */
        pthread_mutex_lock(&lock);
        struct surface *s = *find(texture);
        if (s && s->copy && s->seed != IOSurfaceGetSeed(s->from)) copy_again(s);
        pthread_mutex_unlock(&lock);
    }
    glBindTexture(target, texture);
}
static void our_DeleteTextures(GLsizei n, const GLuint *textures) {
    for (GLsizei i = 0; surfaces && i < n; i++) lose(textures[i]);
    glDeleteTextures(n, textures);
    if (leaving_count >= 64) all_done(); /* the kernel part takes 512 surfaces at once */
}

/* QuartzCore tells the PowerVR something about surfaces whose sides are multiples of 32 (0x22f4b0f0, its only call): 0x8A79 is 0x8A7A or 0x8A7D.
 * Mesa doesn't know it, and nothing was missing without it (logs/m6-l-1.txt: error 502). */
static void our_FramebufferParameteriAPPLE(GLenum target, GLenum what, GLint value) {
    if (what != 0x8A79) glFramebufferParameteri(target, what, value);
}

#include "gl_table.h"

/* ---- EAGLContext's own methods ---- */
void *objc_getClass(const char *), *sel_registerName(const char *), *class_getInstanceMethod(void *, void *), *class_getClassMethod(void *, void *);
void *method_setImplementation(void *, void *);
static void *(*get_macro)(void *, void *), *(*common_init)(void *, void *, uint32_t, void *);
static signed char (*set_current)(void *, void *, void *);

static void install(uint8_t *macro) {
    pthread_mutex_lock(&lock);
    struct context *c = contexts;
    while (c && c->engine != *(void **)macro) c = c->next;
    if (c) c->macro = macro;
    pthread_mutex_unlock(&lock);
    if (!c) return;
    for (unsigned i = 0; i < sizeof table / sizeof *table; i++) *(void **)(macro - MACRO + table[i].at) = table[i].function;
}
static void *new_get_macro(void *self, void *name) {
    uint8_t *macro = get_macro(self, name);
    if (macro) install(macro);
    return macro;
}
/* A program's first context is already in commonInit... when this bundle is loaded, so that one gets its table here. */
static signed char new_set_current(void *class, void *name, void *context) {
    uint8_t *macro = context ? get_macro(context, sel_registerName("getMacroContextPrivate")) : 0;
    if (macro && *(void **)(macro - MACRO + table->at) != table->function) install(macro);
    if (!context && here) { /* perhaps the thread ends, and then nobody else would take it away */
        struct context *old = here;
        st_api_make_current(0, 0, 0);
        here = 0;
        leave(old);
    }
    return set_current(class, name, context);
}
static void *new_common_init(void *self, void *name, uint32_t api, void *properties) {
    void *done = common_init(self, name, api, properties);
    uint8_t *macro = done ? get_macro(done, sel_registerName("getMacroContextPrivate")) : 0;
    say("EAGLContext for OpenGL ES %u: %s", api, macro ? "good" : "none");
    if (macro) install(macro);
    return done;
}
static signed char new_tex_image(void *self, void *name, IOSurfaceRef surface, uint32_t target, uint32_t inside, uint32_t width, uint32_t height, uint32_t format, uint32_t type,
                                 uint32_t plane, uint32_t inverted) {
    static unsigned times;
    (void)name;
    if (inverted && times++ < 5) say("MISSING: a surface upside down");
    void **macro = get_macro(self, sel_registerName("getMacroContextPrivate"));
    return surface && macro && enter(*macro) && surface_into_texture(surface, target, (GLint)inside, width, height, format, type, plane);
}
static void *replace(void *(*find_method)(void *, void *), void *class, const char *name, void *by) {
    void *method = find_method(class, sel_registerName(name));
    return method ? method_setImplementation(method, by) : 0;
}

/* ---- for gl_driver.c ---- */
/* libGFXShared lets go of the bundle when a context can't be made, and QuartzCore tries again at every picture. So stay loaded. */
__attribute__((constructor)) static void stay(void) {
    Dl_info about;
    if (dladdr((void *)stay, &about) && about.dli_fname) dlopen(about.dli_fname, RTLD_LAZY | RTLD_NODELETE);
}

/* A service that crashes leaves nothing in the log. Then iOS's own way goes on. */
static void crashed(int number, siginfo_t *about, void *place) {
    static volatile int again;
    const ucontext_t *u = place;
    Dl_info ours = {0};
    signal(number, SIG_DFL);
    if (__sync_lock_test_and_set(&again, 1)) return;
    dladdr((void *)crashed, &ours);
    say("CRASHED: signal %d at %p; pc %x lr %x sp %x, our bundle at %p", number, about ? about->si_addr : 0, u->uc_mcontext->__ss.__pc, u->uc_mcontext->__ss.__lr,
        u->uc_mcontext->__ss.__sp, ours.dli_fbase);
    unsigned frame = u->uc_mcontext->__ss.__r[7], stack = u->uc_mcontext->__ss.__sp;
    for (int i = 0; i < 12 && frame >= stack && frame < stack + 0x40000 && !(frame & 3); i++) { /* the callers */
        const unsigned *f = (const unsigned *)(uintptr_t)frame;
        say("| from %x", f[1]);
        if (f[0] <= frame) break;
        frame = f[0];
    }
    if (number == SIGABRT) raise(number); /* the others happen again by themselves */
}
static void watch(void) {
    static const int which[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGABRT};
    for (unsigned i = 0; i < sizeof which / sizeof *which; i++) {
        struct sigaction before, ours = {.sa_sigaction = crashed, .sa_flags = SA_SIGINFO};
        if (!sigaction(which[i], 0, &before) && before.sa_handler == SIG_DFL) sigaction(which[i], &ours, 0);
    }
}

bool glue_start(void) {
    watch();
    void *class = objc_getClass("EAGLContext");
    if (!class || !mesa_screen()) {
        say("%s", class ? "Mesa doesn't start" : "no EAGLContext");
        return false;
    }
    get_macro = replace(class_getInstanceMethod, class, "getMacroContextPrivate", (void *)new_get_macro);
    common_init = replace(class_getInstanceMethod, class, "commonInitWithAPI:properties:", (void *)new_common_init);
    void *surfaces_too = replace(class_getInstanceMethod, class, "texImageIOSurface:target:internalFormat:width:height:format:type:plane:invert:", (void *)new_tex_image);
    set_current = replace(class_getClassMethod, class, "setCurrentContext:", (void *)new_set_current);
    if (get_macro && common_init && set_current && surfaces_too) return true;
    say("EAGLContext's methods aren't there");
    return false;
}

void *glue_new_context(void *engine, void *group) {
    struct context *c = calloc(1, sizeof *c);
    if (!c) return 0;
    pthread_mutex_lock(&lock);
    struct context *other = contexts;
    while (other && other->group != group) other = other->next;
    c->st = mesa_context(other ? other->st : 0);
    if (c->st) {
        c->engine = engine;
        c->group = group;
        c->next = contexts;
        contexts = c;
    }
    pthread_mutex_unlock(&lock);
    if (c->st) return c;
    say("Mesa gives no context");
    free(c);
    return 0;
}

void glue_end_context(void *context) {
    struct context *c = context, *old = 0;
    if (here == c) {
        glFinish();
        st_api_make_current(0, 0, 0);
        here = 0;
        old = c;
    }
    pthread_mutex_lock(&lock);
    struct context **at = &contexts;
    while (*at != c) at = &(*at)->next;
    *at = c->next;
    void *group = c->group;
    struct context *other = contexts;
    while (other && other->group != group) other = other->next;
    for (struct surface **s = &surfaces; !other && *s;) {
        if ((*s)->group == group) drop(s);
        else s = &(*s)->next;
    }
    c->engine = 0;
    if (!old) c->threads++; /* leave() takes one away */
    pthread_mutex_unlock(&lock);
    drmAwaitJobs();
    let_leave(c);
    leave(c);
}

void glue_table(void *context) {
    struct context *c = context;
    if (c->macro) install(c->macro);
}
