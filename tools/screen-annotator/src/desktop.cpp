#include "desktop.h"

#include <d3d11.h>
#include <dwmapi.h>
#include <gdiplus.h>
#include <wincodec.h>
#include <wincrypt.h>
#include <windowsx.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <algorithm>
#include <array>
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
constexpr size_t max_annotations = 32;
constexpr wchar_t mark_class[] = L"AgentFactoryScreenAnnotator";
constexpr wchar_t close_class[] = L"AgentFactoryScreenAnnotatorClose";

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

bool same_size(const RECT& a, const RECT& b) {
    return a.right - a.left == b.right - b.left && a.bottom - a.top == b.bottom - b.top;
}

bool appears_above(HWND window, HWND target) {
    for (HWND above = GetWindow(target, GW_HWNDPREV); above; above = GetWindow(above, GW_HWNDPREV)) {
        if (above == window) return true;
    }
    return false;
}

bool is_topmost(HWND window) {
    return (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
}

void place_above(HWND window, HWND target, bool topmost, int x, int y, int width, int height, UINT flags) {
    if (is_topmost(window)) {
        if (topmost && appears_above(window, target)) {
            flags |= SWP_NOZORDER;
        } else {
            // Re-enter the topmost group if Windows raised the target above us.
            check_bool(SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE));
        }
    }
    HWND insert = HWND_TOPMOST;
    if (!topmost) {
        const HWND previous = GetWindow(target, GW_HWNDPREV);
        if (previous == window) flags |= SWP_NOZORDER;
        insert = !previous || is_topmost(previous) ? HWND_TOP : previous;
    }
    check_bool(SetWindowPos(window, insert, x, y, width, height, flags | SWP_NOACTIVATE | SWP_SHOWWINDOW));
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

MarkGeometry scale_mark(const MarkGeometry& geometry, const Snapshot& snapshot, const RECT& bounds) {
    const LONG width = bounds.right - bounds.left;
    const LONG height = bounds.bottom - bounds.top;
    const auto scale = [&](MarkPoint point) {
        return MarkPoint{MulDiv(point.x, width, snapshot.width), MulDiv(point.y, height, snapshot.height)};
    };
    if (const auto* area = std::get_if<AreaMark>(&geometry)) {
        const auto top_left = scale({area->box.left, area->box.top});
        const auto bottom_right = scale({area->box.right, area->box.bottom});
        const RECT box{top_left.x, top_left.y, bottom_right.x, bottom_right.y};
        if (IsRectEmpty(&box)) throw std::runtime_error("The marked area is too small.");
        return AreaMark{area->shape, box};
    }
    auto arrow = std::get<ArrowMark>(geometry);
    const auto scale_point = [&](MarkPoint point) {
        const auto scaled = scale(point);
        return MarkPoint{std::min(scaled.x, width - 1), std::min(scaled.y, height - 1)};
    };
    arrow.to = scale_point(arrow.to);
    if (arrow.from) arrow.from = scale_point(*arrow.from);
    if (arrow.from == arrow.to) throw std::runtime_error("The arrow is too short to draw.");
    return arrow;
}

MarkPoint arrow_start(MarkPoint to, const RECT& available, LONG length, LONG label_space) {
    constexpr std::array<MarkPoint, 4> directions{{{0, 1}, {0, -1}, {1, 0}, {-1, 0}}};
    const std::array<LONG, 4> room{
        available.bottom - to.y - 1, to.y - available.top,
        available.right - to.x - 1, to.x - available.left,
    };
    size_t side = 0;
    if (room[0] < length + label_space) {
        side = room[1] >= length + label_space ? 1 : std::max_element(room.begin(), room.end()) - room.begin();
    }
    const LONG distance = std::min(length, room[side]);
    return {to.x + directions[side].x * distance, to.y + directions[side].y * distance};
}

void draw_arrow(Gdiplus::Graphics& graphics, const Gdiplus::Pen& outline, const Gdiplus::Pen& highlight,
                MarkPoint from, MarkPoint to, const RECT& drawing, UINT dpi) {
    using namespace Gdiplus;
    const PointF tail(static_cast<REAL>(from.x - drawing.left), static_cast<REAL>(from.y - drawing.top));
    const PointF tip(static_cast<REAL>(to.x - drawing.left), static_cast<REAL>(to.y - drawing.top));
    const REAL dx = tip.X - tail.X;
    const REAL dy = tip.Y - tail.Y;
    const REAL length = std::hypot(dx, dy);
    const REAL head = std::min(static_cast<REAL>(MulDiv(11, dpi, 96)), length * 0.55f);
    const REAL step_x = dx / length * head;
    const REAL step_y = dy / length * head;
    const PointF wings[] = {
        {tip.X - step_x - step_y * 0.55f, tip.Y - step_y + step_x * 0.55f},
        tip,
        {tip.X - step_x + step_y * 0.55f, tip.Y - step_y - step_x * 0.55f},
    };
    for (const auto* pen : {&outline, &highlight}) {
        graphics.DrawLine(pen, tail, tip);
        graphics.DrawLines(pen, wings, static_cast<INT>(std::size(wings)));
    }
}

POINT render(HWND window, const RECT& available, const MarkGeometry& geometry, const std::wstring& comment, UINT dpi,
             RECT& close_bounds) {
    using namespace Gdiplus;
    const int pad = std::max(4, MulDiv(6, dpi, 96));
    const int label_height = std::min<LONG>(MulDiv(28, dpi, 96), available.bottom - available.top);
    const LONG available_width = available.right - available.left;
    const int button_width = std::min<LONG>(label_height, std::max<LONG>(1, available_width / 2));
    const int label_max = std::min<LONG>(MulDiv(420, dpi, 96), available_width - button_width);
    Font font(L"Malgun Gothic", static_cast<REAL>(MulDiv(13, dpi, 96)), FontStyleBold, UnitPixel);
    StringFormat format;
    format.SetLineAlignment(StringAlignmentCenter);
    format.SetTrimming(StringTrimmingEllipsisCharacter);
    format.SetFormatFlags(StringFormatFlagsNoWrap);
    int label_width = 0;
    if (!comment.empty()) {
        RectF measured{};
        Bitmap measuring_bitmap(1, 1, PixelFormat32bppPARGB);
        Graphics measuring(&measuring_bitmap);
        measuring.MeasureString(comment.c_str(), static_cast<INT>(comment.size()), &font,
                                RectF(0, 0, static_cast<REAL>(label_max), static_cast<REAL>(label_height)),
                                &format, &measured);
        label_width = std::min(label_max, static_cast<int>(std::ceil(measured.Width)) + 2 * pad);
    }
    const auto* area = std::get_if<AreaMark>(&geometry);
    RECT anchor{};
    RECT drawing{};
    MarkPoint from{}, to{};
    if (area) {
        anchor = area->box;
        OffsetRect(&anchor, available.left, available.top);
        drawing = anchor;
        InflateRect(&drawing, pad, pad);
    } else {
        const auto& arrow = std::get<ArrowMark>(geometry);
        to = {available.left + arrow.to.x, available.top + arrow.to.y};
        from = arrow.from ? MarkPoint{available.left + arrow.from->x, available.top + arrow.from->y}
                          : arrow_start(to, available, MulDiv(44, dpi, 96), label_height + pad);
        if (from == to) throw std::runtime_error("The arrow is too short to draw.");
        anchor = {from.x, from.y, from.x + 1, from.y + 1};
        drawing = {std::min(from.x, to.x), std::min(from.y, to.y),
                   std::max(from.x, to.x) + 1, std::max(from.y, to.y) + 1};
        const int arrow_pad = std::max(pad, MulDiv(11, dpi, 96));
        InflateRect(&drawing, arrow_pad, arrow_pad);
    }
    const LONG label_x = std::clamp(anchor.left, available.left, available.right - label_width - button_width);
    const LONG label_above = anchor.top - pad - label_height;
    const LONG label_below = anchor.bottom + pad;
    const bool prefer_above = !area && from.y < to.y && label_above >= available.top;
    const LONG label_y = prefer_above || label_below + label_height > available.bottom
        ? std::max(available.top, label_above) : label_below;
    close_bounds = {label_x + label_width - available.left, label_y - available.top,
                    label_x + label_width + button_width - available.left, label_y + label_height - available.top};
    if (label_width > 0) {
        const RECT label{label_x, label_y, label_x + label_width, label_y + label_height};
        UnionRect(&drawing, &drawing, &label);
    }
    IntersectRect(&drawing, &drawing, &available);
    const LONG left = drawing.left;
    const LONG top = drawing.top;
    const int width = drawing.right - left;
    const int height = drawing.bottom - top;

    DrawingSurface surface;
    auto* pixels = create_surface(surface, width, height);
    Bitmap image(width, height, width * 4, PixelFormat32bppPARGB, pixels);
    Graphics graphics(&image);
    graphics.Clear(Color(0, 0, 0, 0));
    graphics.SetSmoothingMode(SmoothingModeAntiAlias);
    graphics.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    Pen outline(Color(224, 24, 18, 35), static_cast<REAL>(MulDiv(5, dpi, 96)));
    Pen highlight(Color(255, 255, 211, 92), static_cast<REAL>(MulDiv(3, dpi, 96)));
    if (area) {
        const Rect box(anchor.left - left, anchor.top - top, anchor.right - anchor.left, anchor.bottom - anchor.top);
        if (area->shape == AreaShape::ellipse) {
            graphics.DrawEllipse(&outline, box);
            graphics.DrawEllipse(&highlight, box);
        } else {
            graphics.DrawRectangle(&outline, box);
            graphics.DrawRectangle(&highlight, box);
        }
    } else {
        draw_arrow(graphics, outline, highlight, from, to, drawing, dpi);
    }
    if (label_width > 0) {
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

Overlay::Overlay(HWND window) : dispatcher_(window) {
    WNDCLASSW type{};
    type.hInstance = GetModuleHandleW(nullptr);
    type.lpfnWndProc = DefWindowProcW;
    type.lpszClassName = mark_class;
    check_bool(RegisterClassW(&type));

    type.lpfnWndProc = close_button_proc;
    type.hCursor = LoadCursorW(nullptr, IDC_HAND);
    type.lpszClassName = close_class;
    check_bool(RegisterClassW(&type));
}

Overlay::~Overlay() {
    clear();
}

LRESULT CALLBACK Overlay::close_button_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_NCCREATE: {
        const auto info = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(info->lpCreateParams));
        return DefWindowProcW(window, message, wparam, lparam);
    }
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_LBUTTONDOWN:
        SetCapture(window);
        return 0;
    case WM_LBUTTONUP: {
        if (GetCapture() != window) return 0;
        ReleaseCapture();
        RECT bounds{};
        GetClientRect(window, &bounds);
        if (PtInRect(&bounds, {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)})) {
            const auto overlay = reinterpret_cast<Overlay*>(GetWindowLongPtrW(window, GWLP_USERDATA));
            overlay->clear();
        }
        return 0;
    }
    case WM_PAINT: {
        using namespace Gdiplus;
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(window, &paint);
        RECT bounds{};
        GetClientRect(window, &bounds);
        {
            Graphics graphics(dc);
            graphics.Clear(Color(62, 47, 77));
            graphics.SetSmoothingMode(SmoothingModeAntiAlias);
            const REAL x = (bounds.right - bounds.left) / 2.0f;
            const REAL y = (bounds.bottom - bounds.top) / 2.0f;
            const REAL radius = std::min(x, y) * 0.30f;
            const Pen ink(Color(255, 255, 255), std::max(1.0f, radius * 0.5f));
            graphics.DrawLine(&ink, x - radius, y - radius, x + radius, y + radius);
            graphics.DrawLine(&ink, x + radius, y - radius, x - radius, y + radius);
        }
        EndPaint(window, &paint);
        return 0;
    }
    case WM_CLOSE:
        return 0;
    default:
        return DefWindowProcW(window, message, wparam, lparam);
    }
}

