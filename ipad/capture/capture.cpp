#include "capture.hpp"
#include "win_text.hpp"

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dxgi1_5.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

namespace pb::capture {

namespace {

using pb::win::wide_to_utf8;
using pb::win::utf8_to_wide;

std::string to_upper(std::string s) {
    for (char& c : s) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return s;
}

bool g_selftest_synthetic_fallback = false;

class SyntheticPatternCapturer final : public IFrameCapturer {
public:
    explicit SyntheticPatternCapturer(const MonitorInfo& mon) : mon_(mon) {}
    std::string backend_name() const override { return "Synthetic-CI"; }
    int width() const override { return mon_.w; }
    int height() const override { return mon_.h; }

    const uint8_t* grab(std::string*) override {
        frame_.resize(static_cast<size_t>(mon_.w) * mon_.h * 4);
        int shift = (tick_++ * 8) & 0xFF;
        for (int y = 0; y < mon_.h; ++y) {
            uint8_t* row = frame_.data() + static_cast<size_t>(y) * mon_.w * 4;
            uint8_t g = static_cast<uint8_t>((y + shift) & 0xFF);
            for (int x = 0; x < mon_.w; ++x) {
                row[x * 4 + 0] = static_cast<uint8_t>((x + shift) & 0xFF);
                row[x * 4 + 1] = g;
                row[x * 4 + 2] = 0x50;
                row[x * 4 + 3] = 0xFF;
            }
        }
        return frame_.data();
    }

private:
    std::vector<uint8_t> frame_;
    MonitorInfo mon_;
    int tick_ = 0;
};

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

// DrawIconEx composites both color and XOR/AND monochrome cursors onto the frame.
class CursorCompositor {
public:
    explicit CursorCompositor(double scale) : scale_(scale) {}

    ~CursorCompositor() {
        if (mem_dc_) DeleteDC(mem_dc_);
        if (dib_) DeleteObject(dib_);
    }

    // DXGI timeouts reuse the previous desktop. Undo just the old cursor,
    // including the pixels under XOR cursors, before drawing at a new position.
    void restore(uint8_t* frame, int stride_px) {
        if (saved_.empty()) return;
        for (int y = 0; y < saved_height_; ++y) {
            std::memcpy(frame + saved_offset_ + static_cast<size_t>(y) * stride_px * 4,
                        saved_.data() + y * saved_pitch_, saved_pitch_);
        }
        saved_.clear();
    }

    void overlay(uint8_t* frame_bgra, int fw, int fh, int mon_x, int mon_y) {
        saved_.clear();
        CURSORINFO ci{};
        ci.cbSize = sizeof(ci);
        if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING) || !ci.hCursor) return;

        ICONINFO ii{};
        if (!GetIconInfo(ci.hCursor, &ii)) return;
        BITMAP bitmap{};
        bool color = ii.hbmColor != nullptr;
        GetObjectW(color ? ii.hbmColor : ii.hbmMask, sizeof(bitmap), &bitmap);
        if (ii.hbmMask) DeleteObject(ii.hbmMask);
        if (ii.hbmColor) DeleteObject(ii.hbmColor);
        // A monochrome cursor stores the AND and XOR masks stacked vertically.
        int native_width = bitmap.bmWidth;
        int native_height = color ? bitmap.bmHeight : bitmap.bmHeight / 2;
        if (native_width <= 0 || native_height <= 0) return;
        int width = static_cast<int>(std::lround(native_width * scale_));
        int height = static_cast<int>(std::lround(native_height * scale_));
        int draw_x = ci.ptScreenPos.x - mon_x - MulDiv(ii.xHotspot, width, native_width);
        int draw_y = ci.ptScreenPos.y - mon_y - MulDiv(ii.yHotspot, height, native_height);

        int x0 = std::max(0, draw_x);
        int y0 = std::max(0, draw_y);
        int x1 = std::min(fw, draw_x + width);
        int y1 = std::min(fh, draw_y + height);
        if (x0 >= x1 || y0 >= y1) return;
        if (!ensure_scratch(x1 - x0, y1 - y0)) return;

