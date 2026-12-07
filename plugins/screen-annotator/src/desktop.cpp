#include "desktop.h"

#include <d3d11.h>
#include <dwmapi.h>
#include <gdiplus.h>
#include <wincodec.h>
#include <wincrypt.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cwctype>
#include <stdexcept>
#include <thread>

namespace {
using namespace winrt;
using namespace winrt::Windows::Graphics::Capture;
using namespace winrt::Windows::Graphics::DirectX;
using namespace winrt::Windows::Graphics::DirectX::Direct3D11;
using ::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess;
constexpr UINT_PTR settle_timer = 1;

RECT bounds_of(HWND window) {
    RECT bounds{};
    DWORD cloaked = 0;
    if (!IsWindowVisible(window) || IsIconic(window) ||
        (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) ||
        FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds))) ||
        IsRectEmpty(&bounds)) {
        throw std::runtime_error("The target window is unavailable. Restore it and inspect again.");
    }
    return bounds;
}

void check_capture_size(int width, int height) {
    if (width <= 0 || height <= 0 || width * static_cast<long long>(height) > 40000000) {
        throw std::runtime_error("The target window has unsupported capture dimensions.");
    }
}

bool same_window(const TargetWindow& target) {
    DWORD process = 0;
    return GetWindowThreadProcessId(target.handle, &process) && process == target.process;
}

bool appears_above(HWND window, HWND target) {
    for (HWND above = GetWindow(target, GW_HWNDPREV); above; above = GetWindow(above, GW_HWNDPREV)) {
        if (above == window) return true;
    }
    return false;
}

std::wstring lowercase(std::wstring text) {
    if (!text.empty()) CharLowerBuffW(text.data(), static_cast<DWORD>(text.size()));
    return text;
}

std::wstring process_name(DWORD id) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
    if (!process) return {};
    std::wstring path(32768, L'\0');
    DWORD size = static_cast<DWORD>(path.size());
    const bool ok = QueryFullProcessImageNameW(process, 0, path.data(), &size);
    CloseHandle(process);
    if (!ok) return {};
    path.resize(size);
    path.erase(0, path.find_last_of(L"\\/") + 1);
    if (path.size() > 4 && lowercase(path.substr(path.size() - 4)) == L".exe") {
        path.resize(path.size() - 4);
    }
    return path;
}

struct WindowSearch {
    std::wstring query;
    int best_score = 0;
    std::vector<TargetWindow> matches;
};

BOOL CALLBACK collect_window(HWND window, LPARAM parameter) {
    auto& search = *reinterpret_cast<WindowSearch*>(parameter);
    DWORD process = 0;
    DWORD cloaked = 0;
    if (!IsWindowVisible(window) || !GetWindowThreadProcessId(window, &process) ||
        process == GetCurrentProcessId() || (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) ||
        (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)) {
        return TRUE;
    }

    wchar_t name[512]{};
    if (!GetWindowTextW(window, name, static_cast<int>(std::size(name)))) return TRUE;
    const auto title = lowercase(name);
    const auto app = process_name(process);
    const auto app_key = lowercase(app);
    int score = 0;
    if (title == search.query) score = 4;
    else if (app_key == search.query) score = 3;
    else if (title.find(search.query) != std::wstring::npos) score = 2;
    else if (app_key.find(search.query) != std::wstring::npos) score = 1;
    if (!score || score < search.best_score) return TRUE;
    if (score > search.best_score) {
        search.best_score = score;
        search.matches.clear();
    }
    search.matches.push_back({window, process, name, app});
    return TRUE;
}

