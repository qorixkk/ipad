#include "encoder.hpp"
#include "annexb.hpp"
#include "nv12.hpp"
#include "high_res_timer.hpp"
#include "win_text.hpp"

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <codecapi.h>
#include <strmif.h>

#include <algorithm>
#include <chrono>
#include <atomic>
#include <mutex>
#include <new>

namespace pb::encoder {

namespace {

using pb::win::wide_to_utf8;

// Explicit GUID definitions so we never depend on platform-specific codecapi.lib definitions in MinGW.
const GUID kCODECAPI_AVLowLatencyMode =
    {0x9c27891a, 0xed7a, 0x40e1, {0x88, 0xe8, 0xb2, 0x27, 0x27, 0xa0, 0x24, 0xee}};
const GUID kCODECAPI_AVEncMPVDefaultBPictureCount =
    {0x8d390aac, 0xdc5c, 0x4200, {0xb5, 0x7f, 0x81, 0x4d, 0x04, 0xba, 0xba, 0xb2}};
const GUID kCODECAPI_AVEncCommonRateControlMode =
    {0x1c0608e9, 0x370c, 0x4710, {0x8a, 0x58, 0xcb, 0x61, 0x81, 0xc4, 0x24, 0x23}};
const GUID kCODECAPI_AVEncCommonMeanBitRate =
    {0xf7222374, 0x2144, 0x4815, {0xb5, 0x50, 0xa3, 0x7f, 0x8e, 0x12, 0xee, 0x52}};
const GUID kCODECAPI_AVEncMPVGOPSize =
    {0x95f31b26, 0x95a4, 0x41aa, {0x93, 0x03, 0x24, 0x6a, 0x7f, 0xc6, 0xee, 0xf1}};
// Official Microsoft GUID for CODECAPI_AVEncVideoForceKeyFrame: {398c1b98-8353-475a-9ef2-8f265d260345}
const GUID kForceKeyFrameGuid =
    {0x398c1b98, 0x8353, 0x475a, {0x9e, 0xf2, 0x8f, 0x26, 0x5d, 0x26, 0x03, 0x45}};
// IID_ICodecAPI: {901db4c7-31ce-41a2-85dc-8fa0bf41b8da}
const GUID kIID_ICodecAPI =
    {0x901db4c7, 0x31ce, 0x41a2, {0x85, 0xdc, 0x8f, 0xa0, 0xbf, 0x41, 0xb8, 0xda}};

template <typename T>
struct ComPtr {
    T* ptr = nullptr;
    ComPtr() = default;
    ~ComPtr() { reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    ComPtr(ComPtr&& o) noexcept : ptr(o.ptr) { o.ptr = nullptr; }
    ComPtr& operator=(ComPtr&& o) noexcept {
        if (this != &o) {
            reset();
            ptr = o.ptr;
            o.ptr = nullptr;
        }
        return *this;
    }
    void reset() {
        if (ptr) {
            ptr->Release();
            ptr = nullptr;
        }
    }
    T** put() {
        reset();
        return &ptr;
    }
    T* operator->() const { return ptr; }
    explicit operator bool() const { return ptr != nullptr; }
};

// One spare allocation per encoder. A transform can hold a buffer even after
// releasing its sample, so recycle only on the last IMFMediaBuffer::Release.
// The shared slot outlives the encoder if an asynchronous MFT is still draining.
struct BufferSlot {
    std::atomic<IMFMediaBuffer*> spare{nullptr};
    ~BufferSlot() {
        if (auto* buf = spare.load()) buf->Release();
    }
};

class InputBuffer final : public IMFMediaBuffer {
public:
    static HRESULT acquire(const std::shared_ptr<BufferSlot>& slot, DWORD bytes, ComPtr<IMFMediaBuffer>& out) {
        ComPtr<IMFMediaBuffer> storage;
        storage.ptr = slot->spare.exchange(nullptr);
        if (!storage) {
            HRESULT hr = MFCreateMemoryBuffer(bytes, storage.put());
            if (FAILED(hr)) return hr;
        }
        auto* wrapper = new (std::nothrow) InputBuffer(slot, std::move(storage));
        if (!wrapper) return E_OUTOFMEMORY;
        *out.put() = wrapper;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (iid != IID_IUnknown && iid != __uuidof(IMFMediaBuffer)) return E_NOINTERFACE;
        *result = static_cast<IMFMediaBuffer*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG count = --refs_;
        if (!count) delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE Lock(BYTE** data, DWORD* capacity, DWORD* length) override {
        return storage_->Lock(data, capacity, length);
    }
    HRESULT STDMETHODCALLTYPE Unlock() override { return storage_->Unlock(); }
    HRESULT STDMETHODCALLTYPE GetCurrentLength(DWORD* n) override { return storage_->GetCurrentLength(n); }
    HRESULT STDMETHODCALLTYPE SetCurrentLength(DWORD n) override { return storage_->SetCurrentLength(n); }
    HRESULT STDMETHODCALLTYPE GetMaxLength(DWORD* n) override { return storage_->GetMaxLength(n); }

private:
    InputBuffer(std::shared_ptr<BufferSlot> slot, ComPtr<IMFMediaBuffer> storage)
        : slot_(std::move(slot)), storage_(std::move(storage)) {}
    ~InputBuffer() {
        // Publish our allocation and release the displaced spare, if any.
        storage_.ptr = slot_->spare.exchange(storage_.ptr);
    }
    std::atomic<ULONG> refs_{1};
    std::shared_ptr<BufferSlot> slot_;
    ComPtr<IMFMediaBuffer> storage_;
};

void set_codec_uint32(ICodecAPI* api, const GUID& guid, uint32_t val) {
    if (!api) return;
    VARIANT v{};
    v.vt = VT_UI4;
    v.ulVal = val;
    api->SetValue(&guid, &v);
}

void set_codec_bool(ICodecAPI* api, const GUID& guid, bool val) {
    if (!api) return;
    VARIANT v{};
    v.vt = VT_BOOL;
    v.boolVal = val ? VARIANT_TRUE : VARIANT_FALSE;
    api->SetValue(&guid, &v);
}

class MftEncoder final : public IH264Encoder {
public:
    MftEncoder(std::string friendly_name, int w, int h, int fps, int bitrate_kbps)
        : name_(std::move(friendly_name)), w_(w), h_(h), fps_(fps), bitrate_kbps_(bitrate_kbps) {}