        saved_pitch_ = static_cast<size_t>(x1 - x0) * 4;
        saved_offset_ = (static_cast<size_t>(y0) * fw + x0) * 4;
        saved_height_ = y1 - y0;
        saved_.resize(saved_pitch_ * saved_height_);
        for (int y = y0; y < y1; ++y) {
            std::memcpy(bits_ + static_cast<size_t>(y - y0) * scratch_width_ * 4,
                        frame_bgra + (static_cast<size_t>(y) * fw + x0) * 4,
                        static_cast<size_t>(x1 - x0) * 4);
        }

        if (!DrawIconEx(mem_dc_, draw_x - x0, draw_y - y0, ci.hCursor, width, height, 0, nullptr, DI_NORMAL)) {
            saved_.clear();
            return;
        }
        GdiFlush();

        for (int y = y0; y < y1; ++y) {
            uint8_t* dst = frame_bgra + (static_cast<size_t>(y) * fw + x0) * 4;
            const uint8_t* src = bits_ + static_cast<size_t>(y - y0) * scratch_width_ * 4;
            int count = x1 - x0;
            std::memcpy(saved_.data() + (y - y0) * saved_pitch_, dst, saved_pitch_);
            std::memcpy(dst, src, saved_pitch_);
            for (int i = 0; i < count; ++i) {
                dst[i * 4 + 3] = 0xFF;
            }
        }
    }

private:
    bool ensure_scratch(int width, int height) {
        if (width <= scratch_width_ && height <= scratch_height_) return true;
        if (!mem_dc_) return false;
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = std::max(width, scratch_width_);
        bmi.bmiHeader.biHeight = -std::max(height, scratch_height_);
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP dib = CreateDIBSection(mem_dc_, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib) return false;
        if (!SelectObject(mem_dc_, dib)) {
            DeleteObject(dib);
            return false;
        }
        if (dib_) DeleteObject(dib_);
        dib_ = dib;
        bits_ = static_cast<uint8_t*>(bits);
        scratch_width_ = bmi.bmiHeader.biWidth;
        scratch_height_ = -bmi.bmiHeader.biHeight;
        return true;
    }

    std::vector<uint8_t> saved_;
    size_t saved_offset_ = 0;
    size_t saved_pitch_ = 0;
    int saved_height_ = 0;
    double scale_;
    HDC mem_dc_ = CreateCompatibleDC(nullptr);
    HBITMAP dib_ = nullptr;
    int scratch_width_ = 0;
    int scratch_height_ = 0;
    uint8_t* bits_ = nullptr;
};

class DesktopCapturer : public IFrameCapturer {
public:
    DesktopCapturer(const MonitorInfo& mon, double cursor_scale) : mon_(mon), cursor_(cursor_scale) {}

    int width() const override { return mon_.w; }
    int height() const override { return mon_.h; }

    const uint8_t* grab(std::string* err) final {
        uint8_t* frame = grab_desktop(err);
        if (frame) cursor_.overlay(frame, mon_.w, mon_.h, mon_.x, mon_.y);
        return frame;
    }

protected:
    virtual uint8_t* grab_desktop(std::string* err) = 0;
    MonitorInfo mon_;
    CursorCompositor cursor_;
};

class GdiCapturer final : public DesktopCapturer {
public:
    using DesktopCapturer::DesktopCapturer;

    ~GdiCapturer() override {
        cleanup();
    }

    bool init(std::string* err) {
        HDC screen_dc = GetDC(nullptr);
        if (!screen_dc) {
            if (err) *err = "无法获取系统桌面 GDI DC。";
            return false;
        }
        mem_dc_ = CreateCompatibleDC(screen_dc);
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = mon_.w;
        bmi.bmiHeader.biHeight = -mon_.h; // top-down BGRA
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        dib_ = CreateDIBSection(screen_dc, &bmi, DIB_RGB_COLORS, reinterpret_cast<void**>(&bits_), nullptr, 0);
        ReleaseDC(nullptr, screen_dc);

        if (!mem_dc_ || !dib_ || !bits_) {
            cleanup();
            if (err) *err = "无法创建 GDI 采集缓冲位图。";
            return false;
        }
        old_obj_ = SelectObject(mem_dc_, dib_);
        return true;
    }

