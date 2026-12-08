#pragma once

#include "focus_expiry.h"

#include <windows.h>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

struct TargetWindow {
    HWND handle;
    DWORD process;
    std::wstring title;
    std::wstring app;
};

struct Snapshot {
    TargetWindow target;
    RECT bounds;
    UINT dpi;
    int width;
    int height;
    std::string png;
};

std::vector<TargetWindow> find_windows(const std::wstring& query);
Snapshot capture_window(const TargetWindow& target);

enum class AreaShape { ellipse, rectangle };

struct AreaMark {
    AreaShape shape;
    RECT box;

    bool operator==(const AreaMark& other) const {
        return shape == other.shape && EqualRect(&box, &other.box);
    }
};

struct MarkPoint {
    LONG x;
    LONG y;
    bool operator==(const MarkPoint&) const = default;
};

struct ArrowMark {
    MarkPoint to;
    std::optional<MarkPoint> from;
    bool operator==(const ArrowMark&) const = default;
};

using MarkGeometry = std::variant<AreaMark, ArrowMark>;

class Overlay {
public:
    explicit Overlay(HWND window);
    ~Overlay();
    void show(const Snapshot& snapshot, const MarkGeometry& geometry, const std::wstring& comment, bool append);
    void clear();

private:
    struct WindowDeleter {
        void operator()(HWND window) const { DestroyWindow(window); }
    };
    using Window = std::unique_ptr<std::remove_pointer_t<HWND>, WindowDeleter>;

    struct Annotation {
        Window window;
        MarkGeometry geometry;
        std::wstring comment;
        POINT offset;
        RECT close_bounds;
    };

    struct WindowAnnotations {
        TargetWindow target;
        RECT bounds;
        UINT dpi;
        Window close_button;
        std::vector<Annotation> marks;
        FocusExpiry focus_expiry;
    };

    void start_watching();
    void stop_watching();
    void refresh(HWND only_target = nullptr);
    static void place(WindowAnnotations& group, const RECT& bounds, HWND foreground);
    static LRESULT CALLBACK close_button_proc(HWND, UINT, WPARAM, LPARAM);
    static void CALLBACK on_window_event(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);
    static void CALLBACK settle(HWND, UINT, UINT_PTR, DWORD);

    HWND dispatcher_;
    std::vector<WindowAnnotations> groups_;
    HWINEVENTHOOK system_hook_{};
    HWINEVENTHOOK target_hook_{};
    static Overlay* active_;
};
