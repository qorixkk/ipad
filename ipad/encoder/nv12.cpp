#include "nv12.hpp"

#include <cstring>

#if defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) || defined(_M_X64)
#define PB_X86_SIMD
#include <tmmintrin.h>
#ifdef _MSC_VER
#include <intrin.h>
#define PB_SSSE3
#else
#define PB_SSSE3 __attribute__((target("ssse3")))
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
#endif

uint8_t pixel_y(const uint8_t* p) {
    return static_cast<uint8_t>(((16 * p[0] + 157 * p[1] + 47 * p[2] + 128) >> 8) + 16);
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
#ifdef PB_X86_SIMD
    static const bool simd = has_ssse3();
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
    for (int y = 0; y < dst_h; y += 2) {
        const auto* top = row(y, 0);
        const auto* bottom = row(y + 1, 1);
        auto* y0 = dst + static_cast<size_t>(y) * dst_w;
        auto* y1 = y0 + dst_w;
        auto* uv = uv_plane + static_cast<size_t>(y / 2) * dst_w;
        int x = 0;
#ifdef PB_X86_SIMD
        if (simd) x = convert_blocks(top, bottom, y0, y1, uv, dst_w);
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
    }
}

} // namespace pb::encoder