    ~MftEncoder() override {
        if (mft_) {
            mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, in_stream_id_);
            mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
            mft_.reset();
        }
        if (activate_) {
            activate_->ShutdownObject();
            activate_.reset();
        }
    }

    void adopt_activate(IMFActivate* act) {
        if (act) {
            act->AddRef();
            activate_.ptr = act;
        }
    }

    bool init(IMFActivate* activate, std::string* err) {
        HRESULT hr = activate->ActivateObject(__uuidof(IMFTransform), reinterpret_cast<void**>(mft_.put()));
        if (FAILED(hr) || !mft_) {
            if (err) *err = "无法激活 H.264 MFT 编码器。";
            return false;
        }

        // Check if async MFT and unlock it if required by Media Foundation specification
        ComPtr<IMFAttributes> attrs;
        if (SUCCEEDED(mft_->GetAttributes(attrs.put())) && attrs) {
            UINT32 is_async = FALSE;
            if (SUCCEEDED(attrs->GetUINT32(MF_TRANSFORM_ASYNC, &is_async)) && is_async) {
                attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
                is_async_ = true;
                mft_->QueryInterface(__uuidof(IMFMediaEventGenerator), reinterpret_cast<void**>(event_gen_.put()));
            }
            attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
        }

        DWORD in_count = 0, out_count = 0;
        if (SUCCEEDED(mft_->GetStreamCount(&in_count, &out_count)) && in_count >= 1 && out_count >= 1) {
            if (FAILED(mft_->GetStreamIDs(1, &in_stream_id_, 1, &out_stream_id_))) {
                in_stream_id_ = 0;
                out_stream_id_ = 0;
            }
        }

        mft_->QueryInterface(kIID_ICodecAPI, reinterpret_cast<void**>(codec_api_.put()));
        if (codec_api_) {
            set_codec_bool(codec_api_.ptr, kCODECAPI_AVLowLatencyMode, true);
            set_codec_uint32(codec_api_.ptr, kCODECAPI_AVEncMPVDefaultBPictureCount, 0);
            set_codec_uint32(codec_api_.ptr, kCODECAPI_AVEncCommonRateControlMode, 0); // eAVEncCommonRateControlMode_CBR = 0
            set_codec_uint32(codec_api_.ptr, kCODECAPI_AVEncCommonMeanBitRate, static_cast<uint32_t>(bitrate_kbps_) * 1000u);
            set_codec_uint32(codec_api_.ptr, kCODECAPI_AVEncMPVGOPSize, static_cast<uint32_t>(fps_ * 2));
        }

        // Configure H.264 Output Media Type first (required by MFT encoders)
        ComPtr<IMFMediaType> out_type;
        if (FAILED(MFCreateMediaType(out_type.put()))) return false;
        out_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        out_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        out_type->SetUINT32(MF_MT_AVG_BITRATE, static_cast<UINT32>(bitrate_kbps_) * 1000u);
        MFSetAttributeSize(out_type.ptr, MF_MT_FRAME_SIZE, static_cast<UINT32>(w_), static_cast<UINT32>(h_));
        MFSetAttributeRatio(out_type.ptr, MF_MT_FRAME_RATE, static_cast<UINT32>(fps_), 1);
        MFSetAttributeRatio(out_type.ptr, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        out_type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        out_type->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Base);

        hr = mft_->SetOutputType(out_stream_id_, out_type.ptr, 0);
        if (FAILED(hr)) {
            // Retry with Main profile if hardware encoder prefers Main/High over Constrained Baseline
            out_type->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main);
            hr = mft_->SetOutputType(out_stream_id_, out_type.ptr, 0);
        }
        if (FAILED(hr)) {
            if (err) *err = "SetOutputType(H.264) 失败。";
            return false;
        }