    void set_fallback_reason(std::string r) { fallback_reason_ = std::move(r); }

    std::string backend_name() const override { return "GDI"; }

    uint8_t* grab_desktop(std::string* err) override {
        HDC screen_dc = GetDC(nullptr);
        bool created_dc = false;
        if (!screen_dc) {
            screen_dc = CreateDCW(L"DISPLAY", nullptr, nullptr, nullptr);
            created_dc = (screen_dc != nullptr);
        }
        if (!screen_dc) {
            if (err) *err = "桌面 GDI DC 不可用 (err=" + std::to_string(GetLastError()) + ")。";
            return nullptr;
        }
        BOOL ok = BitBlt(mem_dc_, 0, 0, mon_.w, mon_.h, screen_dc, mon_.x, mon_.y, SRCCOPY | CAPTUREBLT);
        if (!ok) {
            ok = BitBlt(mem_dc_, 0, 0, mon_.w, mon_.h, screen_dc, mon_.x, mon_.y, SRCCOPY);
        }
        if (!ok && !created_dc) {
            ReleaseDC(nullptr, screen_dc);
            screen_dc = CreateDCW(L"DISPLAY", nullptr, nullptr, nullptr);
            created_dc = (screen_dc != nullptr);
            if (screen_dc) {
                ok = BitBlt(mem_dc_, 0, 0, mon_.w, mon_.h, screen_dc, mon_.x, mon_.y, SRCCOPY);
            }
        }
        DWORD last_err = ok ? 0 : GetLastError();
        if (screen_dc) {
            if (created_dc) DeleteDC(screen_dc);
            else ReleaseDC(nullptr, screen_dc);
        }
        if (!ok) {
            wchar_t desk_name[128] = {};
            DWORD dlen = 0;
            HDESK hdesk = GetThreadDesktop(GetCurrentThreadId());
            if (hdesk) GetUserObjectInformationW(hdesk, UOI_NAME, desk_name, sizeof(desk_name), &dlen);
            if (err) {
                *err = "GDI BitBlt 桌面采集失败 (WinError=" + std::to_string(last_err) +
                       ", desktop=" + wide_to_utf8(desk_name) +
                       (fallback_reason_.empty() ? "" : (", dxgi=" + fallback_reason_)) + ")。";
            }
            return nullptr;
        }

        GdiFlush();
        return bits_;
    }

private:
    void cleanup() {
        if (mem_dc_) {
            if (old_obj_) SelectObject(mem_dc_, old_obj_);
            DeleteDC(mem_dc_);
            mem_dc_ = nullptr;
        }
        if (dib_) {
            DeleteObject(dib_);
            dib_ = nullptr;
        }
        bits_ = nullptr;
    }

    HDC mem_dc_ = nullptr;
    HBITMAP dib_ = nullptr;
    HGDIOBJ old_obj_ = nullptr;
    uint8_t* bits_ = nullptr;
    std::string fallback_reason_;
};

class DxgiCapturer final : public DesktopCapturer {
public:
    using DesktopCapturer::DesktopCapturer;

    ~DxgiCapturer() override {
        if (!worker_.joinable()) return;
        {
            std::lock_guard lock(mu_);
            stop_ = true;
        }
        cv_.notify_one();
        worker_.join();
    }

    bool init(std::string* err, bool prefetch) {
        if (!recreate_duplication(err)) return false;
        // Seed once even for a static desktop; never duplicate the full BGRA
        // buffer just to keep an unmodified copy for cursor updates.
        if (!grab_internal(120, cached_desktop_)) {
            GdiCapturer seed(mon_, 1.0);
            const auto* frame = seed.init(nullptr) ? seed.grab_desktop(nullptr) : nullptr;
            if (!frame) {
                if (err) *err = "DXGI 和 GDI 均未取得首帧。";
                return false;
            }
            cached_desktop_.assign(frame, frame + static_cast<size_t>(mon_.w) * mon_.h * 4);
        }
        if (prefetch) {
            next_desktop_.resize(cached_desktop_.size());
            worker_ = std::thread([this] { prefetch_loop(); });
        }
        return true;
    }

