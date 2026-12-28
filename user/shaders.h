#pragma once
/* For mesatest.c and gltest.c. probe/emulate.py recognises what Mesa makes of them, and nothing else. */
static const char corners_vs[] = "attribute vec4 place, colour; varying highp vec4 shade; void main() { gl_Position = place; shade = colour; }",
                  plain_fs[] = "uniform highp vec4 colour; void main() { gl_FragColor = colour; }",
                  gradient_fs[] = "varying highp vec4 shade; void main() { gl_FragColor = shade; }",
                  texture_fs[] = "uniform sampler2D from; varying highp vec4 shade; void main() { gl_FragColor = texture2D(from, shade.xy); }";