        // Configure NV12 Input Media Type (select matching MFT-advertised NV12 input type if available, else build explicit)
        bool input_set = false;
        for (DWORD idx = 0; idx < 32; ++idx) {
            ComPtr<IMFMediaType> cand;
            if (FAILED(mft_->GetInputAvailableType(in_stream_id_, idx, cand.put()))) break;
            GUID sub{};
            if (SUCCEEDED(cand->GetGUID(MF_MT_SUBTYPE, &sub)) && sub == MFVideoFormat_NV12) {
                MFSetAttributeSize(cand.ptr, MF_MT_FRAME_SIZE, static_cast<UINT32>(w_), static_cast<UINT32>(h_));
                MFSetAttributeRatio(cand.ptr, MF_MT_FRAME_RATE, static_cast<UINT32>(fps_), 1);
                MFSetAttributeRatio(cand.ptr, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
                cand->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
                if (SUCCEEDED(mft_->SetInputType(in_stream_id_, cand.ptr, 0))) {
                    input_set = true;
                    break;
                }
            }
        }
        if (!input_set) {
            ComPtr<IMFMediaType> in_type;
            if (FAILED(MFCreateMediaType(in_type.put()))) return false;
            in_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            in_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
            MFSetAttributeSize(in_type.ptr, MF_MT_FRAME_SIZE, static_cast<UINT32>(w_), static_cast<UINT32>(h_));
            MFSetAttributeRatio(in_type.ptr, MF_MT_FRAME_RATE, static_cast<UINT32>(fps_), 1);
            MFSetAttributeRatio(in_type.ptr, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
            in_type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            if (FAILED(mft_->SetInputType(in_stream_id_, in_type.ptr, 0))) {
                if (err) *err = "SetInputType(NV12) 失败。";
                return false;
            }
        }

        // Re-apply low-latency properties post media-type negotiation (some MFTs reset options on SetInputType)
        if (codec_api_) {
            set_codec_bool(codec_api_.ptr, kCODECAPI_AVLowLatencyMode, true);
            set_codec_uint32(codec_api_.ptr, kCODECAPI_AVEncMPVDefaultBPictureCount, 0);
        }

        refresh_sequence_header();

        MFT_OUTPUT_STREAM_INFO osi{};
        if (SUCCEEDED(mft_->GetOutputStreamInfo(out_stream_id_, &osi))) {
            provides_output_samples_ = (osi.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
            out_buf_size_ = std::max<DWORD>(osi.cbSize, static_cast<DWORD>(w_ * h_));
        } else {
            out_buf_size_ = static_cast<DWORD>(w_ * h_);
        }

        mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

        return true;
    }

    std::string name() const override { return name_; }
    int width() const override { return w_; }
    int height() const override { return h_; }

    void force_keyframe() override {
        force_idr_ = true;
    }

    bool encode_bgra(const uint8_t* bgra,
                     int src_w,
                     int src_h,
                     std::vector<EncodedPacket>& out_packets,
                     std::string* err) override {
        out_packets.clear();
        if (!bgra || src_w <= 0 || src_h <= 0) {
            if (err) *err = "无效的 BGRA 输入帧。";
            return false;
        }
        converter_.prepare(src_w, w_);

        if (force_idr_ && codec_api_) {
            set_codec_uint32(codec_api_.ptr, kForceKeyFrameGuid, 1);
            force_idr_ = false;
        }

        ComPtr<IMFSample> in_sample;
        if (!create_nv12_sample(bgra, src_w, src_h, in_sample, err)) return false;

        if (is_async_ && event_gen_) {
            return encode_async_event_driven(in_sample.ptr, out_packets, err);
        }
        return encode_sync(in_sample.ptr, out_packets, err);
    }

private:
    void refresh_sequence_header() {
        ComPtr<IMFMediaType> cur_out;
        if (SUCCEEDED(mft_->GetOutputCurrentType(out_stream_id_, cur_out.put())) && cur_out) {
            UINT32 blob_size = 0;
            if (SUCCEEDED(cur_out->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &blob_size)) && blob_size > 0) {
                std::vector<uint8_t> seq(blob_size);
                if (SUCCEEDED(cur_out->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, seq.data(), blob_size, &blob_size))) {
                    normaliser_.set_sequence_header(seq.data(), seq.size());
                }
            }
        }
    }

