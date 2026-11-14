#pragma once
// kms.rotate's GPU pass (rot.c): a picture turned onto a panel mounted on its side
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { uint32_t fb, handle; int w, h, pitch; uint32_t fourcc; } rot_src;
typedef struct { uint32_t fb, handle; int w, h, pitch; } rot_dst;   // XRGB8888, the panel's own shape
int rot_init(int drm_fd);           // 1: the GPU pass can be used
// s drawn turned clockwise by rot (0, 90, 180, 270), scaled by filter, into d's rectangle (rx, ry, rw, rh: d's pixels, rows down from
// its top), the rest of d black; returns when the GPU is done (0), or -1
enum { ROT_LINEAR = 0, ROT_NEAREST = 1, ROT_SHARP = 2 };   // kms.rotate_filter
int rot_draw(const rot_src* s, const rot_dst* d, int rot, int rx, int ry, int rw, int rh, int filter);
void rot_forget(uint32_t fb);       // a buffer freed: its import dropped (framebuffer ids are reused)
#ifdef __cplusplus
}
#endif
