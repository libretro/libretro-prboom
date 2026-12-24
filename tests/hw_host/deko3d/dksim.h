/* dksim.h: a stand-in for deko3d, for hw_host.
 *
 * It takes the calls src/hw/hw_deko3d.c makes and holds them to what the
 * library asks for (its debug build's checks, and what its source shows
 * the rest to be): alignments, block and image bounds, the shader's
 * unusable end of a block, command memory by the words each call
 * reserves.  Work lies in its queue until it is flushed and the GPU is
 * let on, and is then drawn: triangles through the shaders' own machine
 * code (maxwell.h), copies, blending, depth.  What a frame reads - its
 * command memory, vertices, indices, uniforms, pixels, descriptors - is
 * hashed as it is submitted and again when it is drawn, so memory written
 * while the GPU still had it is found, and so is a copy or a sample no
 * barrier orders. */
#ifndef DKSIM_H
#define DKSIM_H

#include <stdint.h>
#include <deko3d.h>

/* triangles are drawn only for what is submitted while this is set; the
 * checks are made either way */
extern int dksim_draw;
/* the GPU gets as far as what was submitted `behind` advances ago */
void dksim_advance(unsigned behind);
/* the pixels of an image, w by h, as the GPU left them; NULL when it was
 * not drawn */
const unsigned char *dksim_pixels(const DkImage *image);
void dksim_error(const char *fmt, ...);
/* mistakes counted, and what was drawn */
extern unsigned dksim_errors, dksim_triangles, dksim_most_words, dksim_most_batches;
/* blocks, queues and command buffers alive */
int dksim_alive(void);

#endif
