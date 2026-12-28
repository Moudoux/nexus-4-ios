/* Draws through iOS's own OpenGL, the way QuartzCore does: an EAGLContext, surfaces of iOS as textures and as the picture, blended
 * rectangles, glFlush, and then the processor looks at every pixel at once. Behind it is Mesa in our bundle (user/gl/gl_driver.c).
 * Part of touchd (user/build.py --gl), which gputest.c starts again as "ptpd --gltest TEST". Every test is a process of its own.
 *
 * probe/emulate_gl.py runs the same program with a stand-in for GLEngine and IOSurface; the gl functions are Apple's own code there too. */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wunused-const-variable"
#pragma clang diagnostic ignored "-Wunused-variable"
#include "gpu_draw_picture.h"
#include "shaders.h"
#pragma clang diagnostic pop

typedef const void *ref;
extern const char kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks;
ref CFDictionaryCreateMutable(ref, long, const void *, const void *), CFNumberCreate(ref, long, const void *), CFStringCreateWithCString(ref, const char *, uint32_t);
void CFDictionarySetValue(ref, ref, ref);
void CFRelease(ref);
void *dlopen(const char *, int), *dlsym(void *, const char *);
const char *dlerror(void), *getprogname(void);
int vsnprintf(char *, size_t, const char *, va_list), strcmp(const char *, const char *);
uint64_t mach_absolute_time(void);
uint32_t microseconds_since(uint64_t); /* gputest.c */
int pthread_create(void **, const void *, void *(*)(void *), void *), pthread_join(void *, void **);
void *memset(void *, int, size_t);
void *mmap(void *, size_t, int, int, int, int64_t);
int mprotect(void *, size_t, int);
void _exit(int) __attribute__((noreturn));
void say(const char *); /* touchd.c */

