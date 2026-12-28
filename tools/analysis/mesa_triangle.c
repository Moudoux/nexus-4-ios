/* Draws the triangles of xnu/gpu_draw_test.c with OpenGL ES, so that Mesa's own commands for the Adreno 320 can be recorded on this
 * computer (tools/analysis/mesa_triangle.sh). Nothing is really drawn: the kernel behind it is Mesa's stand-in.
 *
 *   mesa_triangle plain|gradient */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SIZE 256
static void need(int good, const char *what) {
    if (good) return;
    fprintf(stderr, "%s failed (EGL %x, GL %x)\n", what, eglGetError(), glGetError());
    _Exit(1);
}

static GLuint shader(GLenum kind, const char *text) {
    GLuint s = glCreateShader(kind);
    glShaderSource(s, 1, &text, 0);
    glCompileShader(s);
    GLint good;
    glGetShaderiv(s, GL_COMPILE_STATUS, &good);
    need(good, "compiling");
    return s;
}

int main(int argc, char **argv) {
    need(argc == 2, "the argument");
    int gradient = !strcmp(argv[1], "gradient");
    EGLDisplay display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, 0);
    need(eglInitialize(display, 0, 0), "eglInitialize");
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLConfig config;
    EGLint n = 0;
    eglChooseConfig(display, (EGLint[]){EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, 0, EGL_NONE}, &config, 1, &n);
    need(n, "eglChooseConfig");
    EGLContext context = eglCreateContext(display, config, 0, (EGLint[]){EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE});
    need(eglMakeCurrent(display, 0, 0, context), "eglMakeCurrent");
    printf("%s\n", (const char *)glGetString(GL_RENDERER));

    GLuint texture, target;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, SIZE, SIZE, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glGenFramebuffers(1, &target);
    glBindFramebuffer(GL_FRAMEBUFFER, target);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    need(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "the framebuffer");

    GLuint program = glCreateProgram();
    glAttachShader(program, shader(GL_VERTEX_SHADER, gradient ? "attribute vec4 place, colour; varying highp vec4 shade; void main() { gl_Position = place; shade = colour; }"
                                                               : "attribute vec4 place; void main() { gl_Position = place; }"));
    glAttachShader(program, shader(GL_FRAGMENT_SHADER, gradient ? "varying highp vec4 shade; void main() { gl_FragColor = shade; }"
                                                                 : "uniform highp vec4 colour; void main() { gl_FragColor = colour; }"));
    glBindAttribLocation(program, 0, "place");
    glBindAttribLocation(program, 1, "colour");
    glLinkProgram(program);
    GLint good;
    glGetProgramiv(program, GL_LINK_STATUS, &good);
    need(good, "linking");
    glUseProgram(program);

    static const float corners[] = {-0.8f, -0.7f, 0, 1, 1, 0, 0, 1, 0.9f, -0.3f, 0, 1, 0, 1, 0, 1, -0.1f, 0.85f, 0, 1, 0, 0, 1, 1};
    GLuint buffer;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof corners, corners, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 4, GL_FLOAT, 0, 32, 0);
    glEnableVertexAttribArray(0);
    if (gradient) {
        glVertexAttribPointer(1, 4, GL_FLOAT, 0, 32, (void *)16);
        glEnableVertexAttribArray(1);
    } else glUniform4f(glGetUniformLocation(program, "colour"), 0.2f, 0.4f, 0.6f, 0.8f);
    glDisable(GL_DITHER);
    glViewport(0, 0, SIZE, SIZE);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    need(!glGetError(), "drawing");
    return 0;
}
