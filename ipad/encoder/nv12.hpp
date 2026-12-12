#pragma once

#include <cstdint>
#include <vector>

namespace pb::encoder {

// Tightly packed BGRA -> studio-range BT.709 NV12. Prepare outside the MFT
// buffer lock so resizing the two scaling rows cannot throw while locked.
class Nv12Converter {
public:
    void prepare(int src_w, int dst_w);
    // All dimensions positive; dst_w and dst_h must be even.
    void convert(const uint8_t* src, int src_w, int src_h,
                 uint8_t* dst, int dst_w, int dst_h) noexcept;

private:
    int mapped_width_ = 0;
    std::vector<int> offsets_;
    std::vector<uint8_t> scaled_rows_;
};

} // namespace pb::encoder