std::string encode_png(BYTE* pixels, UINT stride, int width, int height, int& output_width, int& output_height) {
    com_ptr<IWICImagingFactory> factory;
    check_hresult(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(factory.put())));
    com_ptr<IWICBitmap> bitmap;
    check_hresult(factory->CreateBitmapFromMemory(
        width, height, GUID_WICPixelFormat32bppBGR, stride, stride * height, pixels, bitmap.put()));

    const double scale = std::min(1.0, 1600.0 / std::max(width, height));
    output_width = std::max(1, static_cast<int>(std::lround(width * scale)));
    output_height = std::max(1, static_cast<int>(std::lround(height * scale)));
    com_ptr<IWICBitmapSource> source = bitmap.as<IWICBitmapSource>();
    if (output_width != width || output_height != height) {
        com_ptr<IWICBitmapScaler> scaler;
        check_hresult(factory->CreateBitmapScaler(scaler.put()));
        check_hresult(scaler->Initialize(bitmap.get(), output_width, output_height, WICBitmapInterpolationModeFant));
        source = scaler.as<IWICBitmapSource>();
    }

    com_ptr<IStream> stream;
    check_hresult(CreateStreamOnHGlobal(nullptr, TRUE, stream.put()));
    com_ptr<IWICBitmapEncoder> encoder;
    check_hresult(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put()));
    check_hresult(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache));
    com_ptr<IWICBitmapFrameEncode> frame;
    check_hresult(encoder->CreateNewFrame(frame.put(), nullptr));
    check_hresult(frame->Initialize(nullptr));
    check_hresult(frame->SetSize(output_width, output_height));
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    check_hresult(frame->SetPixelFormat(&format));
    check_hresult(frame->WriteSource(source.get(), nullptr));
    check_hresult(frame->Commit());
    check_hresult(encoder->Commit());

    STATSTG stat{};
    check_hresult(stream->Stat(&stat, STATFLAG_NONAME));
    if (stat.cbSize.QuadPart > 16 * 1024 * 1024) throw std::runtime_error("The capture is too large.");
    std::vector<BYTE> png(static_cast<size_t>(stat.cbSize.QuadPart));
    check_hresult(stream->Seek({}, STREAM_SEEK_SET, nullptr));
    ULONG count = 0;
    check_hresult(stream->Read(png.data(), static_cast<ULONG>(png.size()), &count));
    if (count != png.size()) throw std::runtime_error("The PNG capture was incomplete.");
    DWORD length = 0;
    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    check_bool(CryptBinaryToStringA(png.data(), count, flags, nullptr, &length));
    std::string output(length, '\0');
    check_bool(CryptBinaryToStringA(png.data(), count, flags, output.data(), &length));
    output.resize(length);
    return output;
}

struct DrawingSurface {
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bitmap = nullptr;
    HGDIOBJ previous = nullptr;
    ~DrawingSurface() {
        if (previous) SelectObject(dc, previous);
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
    }
};

BYTE* create_surface(DrawingSurface& surface, int width, int height) {
    if (!surface.dc || width <= 0 || height <= 0 || width > 16384 || height > 16384) {
        throw std::runtime_error("The window has unsupported dimensions.");
    }
    BITMAPINFO information{};
    information.bmiHeader = {sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB};
    void* pixels = nullptr;
    surface.bitmap = CreateDIBSection(surface.dc, &information, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!surface.bitmap || !pixels) throw std::runtime_error("Could not allocate a drawing surface.");
    surface.previous = SelectObject(surface.dc, surface.bitmap);
    return static_cast<BYTE*>(pixels);
}