    bool create_nv12_sample(const uint8_t* bgra, int src_w, int src_h,
                            ComPtr<IMFSample>& sample, std::string* err) {
        if (FAILED(MFCreateSample(sample.put()))) {
            if (err) *err = "MFCreateSample 失败。";
            return false;
        }
        ComPtr<IMFMediaBuffer> buf;
        const DWORD size = static_cast<DWORD>(static_cast<size_t>(w_) * h_ * 3 / 2);
        if (FAILED(InputBuffer::acquire(input_slot_, size, buf))) {
            if (err) *err = "MFCreateMemoryBuffer 失败。";
            return false;
        }
        BYTE* dst = nullptr;
        if (FAILED(buf->Lock(&dst, nullptr, nullptr))) return false;
        // The MFT may retain its sample; write into this frame's own buffer, never recycle it early.
        converter_.convert(bgra, src_w, src_h, dst, w_, h_);
        if (FAILED(buf->Unlock()) || FAILED(buf->SetCurrentLength(size)) || FAILED(sample->AddBuffer(buf.ptr))) {
            if (err) *err = "写入 NV12 样本失败。";
            return false;
        }
        LONGLONG dur = 10000000LL / std::max(1, fps_);
        sample->SetSampleTime(frame_index_ * dur);
        sample->SetSampleDuration(dur);
        ++frame_index_;
        return true;
    }

