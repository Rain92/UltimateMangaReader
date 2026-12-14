// Compares the NEON versions of the image code with their scalar versions (the ones of the desktop and the
// harness) on random data of many sizes, see tests/README.md. Without Qt, so that it links statically for the
// Kobo and runs under qemu-arm-static. Without NEON (x86) it compares the scalar versions with themselves.
//   neontest [seed]

#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

#include "imagerotate.h"
#include "simdkernels.h"
#include "thirdparty/simdimageresize.h"

#ifdef __ARM_NEON__
static const char *const tested = "NEON";
static const auto rotateBuffer_tested = rotateBuffer_NEON;
static const auto findFirstDark_tested = findFirstDark_NEON;
static const auto findLastDark_tested = findLastDark_NEON;
static const auto expandLumaRange_tested = expandLumaRange_NEON;
static const auto xorWithKey_tested = xorWithKey_NEON;
static const auto argbToGreyOnWhite_tested = argbToGreyOnWhite_NEON;
static const auto resizeBilinear_tested = Simd::Neon::ResizeBilinear;
#else
static const char *const tested = "scalar (no NEON on this target)";
static const auto rotateBuffer_tested = rotateBuffer_fallback;
static const auto findFirstDark_tested = findFirstDark_fallback;
static const auto findLastDark_tested = findLastDark_fallback;
static const auto expandLumaRange_tested = expandLumaRange_fallback;
static const auto xorWithKey_tested = xorWithKey_fallback;
static const auto argbToGreyOnWhite_tested = argbToGreyOnWhite_fallback;
static const auto resizeBilinear_tested = Simd::Base::ResizeBilinear;
#endif

static uint64_t rngState;

static uint32_t random32()
{
    rngState = rngState * 6364136223846793005ULL + 1442695040888963407ULL;
    return uint32_t(rngState >> 32);
}

static int randomBelow(int n)
{
    return int(random32() % uint32_t(n));
}

static void fillRandom(uint8_t *data, size_t size)
{
    for (size_t i = 0; i < size; i++)
        data[i] = uint8_t(random32());
}

// size bytes right before an inaccessible page, or right after one with guardBefore: reading or writing past
// that end crashes. The rest of their pages keeps a pattern, intact() tells whether something was written
// there (and restores it).
class Buffer
{
public:
    static inline bool guardBefore = false;

    explicit Buffer(size_t size) : page(sysconf(_SC_PAGESIZE)), size(size)
    {
        writable = (size + 64 + page - 1) / page * page;
        base = (uint8_t *)mmap(nullptr, writable + page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS,
                               -1, 0);
        if (base == MAP_FAILED || mprotect(guardBefore ? base : base + writable, page, PROT_NONE) != 0)
        {
            perror("mmap");
            exit(2);
        }
        first = guardBefore ? base + page : base;
        data = guardBefore ? first : first + writable - size;
        memset(first, pattern, writable);
    }
    ~Buffer() { munmap(base, writable + page); }
    Buffer(const Buffer &) = delete;
    Buffer &operator=(const Buffer &) = delete;

    bool intact()
    {
        auto unchanged = [](const uint8_t *begin, const uint8_t *end)
        { return std::all_of(begin, end, [](uint8_t c) { return c == pattern; }); };
        if (unchanged(first, data) && unchanged(data + size, first + writable))
            return true;
        memset(first, pattern, data - first);
        memset(data + size, pattern, first + writable - (data + size));
        return false;
    }

    uint8_t *data;

private:
    static const uint8_t pattern = 0xa5;
    const size_t page, size;
    size_t writable;
    uint8_t *base, *first;
};

// the call that is tested, for a crash or a difference
static char currentCase[200];
static int differences = 0;

__attribute__((format(printf, 1, 2))) static void setCase(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vsnprintf(currentCase, sizeof currentCase, format, args);
    va_end(args);
}

static void onCrash(int)
{
    const char *message = Buffer::guardBefore ? "\nCRASHED (a read or write before a buffer?): "
                                              : "\nCRASHED (a read or write past a buffer?): ";
    (void)!write(1, message, strlen(message));
    (void)!write(1, currentCase, strlen(currentCase));
    (void)!write(1, "\n", 1);
    _exit(1);
}

__attribute__((format(printf, 1, 2))) static void difference(const char *format, ...)
{
    if (++differences > 30)
        return;
    char what[200];
    va_list args;
    va_start(args, format);
    vsnprintf(what, sizeof what, format, args);
    va_end(args);
    printf("DIFFERS: %s: %s\n", currentCase, what);
}

