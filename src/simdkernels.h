#pragma once

// Loops over bytes that have a NEON version, next to the scalar version used elsewhere. Without Qt, so that
// tests/neon can compare the two.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#ifdef __ARM_NEON__
#include <arm_neon.h>
#endif

// first index in [0, limit) with linePtr[index] <= threshold, or limit
inline int findFirstDark_fallback(const uint8_t *linePtr, int limit, const uint8_t threshold)
{
    int i = 0;
    for (; i < limit; i++)
        if (linePtr[i] <= threshold)
            break;
    return i;
}

// last index in [limit, imgWidth) with linePtr[index] <= threshold, or limit - 1
inline int findLastDark_fallback(const uint8_t *linePtr, int imgWidth, int limit, const uint8_t threshold)
{
    int i = imgWidth - 1;
    for (; i >= limit; i--)
        if (linePtr[i] <= threshold)
            break;
    return i;
}

// VP8 luma is BT.601 limited range (16..235). Stretch it to 0..255 like the decoder's own YUV->RGB
// conversion does: y' = (y - 16) * 255 / 219, computed as ((y - 16) * 149 + 64) >> 7 (149/128 = 1.164).
inline void expandLumaRange_fallback(uint8_t *data, int count)
{
    for (int i = 0; i < count; i++)
    {
        const int v = (std::max(data[i] - 16, 0) * 149 + 64) >> 7;
        data[i] = (uint8_t)std::min(v, 255);
    }
}

// The grey of 32 bit pixels (QImage's ARGB32 or RGB32: B, G, R, A in memory, little endian) on white paper. Their
// luma, BT.601 like the JPEG and WebP decoders give it: y = (29 B + 150 G + 77 R + 128) >> 8, blended like
// blendOntoWhite() in greyscaleimage.cpp: 255 - (255 - y) * a / 255, rounded. Opaque pixels keep their luma.
inline void argbToGreyOnWhite_fallback(const uint8_t *argb, uint8_t *grey, int count)
{
    for (int i = 0; i < count; i++, argb += 4)
    {
        const int y = (argb[0] * 29 + argb[1] * 150 + argb[2] * 77 + 128) >> 8;
        const int ink = (255 - y) * argb[3] + 128;
        grey[i] = uint8_t(255 - ((ink + (ink >> 8)) >> 8));
    }
}

// Xors data with the key repeated (keyLength > 0).
inline void xorWithKey_fallback(uint8_t *data, size_t length, const uint8_t *key, size_t keyLength)
{
    for (size_t i = 0, p = 0; i < length; i++)
    {
        data[i] ^= key[p];
        if (++p == keyLength)
            p = 0;
    }
}

#ifdef __ARM_NEON__
// Packs a 16 lane byte mask into 64 bits, 4 bits per lane (lane i -> bits 4i..4i+3).
inline uint64_t packMask16(uint8x16_t mask)
{
    uint8x8_t packed = vshrn_n_u16(vreinterpretq_u16_u8(mask), 4);
    return vget_lane_u64(vreinterpret_u64_u8(packed), 0);
}

inline int findFirstDark_NEON(const uint8_t *linePtr, int limit, const uint8_t threshold)
{
    const uint8x16_t vthreshold = vdupq_n_u8(threshold);
    int i = 0;
    for (; i + 16 <= limit; i += 16)
    {
        uint64_t bits = packMask16(vcleq_u8(vld1q_u8(linePtr + i), vthreshold));
        if (bits)
            return i + (__builtin_ctzll(bits) >> 2);
    }
    for (; i < limit; i++)
        if (linePtr[i] <= threshold)
            return i;
    return limit;
}

inline int findLastDark_NEON(const uint8_t *linePtr, int imgWidth, int limit, const uint8_t threshold)
{
    const uint8x16_t vthreshold = vdupq_n_u8(threshold);
    int i = imgWidth;
    for (; i - 16 >= limit; i -= 16)
    {
        uint64_t bits = packMask16(vcleq_u8(vld1q_u8(linePtr + i - 16), vthreshold));
        if (bits)
            return i - 16 + ((63 - __builtin_clzll(bits)) >> 2);
    }
    for (i--; i >= limit; i--)
        if (linePtr[i] <= threshold)
            return i;
    return limit - 1;
}

inline void expandLumaRange_NEON(uint8_t *data, int count)
{
    const uint8x16_t offset = vdupq_n_u8(16);
    const uint8x8_t scale = vdup_n_u8(149);
    const uint16x8_t rounding = vdupq_n_u16(64);
    int i = 0;
    for (; i + 16 <= count; i += 16)
    {
        const uint8x16_t y = vqsubq_u8(vld1q_u8(data + i), offset);
        const uint16x8_t lo = vaddq_u16(vmull_u8(vget_low_u8(y), scale), rounding);
        const uint16x8_t hi = vaddq_u16(vmull_u8(vget_high_u8(y), scale), rounding);
        vst1q_u8(data + i, vcombine_u8(vqshrn_n_u16(lo, 7), vqshrn_n_u16(hi, 7)));
    }
    expandLumaRange_fallback(data + i, count - i);
}