void capture_print_window(Snapshot& snapshot) {
    RECT full{};
    check_bool(GetWindowRect(snapshot.target.handle, &full));
    const int width = full.right - full.left;
    const int height = full.bottom - full.top;
    check_capture_size(width, height);
    const int crop_x = snapshot.bounds.left - full.left;
    const int crop_y = snapshot.bounds.top - full.top;
    const int crop_width = snapshot.bounds.right - snapshot.bounds.left;
    const int crop_height = snapshot.bounds.bottom - snapshot.bounds.top;
    if (crop_x < 0 || crop_y < 0 || crop_x + crop_width > width || crop_y + crop_height > height) {
        throw std::runtime_error("The target window's image could not be aligned with its visible bounds.");
    }

    DrawingSurface full_surface;
    create_surface(full_surface, width, height);
    if (!PrintWindow(snapshot.target.handle, full_surface.dc, PW_RENDERFULLCONTENT)) {
        throw std::runtime_error("The target application did not provide a capture.");
    }
    DrawingSurface cropped;
    auto* pixels = create_surface(cropped, crop_width, crop_height);
    check_bool(BitBlt(cropped.dc, 0, 0, crop_width, crop_height, full_surface.dc, crop_x, crop_y, SRCCOPY));
    GdiFlush();
    const auto* rgb = reinterpret_cast<const DWORD*>(pixels);
    if (std::none_of(rgb, rgb + static_cast<size_t>(crop_width) * crop_height,
                     [](DWORD pixel) { return (pixel & 0x00ffffff) != 0; })) {
        throw std::runtime_error("The target application returned an empty capture.");
    }
    snapshot.png = encode_png(pixels, crop_width * 4, crop_width, crop_height, snapshot.width, snapshot.height);
}

POINT render(HWND window, const RECT& available, const RECT& box, const std::wstring& comment, UINT dpi) {
    using namespace Gdiplus;
    const int pad = std::max(4, MulDiv(6, dpi, 96));
    const int label_height = MulDiv(28, dpi, 96);
    const int label_max = std::min<LONG>(MulDiv(420, dpi, 96), available.right - available.left);
    Font font(L"Malgun Gothic", static_cast<REAL>(MulDiv(13, dpi, 96)), FontStyleBold, UnitPixel);
    StringFormat format;
    format.SetLineAlignment(StringAlignmentCenter);
    format.SetTrimming(StringTrimmingEllipsisCharacter);
    format.SetFormatFlags(StringFormatFlagsNoWrap);
    RectF measured{};
    Bitmap measuring_bitmap(1, 1, PixelFormat32bppPARGB);
    Graphics measuring(&measuring_bitmap);
    measuring.MeasureString(comment.c_str(), static_cast<INT>(comment.size()), &font,
                            RectF(0, 0, static_cast<REAL>(label_max), static_cast<REAL>(label_height)),
                            &format, &measured);
    const int label_width = std::min(label_max, static_cast<int>(std::ceil(measured.Width)) + 2 * pad);
    const LONG label_x = std::clamp(box.left, available.left, available.right - label_width);
    const LONG label_y = box.bottom + pad + label_height <= available.bottom
        ? box.bottom + pad
        : std::max(available.top, box.top - pad - label_height);
    const LONG left = std::max(available.left, std::min(box.left - pad, label_x));
    const LONG top = std::max(available.top, std::min(box.top - pad, label_y));
    const LONG right = std::min(available.right, std::max(box.right + pad, label_x + label_width));
    const LONG bottom = std::min(available.bottom, std::max(box.bottom + pad, label_y + label_height));
    const int width = right - left;
    const int height = bottom - top;

    DrawingSurface surface;
    auto* pixels = create_surface(surface, width, height);
    Bitmap image(width, height, width * 4, PixelFormat32bppPARGB, pixels);
    Graphics graphics(&image);
    graphics.Clear(Color(0, 0, 0, 0));
    graphics.SetSmoothingMode(SmoothingModeAntiAlias);
    graphics.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    const Rect ellipse(box.left - left, box.top - top, box.right - box.left, box.bottom - box.top);
    Pen outline(Color(224, 24, 18, 35), static_cast<REAL>(MulDiv(5, dpi, 96)));
    Pen highlight(Color(255, 255, 211, 92), static_cast<REAL>(MulDiv(3, dpi, 96)));
    graphics.DrawEllipse(&outline, ellipse);
    graphics.DrawEllipse(&highlight, ellipse);
    if (!comment.empty()) {
        SolidBrush background(Color(248, 34, 25, 47));
        SolidBrush text(Color(255, 255, 255, 255));
        graphics.FillRectangle(&background, Rect(label_x - left, label_y - top, label_width, label_height));
        graphics.DrawString(comment.c_str(), static_cast<INT>(comment.size()), &font,
                           RectF(static_cast<REAL>(label_x - left + pad), static_cast<REAL>(label_y - top),
                                 static_cast<REAL>(std::max(0, label_width - 2 * pad)), static_cast<REAL>(label_height)),
                           &format, &text);
    }
    graphics.Flush(FlushIntentionSync);
    POINT position{left, top};
    SIZE size{width, height};
    POINT origin{};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    check_bool(UpdateLayeredWindow(window, nullptr, &position, &size, surface.dc, &origin, 0, &blend, ULW_ALPHA));
    return position;
}

