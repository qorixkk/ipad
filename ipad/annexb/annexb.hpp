#pragma once

#include <cstdint>
#include <utility>
#include <vector>

namespace pb::annexb {

constexpr uint8_t NAL_SLICE = 1;
constexpr uint8_t NAL_IDR   = 5;
constexpr uint8_t NAL_SEI   = 6;
constexpr uint8_t NAL_SPS   = 7;
constexpr uint8_t NAL_PPS   = 8;
constexpr uint8_t NAL_AUD   = 9;


std::vector<std::vector<uint8_t>> split_nals(const uint8_t* data, size_t len);

inline uint8_t nal_type(const std::vector<uint8_t>& nal) {
    return nal.empty() ? 0 : (nal[0] & 0x1Fu);
}

class Normaliser {
public:
    
    void set_sequence_header(const uint8_t* data, size_t len);

   
    std::pair<std::vector<uint8_t>, bool> access_unit(const uint8_t* data, size_t len);

    bool has_parameter_sets() const { return !sps_.empty() && !pps_.empty(); }

private:
    std::vector<uint8_t> sps_;
    std::vector<uint8_t> pps_;
};

} 
