/* Draws with Mesa and looks at every pixel. The same file runs in iOS, in the emulator and, with a pretended kernel part that
 * draws nothing, on this computer (tools/analysis/mesa_drm_test.sh: only what Mesa submits counts there).
 *
 *   mesatest TEST...        see `tests` at the end; FD_MESA_DEBUG=sysmem draws past the GPU's own memory */
#include <GLES2/gl2.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "drm_program.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function" /* the recorded commands: here they are Mesa's own */
#include "gpu_draw_picture.h"
#pragma clang diagnostic pop
#include "shaders.h"
#include "start.h"
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif

static int looks = 1; /* 0: nothing is really drawn */

static void say(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *format, ...) {
    char line[128] = "mesatest: ";
    va_list rest;
    va_start(rest, format);
    vsnprintf(line + 10, sizeof line - 10, format, rest);
    va_end(rest);
#ifdef __APPLE__
    sysctlbyname("kern.n4log", 0, 0, line, sizeof line);
#else
    puts(line);
    fflush(stdout);
#endif
}
static void need(int good, const char *what, uint32_t a, uint32_t b) {
    if (good) return;
    say("WRONG: %s %x %x", what, a, b);
    _exit(1);
}

/* ---- OpenGL ---- */
static GLuint plain_program, gradient_program, texture_program, corners;
static GLint plain_colour;