    std::string backend_name() const override { return "DXGI"; }
    ReadbackTiming readback_timing() const override { return current_timing_; }

    uint8_t* grab_desktop(std::string* err) override {
        if (worker_.joinable()) {
            current_timing_ = {};
            std::unique_lock lock(mu_);
            if (unavailable_) {
                if (err) *err = "DXGI 桌面复制暂时不可用。";
                return nullptr;
            }
            if (ready_) {
                cached_desktop_.swap(next_desktop_);
                current_timing_ = next_timing_;
                ready_ = false;
                lock.unlock();
                cv_.notify_one();
            } else {
                lock.unlock();
                cursor_.restore(cached_desktop_.data(), mon_.w);
            }
            return cached_desktop_.data();
        }
        if (!dupl_ && !recreate_duplication(err)) return nullptr;
        if (!grab_internal(0, cached_desktop_)) {
            if (!dupl_ || cached_desktop_.empty()) {
                if (err) *err = "DXGI 尚未捕获有效桌面帧。";
                return nullptr;
            }
            cursor_.restore(cached_desktop_.data(), mon_.w);
        }
        return cached_desktop_.data();
    }

private:
    // Only this worker touches DXGI once started. The session keeps the front
    // buffer through cursor composition and encoding. Never queue a second copy.
    void prefetch_loop() {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        std::unique_lock lock(mu_);
        while (!stop_) {
            lock.unlock();
            const bool copied = (dupl_ || recreate_duplication(nullptr)) &&
                                grab_internal(8, next_desktop_, &next_timing_);
            lock.lock();
            unavailable_ = !dupl_;
            if (copied) {
                ready_ = true;
                cv_.wait(lock, [this] { return stop_ || !ready_; });
            } else if (unavailable_) {
                cv_.wait_for(lock, std::chrono::milliseconds(15), [this] { return stop_; });
            }
        }
        lock.unlock();
        if (SUCCEEDED(com)) CoUninitialize();
    }

    bool recreate_duplication(std::string* err) {
        staging_.reset();
        dupl_.reset();
        ctx_.reset();
        dev_.reset();

        ComPtr<IDXGIFactory1> factory;
        HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(factory.put()));
        if (FAILED(hr)) {
            if (err) *err = "CreateDXGIFactory1 失败。";
            return false;
        }

        std::wstring target_w = utf8_to_wide(mon_.name);
        ComPtr<IDXGIAdapter1> found_adapter;
        ComPtr<IDXGIOutput1> found_output1;
        DXGI_OUTPUT_DESC out_desc{};

        for (UINT ai = 0; ; ++ai) {
            ComPtr<IDXGIAdapter1> adapter;
            if (factory->EnumAdapters1(ai, adapter.put()) == DXGI_ERROR_NOT_FOUND) break;
            for (UINT oi = 0; ; ++oi) {
                ComPtr<IDXGIOutput> output;
                if (adapter->EnumOutputs(oi, output.put()) == DXGI_ERROR_NOT_FOUND) break;
                DXGI_OUTPUT_DESC desc{};
                if (FAILED(output->GetDesc(&desc))) continue;
                if (_wcsicmp(desc.DeviceName, target_w.c_str()) == 0) {
                    ComPtr<IDXGIOutput1> out1;
                    if (SUCCEEDED(output->QueryInterface(__uuidof(IDXGIOutput1), reinterpret_cast<void**>(out1.put())))) {
                        found_adapter = std::move(adapter);
                        found_output1 = std::move(out1);
                        out_desc = desc;
                    }
                    break;
                }
            }
            if (found_output1) break;
        }

        if (!found_output1 || !found_adapter) {
            if (err) *err = "未找到显示器对应的 DXGI 输出: " + mon_.name;
            return false;
        }