// Reports the first difference (as x and y in rows of width bytes) and a write next to the buffer.
static void compare(const uint8_t *expected, Buffer &actual, size_t size, int width)
{
    if (memcmp(expected, actual.data, size) != 0)
    {
        size_t i = 0;
        while (expected[i] == actual.data[i])
            i++;
        difference("x %d y %d is %d, not %d", int(i % width), int(i / width), actual.data[i], expected[i]);
    }
    if (!actual.intact())
        difference("wrote next to the buffer");
}

// sizes with every remainder mod 16: tiny ones, and more than one strip of 64 rows (the NEON rotation)
static std::vector<int> imageSizes()
{
    std::vector<int> sizes;
    for (int i = 1; i <= 34; i++)
        sizes.push_back(i);
    for (int i = 65; i <= 80; i++)
        sizes.push_back(i);
    for (int i : {127, 128, 129, 200, 257})
        sizes.push_back(i);
    return sizes;
}

// dst[x][h - 1 - y] = src[y][x] for 90 degrees clockwise
static void rotateReference(const uint8_t *src, int width, int height, int rotation, uint8_t *dst)
{
    for (int y = 0; y < height; y++)
        for (int x = 0; x < width; x++)
        {
            const int i = rotation == 90    ? x * height + (height - 1 - y)
                          : rotation == 270 ? (width - 1 - x) * height + y
                                            : (height - 1 - y) * width + (width - 1 - x);
            dst[i] = src[y * width + x];
        }
}

static int testRotate()
{
    int cases = 0;
    auto test = [&](int width, int height)
    {
        const size_t size = size_t(width) * height;
        Buffer src(size), actual(size);
        std::vector<uint8_t> expected(size);
        fillRandom(src.data, size);
        for (int rotation : {90, 180, 270})
        {
            const int dstWidth = rotation == 180 ? width : height;
            rotateReference(src.data, width, height, rotation, expected.data());
            for (auto [name, rotate] :
                 {std::pair("scalar", rotateBuffer_fallback), std::pair(tested, rotateBuffer_tested)})
            {
                setCase("rotateBuffer, %s, %dx%d by %d", name, width, height, rotation);
                // a pixel that isn't written differs
                for (size_t i = 0; i < size; i++)
                    actual.data[i] = ~expected[i];
                rotate(src.data, width, height, rotation, actual.data);
                compare(expected.data(), actual, size, dstWidth);
            }
            cases++;
        }
    };

    const std::vector<int> sizes = imageSizes();
    for (int width : sizes)
        for (int height : sizes)
            test(width, height);
    // a page of the Kobo and a landscape one
    test(1404, 1872);
    test(1872, 1404);
    return cases;
}

static int testTrimScan()
{
    const uint8_t threshold = 234;  // the one of getTrimRect
    int cases = 0;

    auto testLine = [&](const uint8_t *line, int width, const char *pattern)
    {
        setCase("findFirstDark/findLastDark, width %d, %s", width, pattern);
        // every limit of a short line, the ends and some more of a long one
        std::vector<int> limits;
        for (int limit = 0; limit <= width; limit++)
            if (width <= 300 || limit < 40 || limit > width - 40 || randomBelow(20) == 0)
                limits.push_back(limit);
        for (int limit : limits)
        {
            const int first = findFirstDark_fallback(line, limit, threshold);
            const int firstTested = findFirstDark_tested(line, limit, threshold);
            if (firstTested != first)
                difference("findFirstDark to limit %d is %d, not %d", limit, firstTested, first);
            const int last = findLastDark_fallback(line, width, limit, threshold);
            const int lastTested = findLastDark_tested(line, width, limit, threshold);
            if (lastTested != last)
                difference("findLastDark from limit %d is %d, not %d", limit, lastTested, last);
            cases++;
        }
    };

    std::vector<int> widths;
    for (int i = 1; i <= 80; i++)
        widths.push_back(i);
    for (int i : {127, 128, 129, 255, 256, 257, 1404})
        widths.push_back(i);

    for (int width : widths)
    {
        Buffer line(width);
        // white is above the threshold, dark at or below it (often just at it)
        auto white = [&] { return uint8_t(threshold + 1 + randomBelow(255 - threshold)); };
        auto dark = [&] { return uint8_t(randomBelow(4) == 0 ? threshold : randomBelow(threshold + 1)); };

        for (int i = 0; i < width; i++)
            line.data[i] = white();
        testLine(line.data, width, "all white");

        for (int n = 0; n < (width <= 80 ? width : 20); n++)
        {
            const int position = width <= 80 ? n : randomBelow(width);
            for (int i = 0; i < width; i++)
                line.data[i] = i == position ? dark() : white();
            char pattern[40];
            snprintf(pattern, sizeof pattern, "one dark pixel at %d", position);
            testLine(line.data, width, pattern);
        }

        for (int percent : {2, 10, 50, 95})
        {
            for (int i = 0; i < width; i++)
                line.data[i] = randomBelow(100) < percent ? dark() : white();
            char pattern[40];
            snprintf(pattern, sizeof pattern, "%d%% dark", percent);
            testLine(line.data, width, pattern);
        }
    }
    return cases;
}