void capture_graphics_window(Snapshot& snapshot) {
    const auto factory = get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    GraphicsCaptureItem item{nullptr};
    check_hresult(factory->CreateForWindow(snapshot.target.handle, guid_of<GraphicsCaptureItem>(), put_abi(item)));
    const auto size = item.Size();
    check_capture_size(size.Width, size.Height);

    com_ptr<ID3D11Device> device;
    com_ptr<ID3D11DeviceContext> context;
    auto create_device = [&](D3D_DRIVER_TYPE type) {
        return D3D11CreateDevice(nullptr, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                 D3D11_SDK_VERSION, device.put(), nullptr, context.put());
    };
    if (FAILED(create_device(D3D_DRIVER_TYPE_HARDWARE))) {
        device = nullptr;
        context = nullptr;
        check_hresult(create_device(D3D_DRIVER_TYPE_WARP));
    }
    com_ptr<IInspectable> inspectable;
    check_hresult(CreateDirect3D11DeviceFromDXGIDevice(device.as<IDXGIDevice>().get(), inspectable.put()));
    auto pool = Direct3D11CaptureFramePool::CreateFreeThreaded(inspectable.as<IDirect3DDevice>(),
        DirectXPixelFormat::B8G8R8A8UIntNormalized, 1, size);
    auto session = pool.CreateCaptureSession(item);
    session.IsCursorCaptureEnabled(false);
    session.StartCapture();
    Direct3D11CaptureFrame frame{nullptr};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    while (!(frame = pool.TryGetNextFrame()) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (!frame) throw std::runtime_error("No frame arrived. Restore the window and try again.");
    const auto dimensions = frame.ContentSize();
    if (dimensions.Width != snapshot.bounds.right - snapshot.bounds.left ||
        dimensions.Height != snapshot.bounds.bottom - snapshot.bounds.top) {
        throw std::runtime_error("The capture did not match the current window bounds. Inspect again.");
    }

    com_ptr<ID3D11Texture2D> texture;
    check_hresult(frame.Surface().as<IDirect3DDxgiInterfaceAccess>()->GetInterface(IID_PPV_ARGS(texture.put())));
    D3D11_TEXTURE2D_DESC description{};
    texture->GetDesc(&description);
    if (dimensions.Width <= 0 || dimensions.Height <= 0 ||
        static_cast<UINT>(dimensions.Width) > description.Width || static_cast<UINT>(dimensions.Height) > description.Height) {
        throw std::runtime_error("The capture dimensions changed. Inspect the window again.");
    }
    description.Width = static_cast<UINT>(dimensions.Width);
    description.Height = static_cast<UINT>(dimensions.Height);
    description.Usage = D3D11_USAGE_STAGING;
    description.BindFlags = 0;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    description.MiscFlags = 0;
    com_ptr<ID3D11Texture2D> staging;
    check_hresult(device->CreateTexture2D(&description, nullptr, staging.put()));
    const D3D11_BOX region{0, 0, 0, description.Width, description.Height, 1};
    context->CopySubresourceRegion(staging.get(), 0, 0, 0, 0, texture.get(), 0, &region);
    frame.Close();
    session.Close();
    pool.Close();
    D3D11_MAPPED_SUBRESOURCE pixels{};
    check_hresult(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &pixels));
    try {
        snapshot.png = encode_png(static_cast<BYTE*>(pixels.pData), pixels.RowPitch,
                                  dimensions.Width, dimensions.Height, snapshot.width, snapshot.height);
    } catch (...) {
        context->Unmap(staging.get(), 0);
        throw;
    }
    context->Unmap(staging.get(), 0);
}
}

