/* Compile, link and draw with every pair of shaders that probe/quartz_shaders.py wrote: tools/analysis/quartz_shaders.sh.
 *
 *   quartz_shaders FILE [FOLDER for the text of those that fail]
 * With UNTOUCHED=1 in the environment without the corrections of user/gl/apple_shader.h. */
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "apple_shader.h"

static char why[2000];
static int untouched; /* as Apple wrote them */
static GLuint shader(GLenum kind, const char *text) {
    GLuint s = glCreateShader(kind);
    char *ours = untouched ? 0 : apple_shader(kind == GL_FRAGMENT_SHADER, 1, &text, 0);
    glShaderSource(s, 1, ours ? (const char **)&ours : &text, 0);
    free(ours);
    glCompileShader(s);
    GLint good;
    glGetShaderiv(s, GL_COMPILE_STATUS, &good);
    if (!good) glGetShaderInfoLog(s, sizeof why, 0, why);
    return s;
}

int main(int argc, char **argv) {
    if (argc < 2) return 1;
    untouched = getenv("UNTOUCHED") != 0;
    eglMakeCurrent(0, 0, 0, 0);
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 1;
    static char all[16 << 20];
    size_t size = fread(all, 1, sizeof all - 1, f);
    fclose(f);
    GLuint texture[2], target;
    glGenTextures(2, texture);
    for (int i = 0; i < 2; i++) {
        glBindTexture(GL_TEXTURE_2D, texture[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    }
    glGenFramebuffers(1, &target);
    glBindFramebuffer(GL_FRAMEBUFFER, target);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture[0], 0);
    static const float corners[] = {-1, -1, 3, -1, -1, 3};
    for (GLuint i = 0; i < 7; i++) glVertexAttribPointer(i, 2, GL_FLOAT, 0, 0, corners);
    glEnableVertexAttribArray(0);
    unsigned total = 0, bad = 0;
    for (char *at = all; at < all + size; total++) {
        const char *name = at, *vertex = name + strlen(name) + 1, *pixels = vertex + strlen(vertex) + 1;
        at = (char *)pixels + strlen(pixels) + 1;
        *why = 0;
        GLuint v = shader(GL_VERTEX_SHADER, vertex), p = shader(GL_FRAGMENT_SHADER, pixels), program = glCreateProgram();
        const char *step = *why ? "compiling" : 0;
        if (!step) {
            glAttachShader(program, v);
            glAttachShader(program, p);
            glBindAttribLocation(program, 0, "vertex_position");
            glLinkProgram(program);
            GLint good;
            glGetProgramiv(program, GL_LINK_STATUS, &good);
            if (!good) glGetProgramInfoLog(program, sizeof why, 0, why), step = "linking";
        }
        if (!step) {
            glUseProgram(program);
            char image[] = "texture0";
            for (int i = 0; i < 4; i++, image[7]++) glUniform1i(glGetUniformLocation(program, image), 0);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            GLenum error = glGetError();
            if (error) snprintf(why, sizeof why, "error %x", error), step = "drawing";
        }
        if (step) {
            printf("%s: %s: %.*s\n", name, step, (int)strcspn(why, "\n"), why);
            if (argc > 2) {
                char path[400];
                snprintf(path, sizeof path, "%s/%u.txt", argv[2], bad);
                if ((f = fopen(path, "w"))) fprintf(f, "%s\n%s\n--- corners\n%s\n--- pixels\n%s", name, why, vertex, pixels), fclose(f);
            }
            bad++;
        }
        glUseProgram(0);
        glDeleteProgram(program);
        glDeleteShader(v);
        glDeleteShader(p);
        if (total % 50 == 49) glFinish();
    }
    glFinish();
    printf("%u pairs, %u bad\n", total, bad);
    return 0;
}
