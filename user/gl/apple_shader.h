/* Apple's compiler for shaders allows more than OpenGL ES does, and QuartzCore needs that (docs/NOTES.md, "QuartzCore's shaders"):
 * a float for pixels without a precision, and whole numbers with vectors: / DITHER_SCALE, which it defines as one, and 1 - S. */
#include <ctype.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* All parts as one string of its own, so that Mesa takes it. 0: no memory. */
static char *apple_shader(bool pixels, int count, const char *const *parts, const int *lengths) {
    static const char precision[] = "precision highp float;\n", scale[] = "#define DITHER_SCALE ";
    size_t size = 0;
    for (int i = 0; i < count; i++) size += lengths && lengths[i] >= 0 ? (size_t)lengths[i] : strlen(parts[i]);
    char *all = malloc(size + sizeof precision + 2), *end = all;
    if (!all) return 0;
    for (int i = 0; i < count; i++) {
        size_t n = lengths && lengths[i] >= 0 ? (size_t)lengths[i] : strlen(parts[i]);
        memcpy(end, parts[i], n);
        end += n;
    }
    *end = 0;
    char *number = strstr(all, scale);
    if (number) {
        number += sizeof scale - 1;
        char *after = number;
        while (isdigit((unsigned char)*after)) after++;
        if (after > number && (*after == '\n' || !*after)) {
            memmove(after + 1, after, (size_t)(end - after) + 1);
            *after = '.';
            end++;
        }
    }
    for (char *at = all; (at = strstr(at, "D*(1 - S)")); at += 9) at[4] = '.';
    if (pixels) { /* a precision in the shader itself comes later and wins. #version and #extension have to stay in front */
        char *at = all;
        for (char *line = all; line; line = strchr(line, '\n'), line = line ? line + 1 : 0)
            if (!strncmp(line, "#version", 8) || !strncmp(line, "#extension", 10)) {
                char *next = strchr(line, '\n');
                at = next ? next + 1 : at;
            }
        memmove(at + sizeof precision - 1, at, (size_t)(end - at) + 1);
        memcpy(at, precision, sizeof precision - 1);
    }
    return all;
}