inline void argbToGreyOnWhite_NEON(const uint8_t *argb, uint8_t *grey, int count)
{
    const uint8x8_t weightB = vdup_n_u8(29), weightG = vdup_n_u8(150), weightR = vdup_n_u8(77);
    int i = 0;
    for (; i + 16 <= count; i += 16)
    {
        const uint8x16x4_t bgra = vld4q_u8(argb + 4 * i);
        uint16x8_t lo = vmull_u8(vget_low_u8(bgra.val[0]), weightB);
        uint16x8_t hi = vmull_u8(vget_high_u8(bgra.val[0]), weightB);
        lo = vmlal_u8(lo, vget_low_u8(bgra.val[1]), weightG);
        hi = vmlal_u8(hi, vget_high_u8(bgra.val[1]), weightG);
        lo = vmlal_u8(lo, vget_low_u8(bgra.val[2]), weightR);
        hi = vmlal_u8(hi, vget_high_u8(bgra.val[2]), weightR);
        // (sum + 128) >> 8
        const uint8x16_t y = vcombine_u8(vrshrn_n_u16(lo, 8), vrshrn_n_u16(hi, 8));

        // (255 - y) * a / 255 as (x + ((x + 128) >> 8) + 128) >> 8, the same as the scalar version's rounding
        const uint8x16_t inverse = vmvnq_u8(y);
        const uint16x8_t inkLo = vmull_u8(vget_low_u8(inverse), vget_low_u8(bgra.val[3]));
        const uint16x8_t inkHi = vmull_u8(vget_high_u8(inverse), vget_high_u8(bgra.val[3]));
        const uint8x16_t ink = vcombine_u8(vraddhn_u16(inkLo, vrshrq_n_u16(inkLo, 8)),
                                           vraddhn_u16(inkHi, vrshrq_n_u16(inkHi, 8)));
        vst1q_u8(grey + i, vmvnq_u8(ink));
    }
    argbToGreyOnWhite_fallback(argb + 4 * i, grey + i, count - i);
}

inline void xorWithKey_NEON(uint8_t *data, size_t length, const uint8_t *key, size_t keyLength)
{
    // The key repeated until any 16 byte window starting inside the first period is valid,
    // so every iteration processes 16 bytes regardless of the key length.
    std::vector<uint8_t> keyStream;
    keyStream.reserve(keyLength + 16 + keyLength);
    while (keyStream.size() < keyLength + 16)
        keyStream.insert(keyStream.end(), key, key + keyLength);

    const uint8_t *keyp = keyStream.data();

    size_t doff = 0;
    size_t koff = 0;
    for (; doff + 16 <= length; doff += 16)
    {
        uint8x16_t vkey = vld1q_u8(keyp + koff);
        uint8x16_t vdata = vld1q_u8(data + doff);
        vst1q_u8(data + doff, veorq_u8(vdata, vkey));

        koff += 16;
        if (koff >= keyLength)
        {
            koff -= keyLength;
            if (koff >= keyLength)  // keys shorter than 16 bytes
                koff %= keyLength;
        }
    }

    for (; doff < length; doff++)
    {
        data[doff] ^= keyp[koff];
        if (++koff == keyLength)
            koff = 0;
    }
}
#endif

inline int findFirstDark(const uint8_t *linePtr, int limit, const uint8_t threshold)
{
#ifdef __ARM_NEON__
    return findFirstDark_NEON(linePtr, limit, threshold);
#else
    return findFirstDark_fallback(linePtr, limit, threshold);
#endif
}

inline int findLastDark(const uint8_t *linePtr, int imgWidth, int limit, const uint8_t threshold)
{
#ifdef __ARM_NEON__
    return findLastDark_NEON(linePtr, imgWidth, limit, threshold);
#else
    return findLastDark_fallback(linePtr, imgWidth, limit, threshold);
#endif
}

inline void expandLumaRange(uint8_t *data, int count)
{
#ifdef __ARM_NEON__
    expandLumaRange_NEON(data, count);
#else
    expandLumaRange_fallback(data, count);
#endif
}

inline void argbToGreyOnWhite(const uint8_t *argb, uint8_t *grey, int count)
{
#ifdef __ARM_NEON__
    argbToGreyOnWhite_NEON(argb, grey, count);
#else
    argbToGreyOnWhite_fallback(argb, grey, count);
#endif
}

inline void xorWithKey(uint8_t *data, size_t length, const uint8_t *key, size_t keyLength)
{
#ifdef __ARM_NEON__
    xorWithKey_NEON(data, length, key, keyLength);
#else
    xorWithKey_fallback(data, length, key, keyLength);
#endif
}