std::vector<TargetWindow> find_windows(const std::wstring& query) {
    WindowSearch search{lowercase(query), 0, {}};
    EnumWindows(collect_window, reinterpret_cast<LPARAM>(&search));
    return std::move(search.matches);
}

Snapshot capture_window(const TargetWindow& target) {
    if (!same_window(target)) throw std::runtime_error("The target window closed. Inspect again.");
    Snapshot snapshot{target, bounds_of(target.handle), GetDpiForWindow(target.handle), 0, 0, {}};
    try {
        if (GraphicsCaptureSession::IsSupported()) capture_graphics_window(snapshot);
    } catch (const hresult_error& error) {
        if (error.code() != HRESULT_FROM_WIN32(ERROR_SERVICE_DOES_NOT_EXIST) && error.code() != REGDB_E_CLASSNOTREG) throw;
    }
    if (snapshot.png.empty()) capture_print_window(snapshot);
    const RECT current = bounds_of(target.handle);
    if (!same_window(target) || !EqualRect(&snapshot.bounds, &current) ||
        GetDpiForWindow(target.handle) != snapshot.dpi) {
        throw std::runtime_error("The target moved while it was being captured. Inspect it again.");
    }
    return snapshot;
}

Overlay* Overlay::active_ = nullptr;

Overlay::~Overlay() {
    clear();
}

void Overlay::show(const Snapshot& snapshot, const RECT& box, const std::wstring& comment) {
    if (!same_window(snapshot.target)) throw std::runtime_error("The target window closed. Inspect again.");
    const RECT actual = bounds_of(snapshot.target.handle);
    if (!EqualRect(&snapshot.bounds, &actual) || GetDpiForWindow(snapshot.target.handle) != snapshot.dpi) {
        throw std::runtime_error("The target window moved or changed size. Inspect again.");
    }

    RECT mark{
        actual.left + MulDiv(box.left, actual.right - actual.left, snapshot.width),
        actual.top + MulDiv(box.top, actual.bottom - actual.top, snapshot.height),
        actual.left + MulDiv(box.right, actual.right - actual.left, snapshot.width),
        actual.top + MulDiv(box.bottom, actual.bottom - actual.top, snapshot.height),
    };
    if (IsRectEmpty(&mark)) throw std::runtime_error("The marked area is too small.");
    const POINT position = render(window_, actual, mark, comment, snapshot.dpi);
    clear();
    target_ = snapshot.target;
    target_bounds_ = actual;
    offset_ = {position.x - actual.left, position.y - actual.top};
    dpi_ = snapshot.dpi;
    active_ = this;
    constexpr DWORD flags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
    system_hook_ = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_MOVESIZEEND, nullptr,
                                  on_window_event, 0, 0, flags);
    target_hook_ = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_LOCATIONCHANGE, nullptr,
                                  on_window_event, snapshot.target.process, 0, flags);
    try {
        place();
        if (!target_) throw std::runtime_error("The target changed before annotation. Inspect again.");
        focus_expiry_.update(GetForegroundWindow() == target_->handle, FocusExpiry::Clock::now());
        check_bool(SetTimer(window_, settle_timer, 100, settle) != 0);
    } catch (...) {
        clear();
        throw;
    }
}