    bool pull_one_output(std::vector<EncodedPacket>& out_packets) {
        MFT_OUTPUT_DATA_BUFFER odb{};
        odb.dwStreamID = out_stream_id_;
        ComPtr<IMFSample> alloc_sample;
        if (!provides_output_samples_) {
            if (FAILED(MFCreateSample(alloc_sample.put()))) return false;
            ComPtr<IMFMediaBuffer> mb;
            if (FAILED(MFCreateMemoryBuffer(out_buf_size_, mb.put()))) return false;
            alloc_sample->AddBuffer(mb.ptr);
            odb.pSample = alloc_sample.ptr;
        }

        DWORD status = 0;
        HRESULT hr = mft_->ProcessOutput(0, 1, &odb, &status);
        if (odb.pEvents) odb.pEvents->Release();

        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            ComPtr<IMFMediaType> new_out;
            if (SUCCEEDED(mft_->GetOutputAvailableType(out_stream_id_, 0, new_out.put()))) {
                mft_->SetOutputType(out_stream_id_, new_out.ptr, 0);
                refresh_sequence_header();
            }
            return true;
        }
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT || FAILED(hr)) {
            if (provides_output_samples_ && odb.pSample) odb.pSample->Release();
            return false;
        }

        IMFSample* out_sample = odb.pSample;
        if (out_sample) {
            ComPtr<IMFMediaBuffer> contig;
            if (SUCCEEDED(out_sample->ConvertToContiguousBuffer(contig.put())) && contig) {
                BYTE* data = nullptr;
                DWORD cur_len = 0;
                if (SUCCEEDED(contig->Lock(&data, nullptr, &cur_len))) {
                    if (cur_len > 0) {
                        auto [au, is_idr] = normaliser_.access_unit(data, cur_len);
                        if (!au.empty()) out_packets.emplace_back(std::move(au), is_idr);
                    }
                    contig->Unlock();
                }
            }
            if (provides_output_samples_) {
                out_sample->Release();
            }
        }
        return true;
    }

    bool encode_sync(IMFSample* in_sample, std::vector<EncodedPacket>& out_packets, std::string* err) {
        HRESULT hr = mft_->ProcessInput(in_stream_id_, in_sample, 0);
        if (hr == MF_E_NOTACCEPTING) {
            while (pull_one_output(out_packets)) {}
            hr = mft_->ProcessInput(in_stream_id_, in_sample, 0);
        }
        if (FAILED(hr)) {
            if (err) *err = "MFT ProcessInput 失败。";
            return false;
        }
        while (pull_one_output(out_packets)) {}
        return true;
    }

    bool encode_async_event_driven(IMFSample* in_sample, std::vector<EncodedPacket>& out_packets, std::string* err) {
        bool fed = false;

        if (need_input_credits_ > 0) {
            --need_input_credits_;
            if (FAILED(mft_->ProcessInput(in_stream_id_, in_sample, 0))) {
                if (err) *err = "异步硬件编码器 ProcessInput(credit) 失败。";
                return false;
            }
            fed = true;
        }

        // Sleep(1) can overshoot. Bound polling by elapsed time without
        // changing the global timer resolution.
        using namespace std::chrono;
        const auto start = steady_clock::now();
        while (steady_clock::now() - start < milliseconds(250)) {
            bool drained_any = false;
            for (int burst = 0; burst < 16; ++burst) {
                ComPtr<IMFMediaEvent> ev;
                HRESULT hr = event_gen_->GetEvent(MF_EVENT_FLAG_NO_WAIT, ev.put());
                if (hr == MF_E_NO_EVENTS_AVAILABLE) break;
                if (FAILED(hr) || !ev) {
                    if (err) *err = "读取异步编码器事件失败。";
                    return false;
                }
                drained_any = true;
                MediaEventType met = MEUnknown;
                HRESULT event_status = S_OK;
                if (FAILED(ev->GetType(&met)) || met == MEError ||
                    FAILED(ev->GetStatus(&event_status)) || FAILED(event_status)) {
                    if (err) *err = "异步编码器报告错误。";
                    return false;
                }
                if (met == METransformNeedInput) {
                    if (!fed) {
                        if (FAILED(mft_->ProcessInput(in_stream_id_, in_sample, 0))) {
                            if (err) *err = "异步硬件编码器 ProcessInput 失败。";
                            return false;
                        }
                        fed = true;
                    } else {
                        ++need_input_credits_;
                    }
                } else if (met == METransformHaveOutput) {
                    pull_one_output(out_packets);
                }
            }

            if (fed && !out_packets.empty()) {
                return true;
            }
            // During initial 1-2 frame pipeline prime, return once input is accepted and immediate events are checked
            if (fed && !drained_any && steady_clock::now() - start >= milliseconds(25)) {
                return true;
            }
            if (!drained_any) event_timer_.sleep_seconds(0.0005);
        }

        if (!fed && err) {
            *err = "异步硬件编码器等待 METransformNeedInput 超时。";
        }
        return fed;
    }

