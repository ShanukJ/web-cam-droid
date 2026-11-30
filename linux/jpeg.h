/*
 * Minimal baseline JPEG decoder (no dependencies).
 *
 * Supports what phone encoders produce: 8-bit baseline/extended sequential
 * Huffman JPEG, 1 or 3 components, any h/v sampling up to 2x2, restart markers.
 * Output is planar YCbCr (no colour conversion), which is exactly what a
 * webcam device wants anyway.
 */
#ifndef WCD_JPEG_H
#define WCD_JPEG_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int width, height;          /* image size in pixels */
    int ncomp;                  /* 1 (grey) or 3 (YCbCr) */
    int hmax, vmax;             /* max sampling factors */
    int hs[3], vs[3];           /* per-component sampling factors */
    uint8_t *plane[3];          /* decoded planes, padded to whole MCUs */
    int stride[3];              /* bytes per row of each plane */
    size_t cap[3];              /* allocated size of each plane (internal) */
} jpeg_image;

/* Decodes into img, reusing its buffers when large enough.
 * Returns 0 on success, or a negative value on error (see jpeg_error()). */
int jpeg_decode(const uint8_t *data, size_t len, jpeg_image *img);

const char *jpeg_error(void);

void jpeg_free(jpeg_image *img);

#endif
