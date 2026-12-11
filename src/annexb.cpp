#include "annexb.hpp"

#include <algorithm>

namespace pb::annexb {

namespace {

size_t find_start_code3(const uint8_t* data, size_t len, size_t from) {
    if (len < 3 || from + 3 > len) return len;
    for (size_t i = from; i + 3 <= len; ++i) {
        if (data[i] == 0x00 && data[i + 1] == 0x00 && data[i + 2] == 0x01) {
            return i;
        }
    }
    return len;
}

} // namespace

std::vector<std::vector<uint8_t>> split_nals(const uint8_t* data, size_t len) {
    std::vector<std::vector<uint8_t>> raw;
    size_t pos = 0;
    bool have_start = false;
    size_t start = 0;

    while (true) {
        size_t i = find_start_code3(data, len, pos);
        if (i >= len) break;
        if (have_start) {
            raw.emplace_back(data + start, data + i);
        }
        start = pos = i + 3;
        have_start = true;
    }
    if (have_start && start <= len) {
        raw.emplace_back(data + start, data + len);
    }

    std::vector<std::vector<uint8_t>> out;
    out.reserve(raw.size());
    for (auto& nal : raw) {
        while (!nal.empty() && nal.back() == 0x00) {
            nal.pop_back();
        }
        if (!nal.empty()) {
            out.push_back(std::move(nal));
        }
    }
    return out;
}

void Normaliser::set_sequence_header(const uint8_t* data, size_t len) {
    for (auto& nal : split_nals(data, len)) {
        uint8_t t = nal_type(nal);
        if (t == NAL_SPS) sps_ = std::move(nal);
        else if (t == NAL_PPS) pps_ = std::move(nal);
    }
}

std::pair<std::vector<uint8_t>, bool> Normaliser::access_unit(const uint8_t* data, size_t len) {
    auto all_nals = split_nals(data, len);
    std::vector<std::vector<uint8_t>> nals;
    nals.reserve(all_nals.size() + 2);

    for (auto& n : all_nals) {
        uint8_t t = nal_type(n);
        if (t == NAL_AUD) continue;
        if (t == NAL_SPS) sps_ = n;
        else if (t == NAL_PPS) pps_ = n;
        nals.push_back(std::move(n));
    }

    if (nals.empty()) {
        return {{}, false};
    }

    bool is_idr = false;
    size_t first_idr = 0;
    for (size_t i = 0; i < nals.size(); ++i) {
        if (nal_type(nals[i]) == NAL_IDR) {
            is_idr = true;
            first_idr = i;
            break;
        }
    }

    if (is_idr) {
        bool has_sps_before = false;
        bool has_pps_before = false;
        for (size_t i = 0; i < first_idr; ++i) {
            uint8_t t = nal_type(nals[i]);
            if (t == NAL_SPS) has_sps_before = true;
            if (t == NAL_PPS) has_pps_before = true;
        }
        if ((!has_sps_before || !has_pps_before) && !sps_.empty() && !pps_.empty()) {
            std::vector<std::vector<uint8_t>> rebuilt;
            rebuilt.reserve(nals.size() + 2);
            rebuilt.push_back(sps_);
            rebuilt.push_back(pps_);
            for (size_t i = 0; i < first_idr; ++i) {
                uint8_t t = nal_type(nals[i]);
                if (t != NAL_SPS && t != NAL_PPS) {
                    rebuilt.push_back(std::move(nals[i]));
                }
            }
            for (size_t i = first_idr; i < nals.size(); ++i) {
                rebuilt.push_back(std::move(nals[i]));
            }
            nals = std::move(rebuilt);
        }
    }

    size_t total_bytes = 0;
    for (const auto& n : nals) {
        total_bytes += 4 + n.size();
    }
    std::vector<uint8_t> out;
    out.reserve(total_bytes);
    for (const auto& n : nals) {
        out.push_back(0x00);
        out.push_back(0x00);
        out.push_back(0x00);
        out.push_back(0x01);
        out.insert(out.end(), n.begin(), n.end());
    }
    return {std::move(out), is_idr};
}

} // namespace pb::annexb