        D3D_FEATURE_LEVEL fls[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1};
        D3D_FEATURE_LEVEL fl_out{};
        hr = D3D11CreateDevice(found_adapter.ptr, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                               D3D11_CREATE_DEVICE_BGRA_SUPPORT, fls, 3, D3D11_SDK_VERSION,
                               dev_.put(), &fl_out, ctx_.put());
        if (FAILED(hr)) {
            if (err) *err = "D3D11CreateDevice 失败。";
            return false;
        }

        // Prefer IDXGIOutput5::DuplicateOutput1 first: supports hybrid iGPU+dGPU (Intel + NVIDIA Optimus) laptops!
        auto try_dup = [&](ID3D11Device* d) -> HRESULT {
            HRESULT r = E_NOINTERFACE;
            ComPtr<IDXGIOutput5> out5;
            if (SUCCEEDED(found_output1->QueryInterface(__uuidof(IDXGIOutput5), reinterpret_cast<void**>(out5.put()))) && out5) {
                const DXGI_FORMAT fmts[] = {DXGI_FORMAT_B8G8R8A8_UNORM};
                r = out5->DuplicateOutput1(d, 0, 1, fmts, dupl_.put());
            }
            if (FAILED(r) || !dupl_) {
                r = found_output1->DuplicateOutput(d, dupl_.put());
            }
            return r;
        };