static GLuint shader(GLenum kind, const char *text) {
    GLuint s = glCreateShader(kind);
    glShaderSource(s, 1, &text, 0);
    glCompileShader(s);
    GLint good = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &good);
    need(good, "compiling", kind, 0);
    return s;
}
static GLuint program_of(const char *pixels) {
    GLuint p = glCreateProgram();
    glAttachShader(p, shader(GL_VERTEX_SHADER, corners_vs));
    glAttachShader(p, shader(GL_FRAGMENT_SHADER, pixels));
    glBindAttribLocation(p, 0, "place");
    glBindAttribLocation(p, 1, "colour");
    glLinkProgram(p);
    GLint good = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &good);
    need(good, "linking", 0, 0);
    return p;
}
static void enter(void) {
    int result = mesa_start();
    need(!result, "Mesa doesn't start", (uint32_t)result, 0);
    say("%s, %s", (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));
    plain_program = program_of(plain_fs);
    plain_colour = glGetUniformLocation(plain_program, "colour");
    gradient_program = program_of(gradient_fs);
    texture_program = program_of(texture_fs);
    glGenBuffers(1, &corners);
    glBindBuffer(GL_ARRAY_BUFFER, corners);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glDisable(GL_DITHER);
    glViewport(0, 0, SIDE, SIDE);
    need(!glGetError(), "setting up", 0, 0);
}
static GLuint new_texture(void) {
    GLuint texture;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return texture;
}
static void draw_into(GLuint texture) {
    GLuint target;
    glGenFramebuffers(1, &target);
    glBindFramebuffer(GL_FRAMEBUFFER, target);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    need(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "the picture as a target", glCheckFramebufferStatus(GL_FRAMEBUFFER), 0);
}
static void send(const uint32_t *words, uint32_t triangles) {
    glBufferData(GL_ARRAY_BUFFER, triangles * CORNER_WORDS * 4, words, GL_STREAM_DRAW);
    glVertexAttribPointer(0, 4, GL_FLOAT, 0, 32, 0);
    glVertexAttribPointer(1, 4, GL_FLOAT, 0, 32, (void *)16);
}
static void use_colour(uint32_t digits) {
    glUseProgram(plain_program);
    glUniform4f(plain_colour, (float)(digits >> 12) / 5, (float)(digits >> 8 & 15) / 5, (float)(digits >> 4 & 15) / 5, (float)(digits & 15) / 5);
}
static void draw(const struct triangle *t, uint32_t colour) { /* 0: the gradient */
    uint32_t words[CORNER_WORDS];
    make_corners(t, words);
    send(words, 1);
    if (colour) use_colour(colour);
    else glUseProgram(gradient_program);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

/* ---- the picture: a texture of Mesa's in GPU memory, or memory of iOS with a page before and after it ---- */
#define GUARD 1024u
static uint32_t *own, *is, should[PIXELS];
static uint8_t loose[PIXELS], covered[PIXELS]; /* loose: an edge went through its middle, so it may have either colour */

static void new_picture(int in_own) {
    enter();
    GLuint texture = new_texture();
    if (in_own) {
        own = mmap(0, (PIXELS + 2 * GUARD) * 4, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        need(own != MAP_FAILED, "mmap", 0, 0);
        for (uint32_t i = 0; i < PIXELS + 2 * GUARD; i++) own[i] = EMPTY(i);
        int result = mesa_own_texture(own + GUARD, SIDE, SIDE);
        need(!result, "its own memory as a picture", (uint32_t)result, 0);
    } else glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, SIDE, SIDE, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
    is = malloc(PIXELS * 4);
    draw_into(texture);
}
static void clear_to(uint32_t digits) {
    glClearColor((float)(digits >> 12) / 5, (float)(digits >> 8 & 15) / 5, (float)(digits >> 4 & 15) / 5, (float)(digits & 15) / 5);
    glClear(GL_COLOR_BUFFER_BIT);
    for (uint32_t i = 0; i < PIXELS; i++) should[i] = colour_of(digits);
    memset(loose, 0, sizeof loose);
}
static void expect(const struct triangle *t, uint32_t colour) {
    cover(t, covered);
    for (uint32_t i = 0; i < PIXELS; i++) {
        if (covered[i] == INSIDE) {
            should[i] = colour;
            loose[i] = 0;
        } else if (covered[i] == ON_EDGE) loose[i] = 1;
    }
}
static void take(void) { /* the finished picture */
    if (own) {
        glFinish();
        drmAwaitJobs();
        memcpy(is, own + GUARD, PIXELS * 4);
        for (uint32_t i = 0; i < GUARD; i++) {
            uint32_t end = PIXELS + GUARD + i;
            need(own[i] == EMPTY(i) && own[end] == EMPTY(end), "the page before or after the picture", own[i], own[end]);
        }
    } else glReadPixels(0, 0, SIDE, SIDE, GL_RGBA, GL_UNSIGNED_BYTE, is);
    GLenum error = glGetError();
    need(!error, "OpenGL reports", error, 0);
    drmAwaitJobs(); /* or the last job's result isn't known yet */
    struct drm_state state;
    drmState(&state);
    need(!state.problems, "a job ended with", state.first_problem, state.wrong);
}
static int far_off(uint32_t a, uint32_t b, int allowed) {
    for (int n = 0; n < 32; n += 8)
        if (abs((int)(a >> n & 255) - (int)(b >> n & 255)) > allowed) return 1;
    return 0;
}
static void compare(const char *what, int allowed) {
    take();
    uint32_t wrong = 0;
    for (uint32_t i = 0; looks && i < PIXELS; i++)
        if (!loose[i] && far_off(is[i], should[i], allowed) && wrong++ < 6) say("pixel %u, %u is %x, not %x", i % SIDE, i / SIDE, is[i], should[i]);
    need(!wrong, what, wrong, 0);
    say("%s: good", what);
}

/* ---- the tests ---- */
static void one_triangle(int in_own) {
    new_picture(in_own);
    clear_to(0x1111);
    draw(&first, 0x1234);
    expect(&first, colour_of(0x1234));
    compare("a triangle", 0);

    clear_to(0x2222);
    draw(&steep, 0);
    int e[3], area = edge(steep.corner[0], steep.corner[1], steep.corner[2]);
    if (area < 0) area = -area;
    take();
    cover(&steep, covered);
    uint32_t wrong = 0;
    for (uint32_t i = 0; looks && i < PIXELS; i++) {
        if (covered[i] == OUTSIDE) {
            wrong += is[i] != should[i];
            continue;
        }
        if (covered[i] == ON_EDGE && is[i] == should[i]) continue;
        weights(&steep, i, e);
        wrong += GRADIENT_BAD(gradient_error(e, area, is[i]), area);
    }
    need(!wrong, "pixels of the gradient", wrong, 0);
    say("a gradient: good");
}
static void triangle_in_gpu(void) { one_triangle(0); }
static void triangle_in_own(void) { one_triangle(1); }

#define MANY 40u
static void many(int in_own) { /* over one another: with one call each, then all in one */
    static uint32_t words[MANY * CORNER_WORDS];
    uint32_t seed = 3;
    new_picture(in_own);
    clear_to(0x3333);
    for (uint32_t i = 0; i < MANY; i++) {
        struct triangle t = some_triangle(&seed);
        uint32_t colour = 0x1111 + (seed >> 8 & 0x3333);
        draw(&t, colour);
        expect(&t, colour_of(colour));
    }
    compare("triangles over one another", 0);
    clear_to(0x4444);
    for (uint32_t i = 0; i < MANY; i++) {
        struct triangle t = some_triangle(&seed);
        uint32_t digits = 0x1111 + (seed >> 8 & 0x3333), *to = words + i * CORNER_WORDS;
        make_corners(&t, to);
        for (uint32_t corner = 0; corner < 3; corner++)
            for (uint32_t n = 0; n < 4; n++) to[corner * 8 + 4 + n] = fifths[digits >> (12 - n * 4) & 15];
        expect(&t, colour_of(digits));
    }
    send(words, MANY);
    glUseProgram(gradient_program);
    glDrawArrays(GL_TRIANGLES, 0, MANY * 3);
    compare("many triangles in one call", 1);
}
static void many_in_gpu(void) { many(0); }
static void many_in_own(void) { many(1); }

#define TEXELS 64u
static uint32_t texel(uint32_t x, uint32_t y) { return (x * 4) | (y * 4) << 8 | ((x ^ y) * 4) << 16 | 0xFF000000u; }
static void square(uint32_t *to) { /* over the whole picture, with places in a texture */
    static const float at[6][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, -1}, {1, 1}, {-1, 1}};
    for (uint32_t i = 0; i < 6; i++) {
        const float corner[8] = {at[i][0], at[i][1], 0, 1, (at[i][0] + 1) / 2, (at[i][1] + 1) / 2, 0, 1};
        memcpy(to + i * 8, corner, sizeof corner);
    }
}
static void textured(void) {
    static uint32_t texels[TEXELS * TEXELS], words[2 * CORNER_WORDS];
    new_picture(0);
    for (uint32_t i = 0; i < TEXELS * TEXELS; i++) texels[i] = texel(i % TEXELS, i / TEXELS);
    new_texture();
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, TEXELS, TEXELS, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    clear_to(0x1111);
    square(words);
    send(words, 2);
    glUseProgram(texture_program);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    for (uint32_t i = 0; i < PIXELS; i++) should[i] = texel(i % SIDE / 4, i / SIDE / 4);
    compare("a texture", 0);
}
static uint32_t mix(uint32_t above, uint32_t below) { /* alpha is 2/5 */
    uint32_t mixed = 0;
    for (uint32_t n = 0; n < 32; n += 8) mixed |= (((above >> n & 255) * 2 + (below >> n & 255) * 3 + 2) / 5) << n;
    return mixed;
}
static void blended(void) {
    new_picture(0);
    clear_to(0x4321);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    draw(&first, 0x1342);
    cover(&first, covered);
    for (uint32_t i = 0; i < PIXELS; i++) {
        if (covered[i] == ON_EDGE) loose[i] = 1;
        if (covered[i] != INSIDE) continue;
        should[i] = mix(colour_of(0x1342), should[i]);
    }
    compare("blending", 1);

    /* Two halves of the picture: a pixel on their common edge must be mixed once, not twice or never. */
    static uint32_t words[2 * CORNER_WORDS];
    clear_to(0x4321);
    square(words);
    for (uint32_t half = 0; half < 2; half++) {
        send(words + half * CORNER_WORDS, 1);
        use_colour(0x1342);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    for (uint32_t i = 0; i < PIXELS; i++) should[i] = mix(colour_of(0x1342), should[i]);
    compare("two blended halves", 1);
}

/* What the stand-in for libdrm has to get right: many buffers, thrown away while the GPU may still use them. Mesa collects
 * up to 128 lists for one job, so this takes three jobs, and nobody waits in between. */
#define ROUNDS 300u
static void buffers(void) {
    static uint32_t words[CORNER_WORDS];
    new_picture(0);
    clear_to(0x1111);
    uint32_t seed = 9;
    for (uint32_t round = 0; round < ROUNDS; round++) {
        struct triangle t = some_triangle(&seed);
        GLuint more;
        glGenBuffers(1, &more);
        glBindBuffer(GL_ARRAY_BUFFER, more);
        make_corners(&t, words);
        glBufferData(GL_ARRAY_BUFFER, 0x10000, 0, GL_STREAM_DRAW);
        glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof words, words);
        glVertexAttribPointer(0, 4, GL_FLOAT, 0, 32, 0);
        glVertexAttribPointer(1, 4, GL_FLOAT, 0, 32, (void *)16);
        uint32_t colour = 0x1111 + (seed >> 8 & 0x3333);
        use_colour(colour);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        expect(&t, colour_of(colour));
        glFlush();
        glDeleteBuffers(1, &more);
    }
    compare("300 buffers, each thrown away after its use", 0);
}

static const struct { const char *name; void (*run)(void); } tests[] = {
    {"triangle", triangle_in_gpu}, {"triangle-ios", triangle_in_own}, {"many", many_in_gpu}, {"many-ios", many_in_own},
    {"texture", textured}, {"blend", blended}, {"buffers", buffers}};

int main(int count, char **names) {
    looks = !getenv("NOTHING_DRAWN");
    need(count == 2, "one test, please", 0, 0);
    for (uint32_t i = 0; i < sizeof tests / sizeof *tests; i++) {
        if (strcmp(names[1], tests[i].name)) continue;
        struct timespec from, to;
        clock_gettime(CLOCK_MONOTONIC, &from); /* iOS sets the other clock while we run */
        tests[i].run();
        clock_gettime(CLOCK_MONOTONIC, &to);
        struct drm_state s;
        drmState(&s);
        say("%s: OK, %u ms, %u jobs, %u lists, %u KB at most", names[1], (uint32_t)((to.tv_sec - from.tv_sec) * 1000 + (to.tv_nsec - from.tv_nsec) / 1000000), s.jobs,
            s.lists, s.most_bytes >> 10);
        _exit(0); /* without Mesa's own clearing up; the kernel part does it */
    }
    need(0, "no such test", 0, 0);
}