    std::string name_;
    int w_ = 0;
    int h_ = 0;
    int fps_ = 60;
    int bitrate_kbps_ = 10000;

    ComPtr<IMFActivate> activate_;
    ComPtr<IMFTransform> mft_;
    ComPtr<ICodecAPI> codec_api_;
    ComPtr<IMFMediaEventGenerator> event_gen_;

    DWORD in_stream_id_ = 0;
    DWORD out_stream_id_ = 0;
    DWORD out_buf_size_ = 0;
    bool is_async_ = false;
    bool provides_output_samples_ = false;
    int need_input_credits_ = 0;

    int64_t frame_index_ = 0;
    bool force_idr_ = false;
    std::shared_ptr<BufferSlot> input_slot_ = std::make_shared<BufferSlot>();
    Nv12Converter converter_;
    win::HighResTimer event_timer_;
    annexb::Normaliser normaliser_;
};

bool probe_encoder_activate(IMFActivate* act,
                            const std::string& label,
                            int w,
                            int h,
                            int fps,
                            int bitrate_kbps,
                            std::string* err) {
    auto probe = std::make_unique<MftEncoder>(label, w, h, fps, bitrate_kbps);
    probe->adopt_activate(act);
    if (!probe->init(act, err)) {
        return false;
    }
    std::vector<uint8_t> dummy_bgra(static_cast<size_t>(w) * h * 4, 0x40);
    bool saw_idr = false;
    for (int i = 0; i < 8 && !saw_idr; ++i) {
        std::vector<EncodedPacket> pkts;
        if (!probe->encode_bgra(dummy_bgra.data(), w, h, pkts, err)) break;
        for (const auto& [au, idr] : pkts) {
            if (idr && !au.empty()) saw_idr = true;
        }
    }
    if (!saw_idr && err) {
        *err = label + " 自检未输出有效的 H.264 IDR 关键帧。";
    }
    return saw_idr;
}

std::mutex g_verified_mft_mu;
int g_verified_mft_pass = -1;
std::string g_verified_mft_label;

std::string activate_label(IMFActivate* act, int pass) {
    wchar_t* fname = nullptr;
    UINT32 flen = 0;
    std::string label = (pass == 0) ? "Hardware H.264 MFT" : "Software H.264 MFT";
    if (SUCCEEDED(act->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &fname, &flen)) && fname) {
        std::string got = wide_to_utf8(fname);
        if (!got.empty()) label = got + (pass == 0 ? " (GPU)" : " (CPU)");
        CoTaskMemFree(fname);
    }
    return label;
}

std::unique_ptr<MftEncoder> create_fresh_by_index(UINT32 enum_flags,
                                                  int pass,
                                                  const MFT_REGISTER_TYPE_INFO& out_info,
                                                  UINT32 target_index,
                                                  const std::string& label,
                                                  int w,
                                                  int h,
                                                  int fps,
                                                  int bitrate_kbps,
                                                  std::string* err) {
    IMFActivate** fresh = nullptr;
    UINT32 count = 0;
    if (FAILED(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, enum_flags, nullptr, &out_info, &fresh, &count)) ||
        !fresh || count == 0) {
        if (fresh) {
            for (UINT32 j = 0; j < count; ++j) fresh[j]->Release();
            CoTaskMemFree(fresh);
        }
        if (err) *err = "无法重新枚举已验证的 H.264 MFT 激活器。";
        return nullptr;
    }

    UINT32 match = target_index;
    if (match >= count || activate_label(fresh[match], pass) != label) {
        for (UINT32 j = 0; j < count; ++j) {
            if (activate_label(fresh[j], pass) == label) {
                match = j;
                break;
            }
        }
    }

    std::unique_ptr<MftEncoder> enc;
    for (UINT32 j = 0; j < count; ++j) {
        if (j == match) {
            enc = std::make_unique<MftEncoder>(label, w, h, fps, bitrate_kbps);
            enc->adopt_activate(fresh[j]);
            if (!enc->init(fresh[j], err)) {
                enc.reset();
            }
        }
        fresh[j]->Release();
    }
    CoTaskMemFree(fresh);
    return enc;
}

} // namespace