        hr = try_dup(dev_.ptr);
        if (hr == DXGI_ERROR_UNSUPPORTED) {
            // Optimus dGPU-forced fallback: create default hardware D3D11 device and retry DuplicateOutput1
            ComPtr<ID3D11Device> hw_dev;
            ComPtr<ID3D11DeviceContext> hw_ctx;
            if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                            D3D11_CREATE_DEVICE_BGRA_SUPPORT, fls, 3, D3D11_SDK_VERSION,
                                            hw_dev.put(), &fl_out, hw_ctx.put()))) {
                HRESULT hr2 = try_dup(hw_dev.ptr);
                if (SUCCEEDED(hr2) && dupl_) {
                    dev_ = std::move(hw_dev);
                    ctx_ = std::move(hw_ctx);
                    hr = hr2;
                }
            }
        }
        if (FAILED(hr)) {
            char hex[32];
            std::snprintf(hex, sizeof(hex), "0x%08lX", static_cast<unsigned long>(hr));
            if (err) *err = std::string("DXGI DuplicateOutput 不可用 (hr=") + hex + ")。";
            return false;
        }

        DXGI_OUTDUPL_DESC ddesc{};
        dupl_->GetDesc(&ddesc);
        if (static_cast<int>(ddesc.ModeDesc.Width) != mon_.w ||
            static_cast<int>(ddesc.ModeDesc.Height) != mon_.h ||
            ddesc.Rotation != DXGI_MODE_ROTATION_IDENTITY) {
            // Rotated or mismatched surface dimensions: let GDI fallback handle cleanly with exact desktop coordinates
            dupl_.reset();
            if (err) *err = "显示器旋转或缓冲尺寸非标准，回退 GDI。";
            return false;
        }

        D3D11_TEXTURE2D_DESC td{};
        td.Width = static_cast<UINT>(mon_.w);
        td.Height = static_cast<UINT>(mon_.h);
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        hr = dev_->CreateTexture2D(&td, nullptr, staging_.put());
        if (FAILED(hr)) {
            dupl_.reset();
            if (err) *err = "创建 D3D11 Staging Texture 失败。";
            return false;
        }
        return true;
    }

    bool grab_internal(UINT timeout_ms, std::vector<uint8_t>& desktop, ReadbackTiming* timing = nullptr) {
        if (!dupl_) return false;
        DXGI_OUTDUPL_FRAME_INFO fi{};
        ComPtr<IDXGIResource> res;
        HRESULT hr = dupl_->AcquireNextFrame(timeout_ms, &fi, res.put());
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            return false;
        }
        if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
            dupl_.reset();
            std::string dummy;
            recreate_duplication(&dummy);
            return false;
        }
        if (FAILED(hr) || !res) {
            // Do not spin on a failed duplication in the background.
            if (SUCCEEDED(hr)) dupl_->ReleaseFrame();
            dupl_.reset();
            return false;
        }

        // Pointer-only notifications have no new desktop bitmap. The cursor
        // compositor still runs, but the GPU need not read back another frame.
        if (fi.LastPresentTime.QuadPart == 0 && !desktop.empty()) {
            dupl_->ReleaseFrame();
            return false;
        }
        using namespace std::chrono;
        const auto start = steady_clock::now();
        if (timing) timing->captured_epoch_ms = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
        bool copied = false;
        ComPtr<ID3D11Texture2D> tex;
        if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(tex.put())))) {
            D3D11_TEXTURE2D_DESC src_desc{};
            tex->GetDesc(&src_desc);
            if (src_desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM &&
                static_cast<int>(src_desc.Width) == mon_.w &&
                static_cast<int>(src_desc.Height) == mon_.h) {
                ctx_->CopyResource(staging_.ptr, tex.ptr);
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (SUCCEEDED(ctx_->Map(staging_.ptr, 0, D3D11_MAP_READ, 0, &mapped))) {
                    const size_t row_bytes = static_cast<size_t>(mon_.w) * 4;
                    desktop.resize(row_bytes * mon_.h);
                    const auto* src_ptr = static_cast<const uint8_t*>(mapped.pData);
                    if (mapped.RowPitch == row_bytes) {
                        std::memcpy(desktop.data(), src_ptr, row_bytes * mon_.h);
                    } else {
                        for (int y = 0; y < mon_.h; ++y) {
                            std::memcpy(desktop.data() + y * row_bytes,
                                        src_ptr + y * mapped.RowPitch,
                                        row_bytes);
                        }
                    }
                    ctx_->Unmap(staging_.ptr, 0);
                    copied = true;
                }
            }
        }
        dupl_->ReleaseFrame();
        if (!copied && timing) dupl_.reset();
        if (timing) timing->copy_ms = duration<double, std::milli>(steady_clock::now() - start).count();
        return copied;
    }

    ComPtr<ID3D11Device> dev_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<IDXGIOutputDuplication> dupl_;
    ComPtr<ID3D11Texture2D> staging_;
    std::vector<uint8_t> cached_desktop_;
    std::vector<uint8_t> next_desktop_;
    ReadbackTiming current_timing_, next_timing_;
    std::mutex mu_;
    std::condition_variable cv_;
    bool ready_ = false;
    bool unavailable_ = false;
    bool stop_ = false;
    std::thread worker_;
};

BOOL CALLBACK enum_mon_proc(HMONITOR hmon, HDC, LPRECT, LPARAM lparam) {
    auto* list = reinterpret_cast<std::vector<MonitorInfo>*>(lparam);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hmon, &mi)) return TRUE;

    MonitorInfo info;
    info.name = wide_to_utf8(mi.szDevice);
    info.x = mi.rcMonitor.left;
    info.y = mi.rcMonitor.top;
    info.w = mi.rcMonitor.right - mi.rcMonitor.left;
    info.h = mi.rcMonitor.bottom - mi.rcMonitor.top;
    info.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;

    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsExW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm, 0)) {
        if (dm.dmDisplayFrequency > 1) info.refresh_hz = static_cast<int>(dm.dmDisplayFrequency);
        if (dm.dmPelsWidth > 0 && dm.dmPelsHeight > 0) {
            info.x = dm.dmPosition.x;
            info.y = dm.dmPosition.y;
            info.w = static_cast<int>(dm.dmPelsWidth);
            info.h = static_cast<int>(dm.dmPelsHeight);
        }
    }

    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    if (EnumDisplayDevicesW(nullptr, 0, &dd, 0)) {
        for (DWORD idx = 0; idx < 64; ++idx) {
            DISPLAY_DEVICEW ad{};
            ad.cb = sizeof(ad);
            if (!EnumDisplayDevicesW(nullptr, idx, &ad, 0)) break;
            if (_wcsicmp(ad.DeviceName, mi.szDevice) == 0) {
                info.friendly_name = wide_to_utf8(ad.DeviceString);
                std::string dev_id_up = to_upper(wide_to_utf8(ad.DeviceID));
                if (info.friendly_name == "Virtual Display Driver" || dev_id_up.find("MTTVDD") != std::string::npos) {
                    info.is_virtual = true;
                }
                break;
            }
        }
    }
    if (info.friendly_name.empty()) info.friendly_name = info.name;

    if (info.w > 0 && info.h > 0) {
        list->push_back(std::move(info));
    }
    return TRUE;
}

} // namespace

