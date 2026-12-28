#pragma once
#include <stdbool.h>
#include <stdint.h>
/* Mesa without EGL: one context for OpenGL ES 2 or 3, current in the thread that calls this. 0 is good. */
int mesa_start(void);
/* The bound GL_TEXTURE_2D becomes the program's own memory, as RGBA with 8 bits each: whole pages, a row a multiple of 32
 * pixels. 0 is good. */
int mesa_own_texture(void *memory, uint32_t width, uint32_t height);

/* The pieces, for gl_glue.c, which has several contexts. */
struct pipe_frontend_screen *mesa_screen(void);                    /* 0: it can't start */
struct st_context *mesa_context(struct st_context *shared);        /* OpenGL ES 2, not yet current */
/* The program's own memory as a picture, without a copy. It may start inside a page, at a multiple of 32 bytes; a row is a multiple of 32
 * bytes, or of 32 pixels if the GPU shall draw into it (target). format is one of pipe/p_format.h. 0: not possible. */
struct pipe_resource *mesa_own_picture(void *memory, uint32_t width, uint32_t height, uint32_t row, uint32_t format, bool target);
