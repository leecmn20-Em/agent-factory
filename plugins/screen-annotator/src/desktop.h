#pragma once

#include "focus_expiry.h"

#include <windows.h>
#include <optional>
#include <string>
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

class Overlay {
public:
    explicit Overlay(HWND window) : window_(window) {}
    ~Overlay();
    void show(const Snapshot& snapshot, const RECT& box, const std::wstring& comment);
    void clear();

private:
    void place();
    static void CALLBACK on_window_event(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);
    static void CALLBACK settle(HWND, UINT, UINT_PTR, DWORD);

    HWND window_;
    std::optional<TargetWindow> target_;
    RECT target_bounds_{};
    POINT offset_{};
    UINT dpi_{};
    FocusExpiry focus_expiry_;
    HWINEVENTHOOK system_hook_{};
    HWINEVENTHOOK target_hook_{};
    static Overlay* active_;
};
