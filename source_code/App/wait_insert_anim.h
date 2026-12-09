#ifndef WAIT_INSERT_ANIM_H
#define WAIT_INSERT_ANIM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WAIT_INSERT_W          280
#define WAIT_INSERT_H          240
#define WAIT_INSERT_FRAMES     36
#define WAIT_INSERT_DELAY_MS   83
#define WAIT_INSERT_COLORS     32

typedef struct {
	uint16_t w;
	uint16_t h;
	uint16_t nframes;
	uint16_t delay_ms;
	uint16_t ncolors;
	const uint16_t *palette; /* RGB565 */
	const uint32_t *off;     /* byte offset into data[] */
	const uint32_t *len;     /* compressed length */
	const uint8_t  *data;    /* frame0 RLE + delta blobs */
} wait_insert_anim_t;

extern const wait_insert_anim_t g_wait_insert_anim;

/* Decode frame `idx` into indexed buffer `dst` (w*h bytes).
 * For idx>0, `dst` must hold the previous decoded frame (in-place OK). */
int WaitInsert_DecodeFrame(uint16_t idx, uint8_t *dst);

/* Convert indexed line to RGB565 using shared palette. */
void WaitInsert_IndexLineToRGB565(const uint8_t *idx, uint16_t *rgb, uint16_t count);

#ifdef __cplusplus
}
#endif

#endif /* WAIT_INSERT_ANIM_H */