void enable_per_monitor_dpi() {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        using SetDpiCtxFn = BOOL(WINAPI*)(HANDLE);
        auto fn = reinterpret_cast<SetDpiCtxFn>(
            reinterpret_cast<void*>(GetProcAddress(user32, "SetProcessDpiAwarenessContext")));
        if (fn && fn(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4)))) { // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
            return;
        }
    }
    SetProcessDPIAware();
}

std::vector<MonitorInfo> enumerate_monitors() {
    enable_per_monitor_dpi();
    std::vector<MonitorInfo> list;
    EnumDisplayMonitors(nullptr, nullptr, enum_mon_proc, reinterpret_cast<LPARAM>(&list));
    std::sort(list.begin(), list.end(), [](const MonitorInfo& a, const MonitorInfo& b) {
        if (a.primary != b.primary) return a.primary > b.primary;
        return a.name < b.name;
    });
    return list;
}

bool choose_monitor(const std::string& display_mode,
                    const std::string& requested_name,
                    MonitorInfo& out_mon,
                    std::string* err) {
    auto mons = enumerate_monitors();
    if (mons.empty()) {
        if (err) *err = "未检测到任何活动的 Windows 显示器。";
        return false;
    }

    if (display_mode == "mirror") {
        for (const auto& m : mons) {
            if (m.primary) {
                out_mon = m;
                return true;
            }
        }
        out_mon = mons.front();
        return true;
    }

    if (!requested_name.empty() && requested_name != "auto") {
        for (const auto& m : mons) {
            if (_stricmp(m.name.c_str(), requested_name.c_str()) == 0) {
                out_mon = m;
                return true;
            }
        }
        if (err) *err = "找不到指定的显示器: " + requested_name;
        return false;
    }

    for (const auto& m : mons) {
        if (!m.primary) {
            out_mon = m;
            return true;
        }
    }
    if (err) *err = "当前没有可用的扩展副屏。";
    return false;
}

int query_refresh_rate(const std::string& monitor_name) {
    std::wstring wname = utf8_to_wide(monitor_name);
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsExW(wname.c_str(), ENUM_CURRENT_SETTINGS, &dm, 0) && dm.dmDisplayFrequency > 1) {
        return static_cast<int>(dm.dmDisplayFrequency);
    }
    return 60;
}

void set_selftest_synthetic_fallback(bool enabled) {
    g_selftest_synthetic_fallback = enabled;
}

std::unique_ptr<IFrameCapturer> create_capturer(const MonitorInfo& mon, std::string* err, double cursor_scale, bool prefetch) {
    std::string dxgi_err;
    {
        auto dxgi = std::make_unique<DxgiCapturer>(mon, cursor_scale);
        if (dxgi->init(&dxgi_err, prefetch)) {
            return dxgi;
        }
    }
    auto gdi = std::make_unique<GdiCapturer>(mon, cursor_scale);
    gdi->set_fallback_reason(dxgi_err);
    if (gdi->init(err)) {
        // Probe one real grab during creation so headless/isolated desktops fail fast instead of mid-loop
        if (gdi->grab(err)) {
            return gdi;
        }
    }
    if (g_selftest_synthetic_fallback) {
        return std::make_unique<SyntheticPatternCapturer>(mon);
    }
    return nullptr;
}

} // namespace pb::capture