MediaFoundationGuard::MediaFoundationGuard() {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    com_init = (hr == S_OK || hr == S_FALSE);
    mf_init = SUCCEEDED(MFStartup(MF_VERSION));
}

MediaFoundationGuard::~MediaFoundationGuard() {
    if (mf_init) MFShutdown();
    if (com_init) CoUninitialize();
}

std::unique_ptr<IH264Encoder> create_h264_encoder(int width,
                                                  int height,
                                                  int fps,
                                                  int bitrate_kbps,
                                                  std::string* err) {
    width = std::max(2, (width / 2) * 2);
    height = std::max(2, (height / 2) * 2);

    MFT_REGISTER_TYPE_INFO out_info{};
    out_info.guidMajorType = MFMediaType_Video;
    out_info.guidSubtype = MFVideoFormat_H264;

    const UINT32 flag_passes[] = {
        MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
        MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER
    };

    // Fast path: reuse an MFT already verified to produce valid H.264 IDR frames in this process.
    {
        int cached_pass = -1;
        std::string cached_label;
        {
            std::lock_guard<std::mutex> lk(g_verified_mft_mu);
            cached_pass = g_verified_mft_pass;
            cached_label = g_verified_mft_label;
        }
        if (cached_pass >= 0 && cached_pass < 2 && !cached_label.empty()) {
            auto fast = create_fresh_by_index(flag_passes[cached_pass], cached_pass, out_info,
                                              UINT32_MAX, cached_label,
                                              width, height, fps, bitrate_kbps, nullptr);
            if (fast) return fast;
        }
    }

    std::string errors;
    for (int pass = 0; pass < 2; ++pass) {
        IMFActivate** activates = nullptr;
        UINT32 count = 0;
        HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flag_passes[pass], nullptr, &out_info, &activates, &count);
        if (FAILED(hr) || count == 0 || !activates) continue;

        int winning_index = -1;
        std::string winning_label;

        for (UINT32 i = 0; i < count; ++i) {
            std::string label = activate_label(activates[i], pass);

            if (winning_index < 0) {
                std::string one_err;
                if (probe_encoder_activate(activates[i], label, width, height, fps, bitrate_kbps, &one_err)) {
                    winning_index = static_cast<int>(i);
                    winning_label = label;
                } else if (!one_err.empty()) {
                    if (!errors.empty()) errors += "; ";
                    errors += one_err;
                }
            }
            activates[i]->Release();
        }
        CoTaskMemFree(activates);

        if (winning_index >= 0) {
            std::string fresh_err;
            auto chosen = create_fresh_by_index(flag_passes[pass], pass, out_info,
                                                static_cast<UINT32>(winning_index), winning_label,
                                                width, height, fps, bitrate_kbps, &fresh_err);
            if (chosen) {
                std::lock_guard<std::mutex> lk(g_verified_mft_mu);
                g_verified_mft_pass = pass;
                g_verified_mft_label = winning_label;
                return chosen;
            }
            if (!fresh_err.empty()) {
                if (!errors.empty()) errors += "; ";
                errors += fresh_err;
            }
        }
    }

    if (err) {
        *err = "没有可用的 Media Foundation H.264 编码器" + (errors.empty() ? "。" : (": " + errors));
    }
    return nullptr;
}

} // namespace pb::encoder