static void tell(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void tell(const char *format, ...) {
    char line[120] = "gltest: ";
    va_list rest;
    va_start(rest, format);
    vsnprintf(line + 8, sizeof line - 8, format, rest);
    va_end(rest);
    say(line);
}
static void need(int good, const char *what, uint32_t a, uint32_t b) {
    if (good) return;
    tell("WRONG: %s %x %x", what, (unsigned)a, (unsigned)b);
    _exit(1);
}

/* ---- iOS's libraries, only opened by the test ---- */
#define GL_FUNCTIONS(X)                                                                                                                       \
    X(uint32_t, CreateShader, (uint32_t)) X(void, ShaderSource, (uint32_t, int, const char *const *, const int *)) X(void, CompileShader, (uint32_t)) \
    X(void, GetShaderiv, (uint32_t, uint32_t, int *)) X(uint32_t, CreateProgram, (void)) X(void, AttachShader, (uint32_t, uint32_t))          \
    X(void, BindAttribLocation, (uint32_t, uint32_t, const char *)) X(void, LinkProgram, (uint32_t)) X(void, GetProgramiv, (uint32_t, uint32_t, int *)) \
    X(int, GetUniformLocation, (uint32_t, const char *)) X(void, UseProgram, (uint32_t)) X(void, Uniform4f, (int, float, float, float, float)) \
    X(void, EnableVertexAttribArray, (uint32_t)) X(void, VertexAttribPointer, (uint32_t, int, uint32_t, int, int, const void *))              \
    X(void, Viewport, (int, int, int, int)) X(void, Disable, (uint32_t)) X(void, Enable, (uint32_t)) X(void, BlendFunc, (uint32_t, uint32_t)) \
    X(void, GenTextures, (int, uint32_t *)) X(void, BindTexture, (uint32_t, uint32_t)) X(void, TexParameteri, (uint32_t, uint32_t, int))      \
    X(void, DeleteTextures, (int, const uint32_t *)) X(void, GenFramebuffers, (int, uint32_t *)) X(void, BindFramebuffer, (uint32_t, uint32_t)) \
    X(void, FramebufferTexture2D, (uint32_t, uint32_t, uint32_t, uint32_t, int)) X(uint32_t, CheckFramebufferStatus, (uint32_t))              \
    X(void, ClearColor, (float, float, float, float)) X(void, Clear, (uint32_t)) X(void, DrawArrays, (uint32_t, int, int)) X(void, Flush, (void)) \
    X(uint32_t, GetError, (void)) X(const char *, GetString, (uint32_t)) X(void, DeleteShader, (uint32_t)) X(void, DeleteProgram, (uint32_t))  \
    X(unsigned char, IsShader, (uint32_t)) X(unsigned char, IsProgram, (uint32_t))
#define DECLARE(type, name, arguments) static type(*gl##name) arguments;
GL_FUNCTIONS(DECLARE)
enum { TRIANGLES = 4, TEXTURE_2D = 0xDE1, UBYTE = 0x1401, FLOAT = 0x1406, RGBA = 0x1908, BGRA = 0x80E1, WORDS = 0x8367 /* 8_8_8_8_REV */,
       NEAREST = 0x2600, FRAMEBUFFER = 0x8D40, COLOUR_0 = 0x8CE0, COMPLETE = 0x8CD5, BLEND = 0xBE2, DITHER = 0xBD0, ONE = 1, ONE_MINUS_ALPHA = 0x303 };

static void *surfaces, *(*get_class)(const char *), *(*selector)(const char *), *send;
static ref (*surface_create)(ref);
static uint8_t *(*surface_base)(ref);
static size_t (*surface_row)(ref);
static int (*surface_lock)(ref, uint32_t, uint32_t *), (*surface_unlock)(ref, uint32_t, uint32_t *);
#define SEND(type, ...) ((type(*)(void *, void *, ##__VA_ARGS__))send)

static void *library(const char *path) {
    void *it = dlopen(path, 1);
    if (!it) say(dlerror());
    need(it != 0, "a library", 0, 0);
    return it;
}
static void *function(void *from, const char *name) {
    void *it = dlsym(from, name);
    if (!it) say(name);
    need(it != 0, "a function", 0, 0);
    return it;
}
static void libraries(void) {
    void *gl = library("/System/Library/Frameworks/OpenGLES.framework/OpenGLES"), *objc = library("/usr/lib/libobjc.A.dylib");
    surfaces = library("/System/Library/PrivateFrameworks/IOSurface.framework/IOSurface");
#define LOAD(type, name, arguments) gl##name = (type(*) arguments)function(gl, "gl" #name);
    GL_FUNCTIONS(LOAD)
    get_class = (void *(*)(const char *))function(objc, "objc_getClass");
    selector = (void *(*)(const char *))function(objc, "sel_registerName");
    send = function(objc, "objc_msgSend");
    surface_create = (ref(*)(ref))function(surfaces, "IOSurfaceCreate");
    surface_base = (uint8_t *(*)(ref))function(surfaces, "IOSurfaceGetBaseAddress");
    surface_row = (size_t(*)(ref))function(surfaces, "IOSurfaceGetBytesPerRow");
    surface_lock = (int (*)(ref, uint32_t, uint32_t *))function(surfaces, "IOSurfaceLock");
    surface_unlock = (int (*)(ref, uint32_t, uint32_t *))function(surfaces, "IOSurfaceUnlock");
}

/* ---- a surface: blue, green, red, alpha ---- */
struct picture { ref surface; uint32_t *at, row, width, height, texture; }; /* row: words */
static uint32_t turned(uint32_t c) { return (c & 0xFF00FF00) | (c >> 16 & 255) | (c & 255) << 16; } /* RGBA to BGRA and back */

static void set(ref about, const char *key, int32_t value) {
    ref n = CFNumberCreate(0, 3, &value);
    CFDictionarySetValue(about, *(const ref *)function(surfaces, key), n);
    CFRelease(n);
}
static struct picture picture_of(uint32_t width, uint32_t height, uint32_t row, void *memory) { /* row: bytes; memory: made of that, or 0 */
    ref about = CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    set(about, "kIOSurfaceWidth", (int32_t)width);
    set(about, "kIOSurfaceHeight", (int32_t)height);
    set(about, "kIOSurfaceBytesPerElement", 4);
    set(about, "kIOSurfaceBytesPerRow", (int32_t)row);
    set(about, "kIOSurfacePixelFormat", 0x42475241); /* BGRA */
    if (memory) { /* iOS 9 has no name for this key */
        ref key = CFStringCreateWithCString(0, "IOSurfaceAddress", 0x600), n = CFNumberCreate(0, 3, &memory);
        CFDictionarySetValue(about, key, n);
        CFRelease(key);
        CFRelease(n);
    }
    struct picture p = {.surface = surface_create(about), .width = width, .height = height};
    CFRelease(about);
    need(p.surface != 0, "IOSurfaceCreate", width, height);
    p.at = (uint32_t *)surface_base(p.surface);
    p.row = (uint32_t)surface_row(p.surface) / 4;
    need(p.at && p.row >= width, "a surface's memory", (uint32_t)p.at, p.row);
    return p;
}
static struct picture picture(uint32_t width, uint32_t height, uint32_t row) { return picture_of(width, height, row, 0); }
static void fill(const struct picture *p, uint32_t (*texel)(uint32_t x, uint32_t y, uint32_t what), uint32_t what) {
    need(!surface_lock(p->surface, 0, 0), "locking", 0, 0);
    for (uint32_t y = 0; y < p->height; y++)
        for (uint32_t x = 0; x < p->width; x++) p->at[y * p->row + x] = turned(texel(x, y, what));
    need(!surface_unlock(p->surface, 0, 0), "unlocking", 0, 0);
}

/* ---- a context, with what belongs to it ---- */
struct scene { void *context; uint32_t plain, gradient, textured, framebuffer; int plain_colour; struct picture to; };

/* What only Apple's compiler accepts, and QuartzCore needs: user/gl/apple_shader.h */
static const char apples_fs[] = "#define DITHER_SCALE 128\nvarying highp vec4 shade;\nuniform float threshold;\nvoid main() {\n"
                                "  lowp vec4 S = shade / DITHER_SCALE, D = shade;\n  gl_FragColor = S + D*(1 - S) + vec4(step(threshold, S.a));\n}\n";

static uint32_t shader(uint32_t kind, const char *text) {
    uint32_t s = glCreateShader(kind);
    int good = 0;
    glShaderSource(s, 1, &text, 0);
    glCompileShader(s);
    glGetShaderiv(s, 0x8B81, &good);
    need(good, "compiling", kind, glGetError());
    return s;
}
static uint32_t program(const char *pixels) {
    uint32_t p = glCreateProgram();
    int good = 0;
    glAttachShader(p, shader(0x8B31, corners_vs));
    glAttachShader(p, shader(0x8B30, pixels));
    glBindAttribLocation(p, 0, "place");
    glBindAttribLocation(p, 1, "colour");
    glLinkProgram(p);
    glGetProgramiv(p, 0x8B82, &good);
    need(good, "linking", 0, glGetError());
    return p;
}
static void use(const struct scene *s) {
    need(SEND(signed char, void *)(get_class("EAGLContext"), selector("setCurrentContext:"), s ? s->context : 0), "setCurrentContext", 0, 0);
}
static void as_texture(const struct scene *s, struct picture *p) {
    if (!p->texture) glGenTextures(1, &p->texture);
    glBindTexture(TEXTURE_2D, p->texture);
    for (uint32_t what = 0x2800; what < 0x2804; what++) glTexParameteri(TEXTURE_2D, what, what < 0x2802 ? NEAREST : 0x812F);
    int good = SEND(signed char, ref, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t)
        (s->context, selector("texImageIOSurface:target:internalFormat:width:height:format:type:plane:invert:"), p->surface, TEXTURE_2D, RGBA, p->width, p->height, BGRA, WORDS, 0, 0);
    need(good, "a surface as a texture", p->width, p->row);
}
static void begin(struct scene *s, void *group) { /* with a picture of its own to draw into */
    void *made = SEND(void *)(get_class("EAGLContext"), selector("alloc")), *name = selector(group ? "initWithAPI:sharegroup:" : "initWithAPI:");
    s->context = group ? SEND(void *, uint32_t, void *)(made, name, 2, group) : SEND(void *, uint32_t)(made, name, 2);
    need(s->context != 0, "no EAGLContext", 0, 0);
    use(s);
    s->plain = program(plain_fs);
    s->plain_colour = glGetUniformLocation(s->plain, "colour");
    s->gradient = program(gradient_fs);
    s->textured = program(texture_fs);
    program(apples_fs);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glDisable(DITHER);
    glViewport(0, 0, SIDE, SIDE);
    s->to = picture(SIDE, SIDE, SIDE * 4);
    as_texture(s, &s->to);
    glGenFramebuffers(1, &s->framebuffer);
    glBindFramebuffer(FRAMEBUFFER, s->framebuffer);
    glFramebufferTexture2D(FRAMEBUFFER, COLOUR_0, TEXTURE_2D, s->to.texture, 0);
    uint32_t status = glCheckFramebufferStatus(FRAMEBUFFER), error = glGetError();
    need(status == COMPLETE && !error, "the surface as the picture", status, error);
}

/* ---- drawing, and what should be there ---- */
struct result { uint32_t should[PIXELS]; uint8_t loose[PIXELS], covered[PIXELS]; }; /* as RGBA; loose: an edge went through its middle */
static struct result results[2];

static void part(uint32_t digits, float to[4]) { for (int i = 0; i < 4; i++) to[i] = (float)(digits >> (12 - 4 * i) & 15) / 5; }
static void clear_to(struct result *r, uint32_t digits) {
    float c[4];
    part(digits, c);
    glClearColor(c[0], c[1], c[2], c[3]);
    glClear(0x4000);
    for (uint32_t i = 0; i < PIXELS; i++) {
        r->should[i] = colour_of(digits);
        r->loose[i] = 0;
    }
}
static void corners_at(const void *words) { /* they stay in the program's memory */
    glVertexAttribPointer(0, 4, FLOAT, 0, 32, words);
    glVertexAttribPointer(1, 4, FLOAT, 0, 32, (const uint8_t *)words + 16);
}
static void plain(const struct scene *s, uint32_t digits) {
    float c[4];
    part(digits, c);
    glUseProgram(s->plain);
    glUniform4f(s->plain_colour, c[0], c[1], c[2], c[3]);
}
static void triangle(const struct scene *s, struct result *r, const struct triangle *t, uint32_t digits) {
    uint32_t words[CORNER_WORDS];
    make_corners(t, words);
    corners_at(words);
    plain(s, digits);
    glDrawArrays(TRIANGLES, 0, 3);
    cover(t, r->covered);
    for (uint32_t i = 0; i < PIXELS; i++) {
        if (r->covered[i] == INSIDE) {
            r->should[i] = colour_of(digits);
            r->loose[i] = 0;
        } else if (r->covered[i] == ON_EDGE) r->loose[i] = 1;
    }
}
static uint32_t over(uint32_t above, uint32_t below) { /* the colours above have their alpha in them already */
    uint32_t mixed = 0, rest = 255 - (above >> 24);
    for (uint32_t n = 0; n < 32; n += 8) {
        uint32_t sum = (above >> n & 255) + ((below >> n & 255) * rest + 127) / 255;
        mixed |= (sum > 255 ? 255 : sum) << n;
    }
    return mixed;
}
static uint32_t layer(uint32_t x, uint32_t y, uint32_t what) { /* another alpha in every column, 255 in some */
    uint32_t alpha = x % 5 == 4 ? 255 : (x * 7 + what * 31) % 256;
    return alpha << 24 | (y * 3 + what) % (alpha + 1) | ((x ^ y) * 5 % (alpha + 1)) << 8 | (what * 40 + x) % (alpha + 1) << 16;
}
/* A rectangle at x, y over what is there: a layer with `what` in it, or without one a colour. Two triangles, as QuartzCore's. */
static void rectangle(const struct scene *s, struct result *r, uint32_t x, uint32_t y, uint32_t width, uint32_t height, const struct picture *from, uint32_t what) {
    float corners[6][8];
    for (uint32_t i = 0; i < 6; i++) {
        uint32_t right = i == 1 || i == 2 || i == 4, down = i == 2 || i == 4 || i == 5;
        const float corner[8] = {(float)(x + right * width) / (SIDE / 2) - 1, (float)(y + down * height) / (SIDE / 2) - 1, 0, 1, (float)right, (float)down, 0, 1};
        for (uint32_t n = 0; n < 8; n++) corners[i][n] = corner[n];
    }
    corners_at(corners);
    if (from) {
        glUseProgram(s->textured);
        glBindTexture(TEXTURE_2D, from->texture);
    } else plain(s, what);
    glEnable(BLEND);
    glBlendFunc(ONE, ONE_MINUS_ALPHA);
    glDrawArrays(TRIANGLES, 0, 6);
    glDisable(BLEND);
    for (uint32_t row = y; row < y + height; row++)
        for (uint32_t column = x; column < x + width; column++) {
            uint32_t *to = &r->should[row * SIDE + column];
            *to = over(from ? layer(column - x, row - y, what) : colour_of(what), *to);
        }
}
static int far_off(uint32_t a, uint32_t b, int allowed) {
    for (int n = 0; n < 32; n += 8) {
        int d = (int)(a >> n & 255) - (int)(b >> n & 255);
        if (d > allowed || d < -allowed) return 1;
    }
    return 0;
}
static uint32_t flush_and_compare(const struct scene *s, const struct result *r, const char *what, int allowed) { /* returns how long glFlush took */
    uint64_t from = mach_absolute_time();
    uint32_t wrong = 0;
    glFlush();
    uint32_t took = microseconds_since(from);
    /* Without IOSurfaceLock: the screen doesn't lock it either. */
    for (uint32_t i = 0; i < PIXELS; i++) {
        uint32_t is = turned(s->to.at[i / SIDE * s->to.row + i % SIDE]);
        if (!r->loose[i] && far_off(is, r->should[i], allowed) && wrong++ < 6)
            tell("pixel %u, %u is %x, not %x", (unsigned)(i % SIDE), (unsigned)(i / SIDE), (unsigned)is, (unsigned)r->should[i]);
    }
    uint32_t error = glGetError();
    need(!wrong && !error, what, wrong, error);
    return took;
}

/* ---- the tests ---- */
static struct scene first_scene, second_scene;

static void surface(void) { /* triangles into a surface */
    struct scene *s = &first_scene;
    struct result *r = results;
    begin(s, 0);
    tell("%.40s, %.50s", glGetString(0x1F01), glGetString(0x1F02));
    /* The call QuartzCore makes for a surface whose sides are multiples of 32, the way it makes it: through the context's own table. */
    void **macro = SEND(void **)(s->context, selector("getMacroContextPrivate"));
    ((void (*)(void *, uint32_t, uint32_t, int))macro[4100 / 4])(macro[0], FRAMEBUFFER, 0x8A79, 0x8A7D);
    uint32_t error = glGetError();
    need(!error, "QuartzCore's hint", error, 0);
    /* Apple deletes shaders and programs through the same place of the table, and QuartzCore asks for a string that only Apple has. */
    uint32_t gone = shader(0x8B30, apples_fs), kept = shader(0x8B31, corners_vs), whole = program(apples_fs);
    glDeleteShader(gone);
    need(!glGetError() && !glIsShader(gone) && glIsShader(kept) && glIsProgram(whole), "glDeleteShader", gone, kept);
    glDeleteProgram(whole);
    need(!glGetError() && !glIsProgram(whole) && glIsShader(kept), "glDeleteProgram", whole, kept);
    glDeleteShader(kept);
    const char *second = glGetString(0x8A1E);
    error = glGetError();
    need(!error && second && !*second, "Apple's second list of extensions", error, 0);
    glEnable(0x1234); /* the log has to name this one */
    error = glGetError();
    need(error == 0x500, "a wrong glEnable", error, 0);
    clear_to(r, 0x1234);
    triangle(s, r, &first, 0x4321);
    tell("one triangle: good, %u us in glFlush", (unsigned)flush_and_compare(s, r, "one triangle", 0));
    uint32_t seed = 5;
    clear_to(r, 0x3333);
    for (uint32_t i = 0; i < 30; i++) {
        struct triangle t = some_triangle(&seed);
        triangle(s, r, &t, 0x1111 + (seed >> 8 & 0x3333));
    }
    tell("30 triangles: good, %u us in glFlush", (unsigned)flush_and_compare(s, r, "30 triangles", 0));
}

static void layers(void) { /* surfaces that the processor fills, over one another */
    struct scene *s = &first_scene;
    struct result *r = results;
    begin(s, 0);
    struct picture back = picture(SIDE, SIDE, SIDE * 4), wide = picture(104, 60, 104 * 4), small = picture(8, 8, 32);
    struct picture *all[] = {&back, &wide, &small};
    tell("surfaces at %x, %x, %x", (unsigned)(uintptr_t)back.at, (unsigned)(uintptr_t)wide.at, (unsigned)(uintptr_t)small.at);
    uint32_t longest = 0;
    for (uint32_t turn = 0; turn < 4; turn++) { /* from the second on, only the processor has changed them */
        for (uint32_t i = 0; i < 3; i++) {
            fill(all[i], layer, turn * 3 + i);
            if (!turn) as_texture(s, all[i]);
        }
        clear_to(r, 0x1231 + turn);
        rectangle(s, r, 0, 0, SIDE, SIDE, &back, turn * 3);
        rectangle(s, r, 20 + turn, 30, 104, 60, &wide, turn * 3 + 1);
        rectangle(s, r, 40, 70, 150, 90, 0, 0x1122); /* a colour with its alpha of 2/5 in it */
        rectangle(s, r, 90, 64 - turn, 104, 60, &wide, turn * 3 + 1);
        rectangle(s, r, 200, 200 + turn * 9, 8, 8, &small, turn * 3 + 2);
        uint32_t took = flush_and_compare(s, r, "layers", 5); /* each of five may be rounded another way */
        if (took > longest) longest = took;
    }
    tell("4 pictures of layers: good, %u us in glFlush at most", (unsigned)longest);
}

static void copied(void) { /* rows that the GPU can't read, so the bundle has to copy, and again after a change */
    struct scene *s = &first_scene;
    struct result *r = results;
    begin(s, 0);
    struct picture odd = picture(5, 20, 20);
    tell("a surface with rows of %u bytes at %x", (unsigned)odd.row * 4, (unsigned)(uintptr_t)odd.at);
    for (uint32_t turn = 0; turn < 3; turn++) {
        fill(&odd, layer, turn);
        if (!turn) as_texture(s, &odd);
        clear_to(r, 0x2222);
        rectangle(s, r, 100, 50, 5, 20, &odd, turn);
        flush_and_compare(s, r, "a surface with odd rows", 1);
    }
    tell("a surface with odd rows: good");
}

/* A surface made of memory that can only be read, like many that backboardd gets: the bundle has to share it, not copy it (the log says which). */
static void fixed(void) {
    struct scene *s = &first_scene;
    struct result *r = results;
    begin(s, 0);
    uint32_t *memory = mmap(0, 64 * 256, 3, 0x1002, -1, 0); /* MAP_ANON | MAP_PRIVATE */
    need(memory != (void *)-1, "mmap", 0, 0);
    for (uint32_t i = 0; i < 64 * 64; i++) memory[i] = turned(layer(i % 64, i / 64, 5));
    need(!mprotect(memory, 64 * 256, 1), "mprotect", 0, 0);
    struct picture p = picture_of(64, 64, 256, memory);
    tell("read-only memory at %x, its surface at %x", (unsigned)(uintptr_t)memory, (unsigned)(uintptr_t)p.at);
    as_texture(s, &p);
    for (uint32_t turn = 0; turn < 3; turn++) {
        clear_to(r, 0x1231 + turn);
        rectangle(s, r, 20 + turn * 50, 30, 64, 64, &p, 5);
        flush_and_compare(s, r, "a surface of read-only memory", 1);
    }
    for (uint32_t i = 0; i < 64 * 64; i++) need(memory[i] == turned(layer(i % 64, i / 64, 5)), "read-only memory has changed", i, memory[i]);
    tell("a surface of read-only memory: good");
}

static void *in_thread(void *with) {
    struct scene *s = with;
    uint32_t seed = 77;
    use(s);
    for (uint32_t turn = 0; turn < 3; turn++) {
        clear_to(&results[1], 0x4444);
        for (uint32_t i = 0; i < 5; i++) {
            struct triangle t = some_triangle(&seed);
            triangle(s, &results[1], &t, 0x1111 + (seed >> 8 & 0x3333));
        }
        flush_and_compare(s, &results[1], "in the second thread", 0);
    }
    use(0);
    return with;
}
static void contexts(void) { /* two, in turns, with textures of each other, and in two threads */
    struct scene *a = &first_scene, *b = &second_scene;
    begin(a, 0);
    begin(b, SEND(void *)(a->context, selector("sharegroup")));
    uint32_t seed = 21;
    use(a), clear_to(&results[0], 0x1111);
    use(b), clear_to(&results[1], 0x2222);
    for (uint32_t i = 0; i < 12; i++) {
        struct triangle t = some_triangle(&seed);
        use(i & 1 ? b : a);
        triangle(i & 1 ? b : a, &results[i & 1], &t, 0x1111 + (seed >> 8 & 0x3333));
    }
    use(a), flush_and_compare(a, &results[0], "the first context", 0);
    use(b), flush_and_compare(b, &results[1], "the second context", 0);
    tell("two contexts in turns: good");

    struct picture shared = picture(64, 64, 256);
    use(a), fill(&shared, layer, 3), as_texture(a, &shared);
    glFlush();
    use(b), clear_to(&results[1], 0x3333), rectangle(b, &results[1], 10, 10, 64, 64, &shared, 3);
    flush_and_compare(b, &results[1], "a texture of the other context", 1);
    use(0);

    void *thread, *back = 0;
    need(!pthread_create(&thread, 0, in_thread, b), "a thread", 0, 0);
    use(a);
    for (uint32_t turn = 0; turn < 3; turn++) {
        clear_to(&results[0], 0x3333);
        for (uint32_t i = 0; i < 5; i++) {
            struct triangle t = some_triangle(&seed);
            triangle(a, &results[0], &t, 0x1111 + (seed >> 8 & 0x3333));
        }
        flush_and_compare(a, &results[0], "beside the second thread", 0);
    }
    need(!pthread_join(thread, &back) && back == b, "the thread's end", 0, 0);
    use(0);
    SEND(void)(b->context, selector("release")); /* no thread has it any more, so all of it goes */
    use(a), clear_to(&results[0], 0x4321), triangle(a, &results[0], &first, 0x1234);
    flush_and_compare(a, &results[0], "after the other context's end", 0);
    tell("two threads, and one context after the other's end: good");
}

#define LAYERS 600u /* more than the kernel part maps at once (512) */
static void many(void) { /* layers come and go */
    struct scene *s = &first_scene;
    struct result *r = results;
    begin(s, 0);
    clear_to(r, 0x1234);
    for (uint32_t i = 0; i < LAYERS; i++) {
        struct picture p = picture(64, 16, 256);
        fill(&p, layer, i);
        as_texture(s, &p);
        rectangle(s, r, i * 37 % (SIDE - 64), i * 11 % (SIDE - 16), 64, 16, &p, i);
        if (i % 10 == 9) flush_and_compare(s, r, "layers that come and go", 8);
        for (uint32_t n = 0; i % 10 == 9 && n < PIXELS; n++) r->should[n] = turned(s->to.at[n / SIDE * s->to.row + n % SIDE]); /* so roundings don't add up */
        glBindTexture(TEXTURE_2D, 0);
        glDeleteTextures(1, &p.texture);
        CFRelease(p.surface);
    }
    tell("%u layers that come and go: good", LAYERS);
}

static const struct { const char *name; void (*run)(void); } tests[] = {{"surface", surface}, {"layers", layers}, {"copied", copied}, {"fixed", fixed}, {"contexts", contexts}, {"many", many}};

void gltest(const char *name) {
    uint64_t from = mach_absolute_time();
    for (uint32_t i = 0; i < sizeof tests / sizeof *tests; i++) {
        if (strcmp(name, tests[i].name)) continue;
        tell("%s, as %s", name, getprogname());
        libraries();
        tests[i].run();
        tell("%s: OK, %u ms", name, (unsigned)(microseconds_since(from) / 1000));
        _exit(0);
    }
    need(0, "no such test", 0, 0);
}
