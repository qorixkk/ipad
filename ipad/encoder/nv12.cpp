#include "nv12.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <thread>

#if defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) || defined(_M_X64)
#define PB_X86_SIMD
#include <immintrin.h>
#ifdef _MSC_VER
#include <intrin.h>
#define PB_SSSE3
#define PB_AVX2
#else
#define PB_SSSE3 __attribute__((target("ssse3")))
#define PB_AVX2 __attribute__((target("avx2")))
#endif
#endif

namespace pb::encoder {
namespace {

#ifdef PB_X86_SIMD
bool has_ssse3() {
#ifdef _MSC_VER
    int cpu[4]{};
    __cpuid(cpu, 1);
    return (cpu[2] & (1 << 9)) != 0;
#else
    return __builtin_cpu_supports("ssse3");
#endif
}

bool has_avx2() {
#ifdef _MSC_VER
    int cpu[4]{};
    __cpuid(cpu, 0);
    if (cpu[0] < 7) return false;
    __cpuid(cpu, 1);
    // Both CPU support and OS context saving for XMM/YMM are required.
    if ((cpu[2] & (3 << 27)) != (3 << 27) || (_xgetbv(0) & 6) != 6) return false;
    __cpuidex(cpu, 7, 0);
    return (cpu[1] & (1 << 5)) != 0;
#else
    return __builtin_cpu_supports("avx2");
#endif
}

// Center RGB around zero so even the 157 coefficient fits PMADDUBSW:
// unsigned coefficients times signed pixels, sum in [-28160,27940].
PB_SSSE3 inline __m128i luma(__m128i first, __m128i second) {
    const __m128i center = _mm_set1_epi8(-128);
    const __m128i weights = _mm_set1_epi32((47 << 16) | (157 << 8) | 16);
    const auto a = _mm_maddubs_epi16(weights, _mm_xor_si128(first, center));
    const auto b = _mm_maddubs_epi16(weights, _mm_xor_si128(second, center));
    const auto bias = _mm_set1_epi16(128 * 220 + 128 + (16 << 8));
    return _mm_srli_epi16(_mm_add_epi16(_mm_hadd_epi16(a, b), bias), 8);
}

// Sum four pixels per chroma sample before rounding, just like the scalar path.
PB_SSSE3 inline __m128i average_blocks(__m128i top, __m128i bottom) {
    const auto zero = _mm_setzero_si128();
    const auto a = _mm_add_epi16(_mm_unpacklo_epi8(top, zero), _mm_unpacklo_epi8(bottom, zero));
    const auto b = _mm_add_epi16(_mm_unpackhi_epi8(top, zero), _mm_unpackhi_epi8(bottom, zero));
    const auto sum = _mm_add_epi16(_mm_unpacklo_epi64(a, b), _mm_unpackhi_epi64(a, b));
    return _mm_srli_epi16(_mm_add_epi16(sum, _mm_set1_epi16(2)), 2);
}

PB_SSSE3 int convert_blocks(const uint8_t* row0, const uint8_t* row1,
                            uint8_t* y0, uint8_t* y1, uint8_t* uv, int width) {
    const auto u_coeff = _mm_setr_epi8(112,-87,-26,0, 112,-87,-26,0, 112,-87,-26,0, 112,-87,-26,0);
    const auto v_coeff = _mm_setr_epi8(-10,-102,112,0, -10,-102,112,0, -10,-102,112,0, -10,-102,112,0);
    const auto interleave = _mm_setr_epi8(1,9,3,11,5,13,7,15, -1,-1,-1,-1,-1,-1,-1,-1);
    int x = 0;
    for (; x + 8 <= width; x += 8) {
        const auto a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row0 + x * 4));
        const auto b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row0 + x * 4 + 16));
        const auto c = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row1 + x * 4));
        const auto d = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row1 + x * 4 + 16));
        const auto y = _mm_packus_epi16(luma(a, b), luma(c, d));
        _mm_storel_epi64(reinterpret_cast<__m128i*>(y0 + x), y);
        _mm_storel_epi64(reinterpret_cast<__m128i*>(y1 + x), _mm_srli_si128(y, 8));
        const auto avg = _mm_packus_epi16(average_blocks(a, c), average_blocks(b, d));
        const auto chroma = _mm_hadd_epi16(_mm_maddubs_epi16(avg, u_coeff), _mm_maddubs_epi16(avg, v_coeff));
        // Add 128 for rounding and 128 << 8 for UV center, modulo 65536.
        const auto packed = _mm_shuffle_epi8(_mm_add_epi16(chroma, _mm_set1_epi16(-32640)), interleave);
        _mm_storel_epi64(reinterpret_cast<__m128i*>(uv + x), packed);
    }
    return x;
}

