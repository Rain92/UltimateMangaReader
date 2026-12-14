#pragma once

#include <cstdint>

// Rotates an 8 bit grayscale image by 90, 180 or 270 degrees clockwise into dst (width * height bytes).
void rotateBuffer(const uint8_t *src, int width, int height, int rotation, uint8_t *dst);

// The versions rotateBuffer chooses from, separately for tests/neon.
void rotateBuffer_fallback(const uint8_t *src, int width, int height, int rotation, uint8_t *dst);
#ifdef __ARM_NEON__
void rotateBuffer_NEON(const uint8_t *src, int width, int height, int rotation, uint8_t *dst);
#endif