void Overlay::place() {
    if (!target_) return;
    if (!same_window(*target_)) {
        clear();
        return;
    }
    const RECT actual = bounds_of(target_->handle);
    if (actual.right - actual.left != target_bounds_.right - target_bounds_.left ||
        actual.bottom - actual.top != target_bounds_.bottom - target_bounds_.top ||
        GetDpiForWindow(target_->handle) != dpi_) {
        clear();
        return;
    }
    UINT flags = SWP_NOACTIVATE | SWP_NOSIZE;
    if (EqualRect(&actual, &target_bounds_)) flags |= SWP_NOMOVE;
    const int x = actual.left + offset_.x;
    const int y = actual.top + offset_.y;
    const bool target_topmost = (GetWindowLongPtrW(target_->handle, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    const bool overlay_topmost = (GetWindowLongPtrW(window_, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    if (target_topmost || GetForegroundWindow() == target_->handle) {
        // Re-enter the topmost group if Windows raised the target above us.
        if (overlay_topmost && !appears_above(window_, target_->handle)) {
            check_bool(SetWindowPos(window_, HWND_NOTOPMOST, 0, 0, 0, 0, flags | SWP_NOMOVE));
        }
        check_bool(SetWindowPos(window_, HWND_TOPMOST, x, y, 0, 0, flags | SWP_SHOWWINDOW));
        target_bounds_ = actual;
        return;
    }
    if (overlay_topmost) {
        check_bool(SetWindowPos(window_, HWND_NOTOPMOST, 0, 0, 0, 0, flags | SWP_NOMOVE));
    }
    const HWND previous = GetWindow(target_->handle, GW_HWNDPREV);
    if (previous == window_) {
        check_bool(SetWindowPos(window_, nullptr, x, y, 0, 0, flags | SWP_NOZORDER | SWP_SHOWWINDOW));
        target_bounds_ = actual;
        return;
    }
    const bool previous_topmost = previous && (GetWindowLongPtrW(previous, GWL_EXSTYLE) & WS_EX_TOPMOST);
    const HWND insert = !previous || previous_topmost ? HWND_TOP : previous;
    check_bool(SetWindowPos(window_, insert, x, y, 0, 0, flags | SWP_SHOWWINDOW));
    target_bounds_ = actual;
}

void Overlay::clear() {
    if (system_hook_) UnhookWinEvent(system_hook_);
    if (target_hook_) UnhookWinEvent(target_hook_);
    system_hook_ = target_hook_ = nullptr;
    KillTimer(window_, settle_timer);
    if (active_ == this) active_ = nullptr;
    target_.reset();
    focus_expiry_ = {};
    SetWindowPos(window_, nullptr, 0, 0, 0, 0,
                 SWP_HIDEWINDOW | SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
}

void CALLBACK Overlay::on_window_event(HWINEVENTHOOK, DWORD event, HWND window, LONG object,
                                      LONG child, DWORD, DWORD) {
    if (!active_ || !active_->target_) return;
    if (event < EVENT_OBJECT_CREATE && event != EVENT_SYSTEM_FOREGROUND && event != EVENT_SYSTEM_MOVESIZEEND) return;
    const HWND target = active_->target_->handle;
    if (event == EVENT_OBJECT_FOCUS) {
        if (!window || GetAncestor(window, GA_ROOT) != target) return;
    } else if (event != EVENT_SYSTEM_FOREGROUND &&
               (window != target || object != OBJID_WINDOW || child != CHILDID_SELF)) return;
    if (event == EVENT_SYSTEM_FOREGROUND &&
        active_->focus_expiry_.update(window == target, FocusExpiry::Clock::now())) {
        active_->clear();
        return;
    }
    try {
        active_->place();
    } catch (...) {
        active_->clear();
    }
}

void CALLBACK Overlay::settle(HWND window, UINT, UINT_PTR, DWORD) {
    if (!active_ || active_->window_ != window || !active_->target_) return;
    const HWND target = active_->target_->handle;
    if (active_->focus_expiry_.update(GetForegroundWindow() == target, FocusExpiry::Clock::now())) {
        active_->clear();
        return;
    }
    if (IsWindowVisible(target) && !IsIconic(target) && appears_above(window, target)) return;
    try {
        active_->place();
    } catch (...) {
        active_->clear();
    }
}