// Same integer equations as the SSSE3 path, on two 8-pixel blocks at once.
PB_AVX2 inline __m256i luma(__m256i first, __m256i second) {
    const auto center = _mm256_set1_epi8(-128);
    const auto weights = _mm256_set1_epi32((47 << 16) | (157 << 8) | 16);
    const auto a = _mm256_maddubs_epi16(weights, _mm256_xor_si256(first, center));
    const auto b = _mm256_maddubs_epi16(weights, _mm256_xor_si256(second, center));
    const auto bias = _mm256_set1_epi16(128 * 220 + 128 + (16 << 8));
    return _mm256_srli_epi16(_mm256_add_epi16(_mm256_hadd_epi16(a, b), bias), 8);
}

PB_AVX2 inline __m256i average_blocks(__m256i top, __m256i bottom) {
    const auto zero = _mm256_setzero_si256();
    const auto a = _mm256_add_epi16(_mm256_unpacklo_epi8(top, zero), _mm256_unpacklo_epi8(bottom, zero));
    const auto b = _mm256_add_epi16(_mm256_unpackhi_epi8(top, zero), _mm256_unpackhi_epi8(bottom, zero));
    const auto sum = _mm256_add_epi16(_mm256_unpacklo_epi64(a, b), _mm256_unpackhi_epi64(a, b));
    return _mm256_srli_epi16(_mm256_add_epi16(sum, _mm256_set1_epi16(2)), 2);
}

PB_AVX2 int convert_wide_blocks(const uint8_t* row0, const uint8_t* row1,
                               uint8_t* y0, uint8_t* y1, uint8_t* uv, int width) {
    const auto u = _mm256_broadcastsi128_si256(_mm_setr_epi8(112,-87,-26,0, 112,-87,-26,0, 112,-87,-26,0, 112,-87,-26,0));
    const auto v = _mm256_broadcastsi128_si256(_mm_setr_epi8(-10,-102,112,0, -10,-102,112,0, -10,-102,112,0, -10,-102,112,0));
    const auto interleave = _mm256_broadcastsi128_si256(_mm_setr_epi8(1,9,3,11,5,13,7,15, -1,-1,-1,-1,-1,-1,-1,-1));
    // Horizontal adds and packs are lane-local. Restore scanline order before storing.
    const auto order = _mm256_setr_epi32(0,4,1,5,2,6,3,7);
    int x = 0;
    for (; x + 16 <= width; x += 16) {
        const auto a = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row0 + x * 4));
        const auto b = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row0 + x * 4 + 32));
        const auto c = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row1 + x * 4));
        const auto d = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row1 + x * 4 + 32));
        const auto y = _mm256_permutevar8x32_epi32(_mm256_packus_epi16(luma(a,b), luma(c,d)), order);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(y0 + x), _mm256_castsi256_si128(y));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(y1 + x), _mm256_extracti128_si256(y, 1));
        const auto avg = _mm256_packus_epi16(average_blocks(a,c), average_blocks(b,d));
        const auto chroma = _mm256_hadd_epi16(_mm256_maddubs_epi16(avg, u), _mm256_maddubs_epi16(avg, v));
        const auto packed = _mm256_shuffle_epi8(_mm256_add_epi16(chroma, _mm256_set1_epi16(-32640)), interleave);
        const auto pairs = _mm256_permutevar8x32_epi32(packed, order);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(uv + x), _mm256_castsi256_si128(pairs));
    }
    return x;
}
#endif

uint8_t pixel_y(const uint8_t* p) {
    return static_cast<uint8_t>(((16 * p[0] + 157 * p[1] + 47 * p[2] + 128) >> 8) + 16);
}

