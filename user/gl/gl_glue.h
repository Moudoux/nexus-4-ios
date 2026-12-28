#pragma once
/* Between the functions Apple's OpenGL loader calls (gl_driver.c) and Mesa (gl_glue.c). `engine` is GLEngine's context, which is
 * the first argument of every OpenGL function in an EAGLContext's table; `group` stands for contexts that share textures. */
#include <stdbool.h>
#include <stdint.h>
void say(const char *format, ...) __attribute__((format(printf, 1, 2))); /* a line in the kernel's log */
bool glue_start(void);                               /* once per process; false: no GPU, no Mesa or no EAGLContext */
void *glue_new_context(void *engine, void *group);   /* 0: not possible */
void glue_end_context(void *context);
void glue_table(void *context);                      /* puts Mesa's functions into the EAGLContext's table (again) */