void Overlay::show(const Snapshot& snapshot, const MarkGeometry& geometry, const std::wstring& comment, bool append) {
    if (!same_window(snapshot.target)) throw std::runtime_error("The target window closed. Inspect again.");
    const RECT actual = bounds_of(snapshot.target.handle);
    if (!EqualRect(&snapshot.bounds, &actual) || GetDpiForWindow(snapshot.target.handle) != snapshot.dpi) {
        throw std::runtime_error("The target window moved or changed size. Inspect again.");
    }

    const auto scaled = scale_mark(geometry, snapshot, actual);

    auto group = std::find_if(groups_.begin(), groups_.end(), [&](const WindowAnnotations& entry) {
        return entry.target.handle == snapshot.target.handle;
    });
    const bool add_to_group = append && group != groups_.end() &&
        group->target.process == snapshot.target.process && group->dpi == snapshot.dpi &&
        same_size(group->bounds, actual);
    if (add_to_group && std::any_of(group->marks.begin(), group->marks.end(), [&](const Annotation& note) {
        return scaled == note.geometry && comment == note.comment;
    })) return;
    if (append) {
        size_t count = 0;
        for (auto entry = groups_.begin(); entry != groups_.end(); ++entry) {
            if (entry != group || add_to_group) count += entry->marks.size();
        }
        if (count >= max_annotations) throw std::runtime_error("Too many annotations. Clear them before adding more.");
    }

    const auto instance = GetModuleHandleW(nullptr);
    const HWND foreground = GetForegroundWindow();
    const DWORD z_style = is_topmost(snapshot.target.handle) || foreground == snapshot.target.handle ? WS_EX_TOPMOST : 0;
    Window window(CreateWindowExW(z_style | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        mark_class, L"Screen Annotator", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr));
    check_pointer(window.get());
    RECT close_bounds{};
    const POINT position = render(window.get(), actual, scaled, comment, snapshot.dpi, close_bounds);
    Annotation note{std::move(window), scaled, comment, {position.x - actual.left, position.y - actual.top}, close_bounds};
    if (add_to_group) {
        group->marks.push_back(std::move(note));
        try {
            place(*group, actual, foreground);
        } catch (...) {
            group->marks.pop_back();
            throw;
        }
        return;
    }

    Window close(CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, close_class, L"Clear all annotations",
        WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, this));
    check_pointer(close.get());
    WindowAnnotations next{snapshot.target, actual, snapshot.dpi, std::move(close), {}, {}};
    next.marks.push_back(std::move(note));
    next.focus_expiry.update(foreground == next.target.handle, FocusExpiry::Clock::now());
    place(next, actual, foreground);
    if (append && group != groups_.end()) {
        *group = std::move(next);
        return;
    }

    groups_.reserve(append ? groups_.size() + 1 : 1);
    if (groups_.empty()) start_watching();
    if (!append) groups_.clear();
    groups_.push_back(std::move(next));
}