// Each job owns whole pairs of rows, including their UV samples. The caller
// also drains the work so a busy thread pool cannot stall an entire frame.
template <typename F>
void convert_parallel(int height, const F& rows) noexcept {
    struct Work {
        const F& rows;
        int height;
        std::atomic<int> next{0};
        void run() noexcept {
            constexpr int chunk = 64;
            for (;;) {
                const int first = next.fetch_add(chunk, std::memory_order_relaxed);
                if (first >= height) return;
                rows(first, std::min(first + chunk, height));
            }
        }
        static void CALLBACK invoke(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) {
            static_cast<Work*>(context)->run();
        }
    } work{rows, height};

    static const unsigned cpus = std::thread::hardware_concurrency();
    PTP_WORK task = cpus >= 4 ? CreateThreadpoolWork(Work::invoke, &work, nullptr) : nullptr;
    if (!task) {
        rows(0, height);
        return;
    }
    SubmitThreadpoolWork(task);
    if (cpus >= 8) SubmitThreadpoolWork(task);
    if (cpus >= 12) SubmitThreadpoolWork(task);
    work.run();
    // Only in-flight batches need to finish. Cancel callbacks that never started.
    WaitForThreadpoolWorkCallbacks(task, TRUE);
    CloseThreadpoolWork(task);
}

} // namespace

void Nv12Converter::prepare(int src_w, int dst_w) {
    if (src_w == dst_w || (mapped_width_ == src_w && offsets_.size() == static_cast<size_t>(dst_w))) return;
    offsets_.resize(dst_w);
    scaled_rows_.resize(static_cast<size_t>(dst_w) * 8);
    for (int x = 0; x < dst_w; ++x) offsets_[x] = static_cast<int>(int64_t(x) * src_w / dst_w) * 4;
    mapped_width_ = src_w;
}

void Nv12Converter::convert(const uint8_t* src, int src_w, int src_h,
                            uint8_t* dst, int dst_w, int dst_h) noexcept {
    dst_w &= ~1;
    dst_h &= ~1;
    if (!src || !dst || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) return;
#ifdef PB_X86_SIMD
    static const bool simd = has_ssse3();
    static const bool wide = has_avx2();
#endif
    const auto row = [&](int y, int slot) -> const uint8_t* {
        const size_t sy = src_h == dst_h ? y : int64_t(y) * src_h / dst_h;
        const uint8_t* pixels = src + sy * src_w * 4;
        if (src_w == dst_w) return pixels;
        auto* scaled = scaled_rows_.data() + slot * dst_w * 4;
        for (int x = 0; x < dst_w; ++x) std::memcpy(scaled + 4 * x, pixels + offsets_[x], 4);
        return scaled;
    };
    auto* uv_plane = dst + static_cast<size_t>(dst_w) * dst_h;
    const auto convert_pair = [&](int y) {
        const auto* top = row(y, 0);
        const auto* bottom = row(y + 1, 1);
        auto* y0 = dst + static_cast<size_t>(y) * dst_w;
        auto* y1 = y0 + dst_w;
        auto* uv = uv_plane + static_cast<size_t>(y / 2) * dst_w;
        int x = 0;
#ifdef PB_X86_SIMD
        if (wide && dst_w >= 16) x = convert_wide_blocks(top, bottom, y0, y1, uv, dst_w);
        if (simd && dst_w - x >= 8) {
            x += convert_blocks(top + 4 * x, bottom + 4 * x, y0 + x, y1 + x, uv + x, dst_w - x);
        }
#endif
        for (; x < dst_w; x += 2) {
            const auto* a = top + x * 4;
            const auto* b = bottom + x * 4;
            y0[x] = pixel_y(a);
            y0[x + 1] = pixel_y(a + 4);
            y1[x] = pixel_y(b);
            y1[x + 1] = pixel_y(b + 4);
            const auto avg = [&](int i) { return (a[i] + a[i+4] + b[i] + b[i+4] + 2) >> 2; };
            const int blue = avg(0), green = avg(1), red = avg(2);
            uv[x] = static_cast<uint8_t>(((112 * blue - 87 * green - 26 * red + 128) >> 8) + 128);
            uv[x+1] = static_cast<uint8_t>(((-10 * blue - 102 * green + 112 * red + 128) >> 8) + 128);
        }
    };
    const auto rows = [&](int first, int end) {
        for (int y = first; y < end; y += 2) convert_pair(y);
    };
    // Horizontal scaling uses shared scratch rows. Keep that path serial.
    if (src_w == dst_w && int64_t(dst_w) * dst_h >= 1920 * 1080) {
        convert_parallel(dst_h, rows);
    } else {
        rows(0, dst_h);
    }
}

} // namespace pb::encoder
