#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace pb::encoder {

// Encoded H.264 output unit: (annexb_access_unit, is_idr)
using EncodedPacket = std::pair<std::vector<uint8_t>, bool>;

class IH264Encoder {
public:
    virtual ~IH264Encoder() = default;
    virtual std::string name() const = 0;
    virtual int width() const = 0;
    virtual int height() const = 0;
    virtual void force_keyframe() = 0;

    // Encode a BGRA frame (src_w x src_h, 4 bytes/pixel) -> normalised Annex B H.264 access units.
    // Automatically scales if (src_w, src_h) != (width(), height()).
    virtual bool encode_bgra(const uint8_t* bgra,
                             int src_w,
                             int src_h,
                             std::vector<EncodedPacket>& out_packets,
                             std::string* err = nullptr) = 0;
};

struct MediaFoundationGuard {
    MediaFoundationGuard();
    ~MediaFoundationGuard();
    bool com_init = false;
    bool mf_init = false;
};

// Create and self-test low-latency H.264 encoder (prefers hardware GPU MFT, falls back to MS H.264 MFT).
// `bitrate_kbps`: e.g. 24000 for 24 Mbps USB, 10000 for 10 Mbps Wi-Fi.
std::unique_ptr<IH264Encoder> create_h264_encoder(int width,
                                                  int height,
                                                  int fps,
                                                  int bitrate_kbps,
                                                  std::string* err = nullptr);

} // namespace pb::encoder