void Overlay::start_watching() {
    check_bool(SetTimer(dispatcher_, settle_timer, 100, settle) != 0);
    active_ = this;
    constexpr DWORD flags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
    system_hook_ = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_MOVESIZEEND, nullptr,
                                  on_window_event, 0, 0, flags);
    target_hook_ = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_LOCATIONCHANGE, nullptr,
                                  on_window_event, 0, 0, flags);
}

void Overlay::place(WindowAnnotations& group, const RECT& bounds, HWND foreground) {
    HWND below = group.target.handle;
    const bool topmost = is_topmost(below) || foreground == below;
    for (const auto& note : group.marks) {
        place_above(note.window.get(), below, topmost, bounds.left + note.offset.x, bounds.top + note.offset.y,
                    0, 0, SWP_NOSIZE);
        below = note.window.get();
    }
    const RECT& close = group.marks.back().close_bounds;
    place_above(group.close_button.get(), below, topmost, bounds.left + close.left, bounds.top + close.top,
                close.right - close.left, close.bottom - close.top, 0);
    group.bounds = bounds;
}

void Overlay::stop_watching() {
    if (system_hook_) UnhookWinEvent(system_hook_);
    if (target_hook_) UnhookWinEvent(target_hook_);
    system_hook_ = target_hook_ = nullptr;
    KillTimer(dispatcher_, settle_timer);
    if (active_ == this) active_ = nullptr;
}