static int testLuma()
{
    int cases = 0;
    std::vector<int> counts;
    for (int i = 0; i <= 80; i++)
        counts.push_back(i);
    for (int i : {255, 256, 257, 1000, 4219})
        counts.push_back(i);

    for (int count : counts)
    {
        setCase("expandLumaRange of %d bytes", count);
        std::vector<uint8_t> expected(count);
        // the longer ones have every value
        if (count >= 256)
            for (int i = 0; i < count; i++)
                expected[i] = uint8_t(i * 7 + count);
        else
            fillRandom(expected.data(), count);
        Buffer actual(count);
        memcpy(actual.data, expected.data(), count);

        expandLumaRange_fallback(expected.data(), count);
        expandLumaRange_tested(actual.data, count);
        compare(expected.data(), actual, count, std::max(count, 1));
        cases++;
    }
    return cases;
}

static int testXor()
{
    int cases = 0;
    std::vector<int> keyLengths, lengths;
    for (int i = 1; i <= 40; i++)
        keyLengths.push_back(i);
    for (int i : {47, 48, 63, 64, 65, 100, 256})
        keyLengths.push_back(i);
    for (int i = 0; i <= 80; i++)
        lengths.push_back(i);
    for (int i : {255, 256, 257, 1000, 4099})
        lengths.push_back(i);

    for (int keyLength : keyLengths)
    {
        Buffer key(keyLength);
        fillRandom(key.data, keyLength);
        for (int length : lengths)
        {
            setCase("xorWithKey of %d bytes, key of %d", length, keyLength);
            std::vector<uint8_t> expected(length);
            fillRandom(expected.data(), length);
            Buffer actual(length);
            memcpy(actual.data, expected.data(), length);

            xorWithKey_fallback(expected.data(), length, key.data, keyLength);
            xorWithKey_tested(actual.data, length, key.data, keyLength);
            compare(expected.data(), actual, length, std::max(length, 1));
            cases++;
        }
    }
    return cases;
}

static int testArgbGrey()
{
    int cases = 0;
    auto test = [&](const uint8_t *argb, int count, const char *pixels)
    {
        setCase("argbToGreyOnWhite of %d pixels, %s", count, pixels);
        Buffer src(size_t(count) * 4);
        memcpy(src.data, argb, size_t(count) * 4);
        std::vector<uint8_t> expected(count);
        argbToGreyOnWhite_fallback(src.data, expected.data(), count);
        Buffer actual(count);
        // a pixel that isn't written differs
        for (int i = 0; i < count; i++)
            actual.data[i] = ~expected[i];
        argbToGreyOnWhite_tested(src.data, actual.data, count);
        compare(expected.data(), actual, count, std::max(count, 1));
        cases++;
    };

    // every grey with every alpha (the rounding of both steps)
    std::vector<uint8_t> all(256 * 256 * 4);
    for (int i = 0; i < 256 * 256; i++)
    {
        all[4 * i] = all[4 * i + 1] = all[4 * i + 2] = uint8_t(i & 255);
        all[4 * i + 3] = uint8_t(i >> 8);
    }
    test(all.data(), 256 * 256, "every grey and alpha");

    // colours, the alpha often opaque or transparent; lengths with every remainder mod 16
    std::vector<int> counts;
    for (int i = 0; i <= 80; i++)
        counts.push_back(i);
    for (int i : {255, 256, 257, 1404, 1800})
        counts.push_back(i);
    for (int count : counts)
    {
        std::vector<uint8_t> argb(size_t(count) * 4);
        fillRandom(argb.data(), argb.size());
        for (int i = 0; i < count; i++)
            if (int r = randomBelow(4); r < 2)
                argb[4 * i + 3] = r == 0 ? 0 : 255;
        test(argb.data(), count, "random colours");
    }
    return cases;
}

