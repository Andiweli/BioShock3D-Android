#ifndef BREW_PNG_H
#define BREW_PNG_H
#include <stdint.h>
#include <stddef.h>
typedef struct { int w, h; uint8_t *rgba; } PngImage;
int png_decode(const uint8_t *buf, size_t len, PngImage *img);
void png_free(PngImage *img);
#endif