void Overlay::clear() {
    stop_watching();
    groups_.clear();
}

void Overlay::refresh(HWND only_target) {
    const auto now = FocusExpiry::Clock::now();
    const HWND foreground = GetForegroundWindow();
    std::erase_if(groups_, [&](WindowAnnotations& group) {
        const HWND target = group.target.handle;
        if (only_target && target != only_target) return false;
        if (!same_window(group.target) || group.focus_expiry.update(foreground == target, now)) return true;
        try {
            const RECT bounds = bounds_of(target);
            if (!same_size(bounds, group.bounds) || GetDpiForWindow(target) != group.dpi) return true;

            const bool topmost = is_topmost(target) || foreground == target;
            HWND below = target;
            bool ordered = true;
            for (const auto& note : group.marks) {
                const auto window = note.window.get();
                if (is_topmost(window) != topmost || !appears_above(window, below)) {
                    ordered = false;
                    break;
                }
                below = window;
            }
            const auto close = group.close_button.get();
            if (!EqualRect(&bounds, &group.bounds) || !ordered ||
                is_topmost(close) != topmost || !appears_above(close, below)) {
                place(group, bounds, foreground);
            }
            return false;
        } catch (...) {
            return true;
        }
    });
    if (groups_.empty()) stop_watching();
}

void CALLBACK Overlay::on_window_event(HWINEVENTHOOK hook, DWORD event, HWND window, LONG object,
                                      LONG child, DWORD, DWORD) {
    if (!active_) return;
    if (hook == active_->system_hook_ && event == EVENT_SYSTEM_FOREGROUND) {
        active_->refresh();
    } else if (window && object == OBJID_WINDOW && child == CHILDID_SELF &&
               (hook == active_->target_hook_ || (hook == active_->system_hook_ && event == EVENT_SYSTEM_MOVESIZEEND))) {
        active_->refresh(window);
    }
}

void CALLBACK Overlay::settle(HWND window, UINT, UINT_PTR, DWORD) {
    if (active_ && active_->dispatcher_ == window) active_->refresh();
}