// As greyscaleimage.cpp calls it: one channel, the rows of the source without padding, those of the target
// padded to 4 bytes (a QImage). The NEON version needs a target of 16 pixels or more (the app takes
// Simd::Base for narrower ones).
static int testResize()
{
    int cases = 0;
    auto test = [&](int srcWidth, int srcHeight, int dstWidth, int dstHeight)
    {
        setCase("ResizeBilinear %dx%d to %dx%d", srcWidth, srcHeight, dstWidth, dstHeight);
        Buffer src(size_t(srcWidth) * srcHeight);
        fillRandom(src.data, size_t(srcWidth) * srcHeight);

        const int stride = (dstWidth + 3) & ~3;
        const size_t size = size_t(stride) * dstHeight;
        std::vector<uint8_t> expected(size);
        fillRandom(expected.data(), size);
        Buffer actual(size);
        // the padding as it was, every pixel inverted: a pixel that isn't written differs
        memcpy(actual.data, expected.data(), size);

        Simd::Base::ResizeBilinear(src.data, srcWidth, srcHeight, srcWidth, expected.data(), dstWidth,
                                   dstHeight, stride, 1);
        for (int y = 0; y < dstHeight; y++)
            for (int x = 0; x < dstWidth; x++)
                actual.data[y * stride + x] = ~expected[y * stride + x];
        resizeBilinear_tested(src.data, srcWidth, srcHeight, srcWidth, actual.data, dstWidth, dstHeight,
                              stride, 1);
        compare(expected.data(), actual, size, stride);
        cases++;
    };

    const int srcWidths[] = {2, 3, 5, 8, 15, 16, 17, 31, 32, 33, 47, 63, 64, 65, 100, 129, 257, 1404};
    const int srcHeights[] = {1, 2, 3, 5, 17, 64, 65, 130};
    const int dstHeights[] = {1, 2, 3, 17, 65, 129};
    std::vector<int> dstWidths;
    for (int i = 16; i <= 48; i++)
        dstWidths.push_back(i);
    for (int i : {63, 64, 65, 100, 129, 255, 1404})
        dstWidths.push_back(i);

    // every pair of widths (narrow sources and strong reductions take another NEON path than the rest), with
    // heights in turn
    int n = 0;
    for (int srcWidth : srcWidths)
        for (int dstWidth : dstWidths)
            for (int k = 0; k < 2; k++, n++)
                test(srcWidth, srcHeights[n % 8], dstWidth, dstHeights[(n / 8 + k) % 6]);

    // pages: reduced, enlarged, a long strip
    test(1600, 2400, 1404, 1872);
    test(800, 1100, 1404, 1930);
    test(720, 6000, 1404, 11700);
    return cases;
}

int main(int argc, char **argv)
{
    const unsigned long long seed = argc > 1 ? strtoull(argv[1], nullptr, 0) : 1;
    rngState = seed;
    signal(SIGSEGV, onCrash);
    signal(SIGBUS, onCrash);
    setvbuf(stdout, nullptr, _IOLBF, 0);

    printf("%s against the scalar versions, seed %llu\n", tested, seed);
    const struct
    {
        const char *name;
        int (*run)();
    } tests[] = {{"rotateBuffer", testRotate},
                 {"findFirstDark/LastDark", testTrimScan},
                 {"expandLumaRange", testLuma},
                 {"xorWithKey", testXor},
                 {"argbToGreyOnWhite", testArgbGrey},
                 {"ResizeBilinear", testResize}};

    for (const auto &test : tests)
    {
        const int differencesBefore = differences;
        const auto start = std::chrono::steady_clock::now();
        // with the inaccessible page after the buffers, then before them
        int cases = 0;
        for (bool before : {false, true})
        {
            Buffer::guardBefore = before;
            cases += test.run();
        }
        const double seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        printf("%-24s %s, %d cases, %.1f s\n", test.name, differences == differencesBefore ? "ok" : "DIFFERS",
               cases, seconds);
    }

    if (differences > 0)
    {
        printf("%d differences\n", differences);
        return 1;
    }
    return 0;
}
