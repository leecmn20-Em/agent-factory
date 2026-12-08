#include "desktop.h"

#include <gdiplus.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <functional>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace {
using namespace winrt;
using namespace Windows::Data::Json;

constexpr auto version = L"0.1.4";
constexpr auto protocol = L"2025-11-25";
constexpr UINT process_request = WM_APP + 1;
constexpr size_t max_cached_frames = 32;

JsonValue string(const wchar_t* value) { return JsonValue::CreateStringValue(value); }
JsonValue string(const std::wstring& value) { return JsonValue::CreateStringValue(value); }

JsonObject text_result(const std::wstring& message, bool error = false) {
    JsonObject item;
    item.SetNamedValue(L"type", string(L"text"));
    item.SetNamedValue(L"text", string(message));
    JsonArray content;
    content.Append(item);
    JsonObject result;
    result.SetNamedValue(L"content", content);
    if (error) result.SetNamedValue(L"isError", JsonValue::CreateBooleanValue(true));
    return result;
}

JsonObject tool_catalog() {
    return JsonObject::Parse(LR"json({
      "tools":[
        {"name":"inspect_window","description":"Find a currently open Windows app and capture its window to locate a button or menu for annotation. If ambiguous, retry with a returned window_id.",
         "inputSchema":{"type":"object","required":["app"],"additionalProperties":false,"properties":{
           "app":{"type":"string","minLength":1,"maxLength":200,"description":"App name or window title."},
           "window_id":{"type":"string","description":"Optional ID from an ambiguous result."}}},
         "annotations":{"readOnlyHint":true,"openWorldHint":false}},
        {"name":"annotate","description":"Circle or highlight a UI location on the actual Windows desktop with an ellipse and short note. Uses the image from inspect_window and keeps focus on the current app.",
         "inputSchema":{"type":"object","required":["frame_id","box","comment"],"additionalProperties":false,"properties":{
           "frame_id":{"type":"string","description":"ID from inspect_window."},
           "box":{"type":"array","items":{"type":"integer","minimum":0},"minItems":4,"maxItems":4,
                  "description":"[x,y,width,height] in pixels of the returned image, from its top-left."},
           "comment":{"type":"string","minLength":1,"maxLength":80,"description":"Short label to show beside the ellipse."},
           "append":{"type":"boolean","default":false,"description":"Keep existing annotations and add this mark. Defaults to replacing all annotations."}}},
         "annotations":{"destructiveHint":false,"idempotentHint":true,"openWorldHint":false}},
        {"name":"clear","description":"Remove all annotations.",
         "inputSchema":{"type":"object","additionalProperties":false},
         "annotations":{"destructiveHint":false,"idempotentHint":true,"openWorldHint":false}}
      ]})json");
}

std::wstring window_id(const TargetWindow& target) {
    return std::to_wstring(target.process) + L"-" +
        std::to_wstring(reinterpret_cast<UINT_PTR>(target.handle));
}

struct Server {
    explicit Server(HWND window) : overlay(window) {}

    JsonObject inspect(const JsonObject& arguments) {
        std::wstring app(arguments.GetNamedString(L"app", L""));
        const auto begin = app.find_first_not_of(L" \r\n\t");
        if (begin == std::wstring::npos || app.size() > 200) {
            return text_result(L"Specify the app name or window title.", true);
        }
        app = app.substr(begin, app.find_last_not_of(L" \r\n\t") - begin + 1);
        const auto id = arguments.GetNamedString(L"window_id", L"");
        auto matches = find_windows(app);
        if (matches.empty()) return text_result(L"No matching open window.", true);
        if (!id.empty()) {
            std::erase_if(matches, [&](const TargetWindow& target) { return window_id(target) != id; });
            if (matches.empty()) return text_result(L"That window is no longer available for this app.", true);
        }
        if (matches.size() > 1) {
            JsonArray windows;
            for (size_t index = 0; index < std::min<size_t>(matches.size(), 10); ++index) {
                const auto& match = matches[index];
                JsonObject item;
                item.SetNamedValue(L"window_id", string(window_id(match)));
                item.SetNamedValue(L"title", string(match.title));
                item.SetNamedValue(L"app", string(match.app));
                windows.Append(item);
            }
            JsonObject choice;
            choice.SetNamedValue(L"windows", windows);
            return text_result(std::wstring(choice.Stringify()));
        }
        auto next = capture_window(matches.front());
        JsonObject info;
        const auto next_id = std::to_wstring(sequence + 1);
        info.SetNamedValue(L"frame_id", string(next_id));
        info.SetNamedValue(L"width", JsonValue::CreateNumberValue(next.width));
        info.SetNamedValue(L"height", JsonValue::CreateNumberValue(next.height));
        auto result = text_result(std::wstring(info.Stringify()));
        auto content = result.GetNamedArray(L"content");
        JsonObject image;
        image.SetNamedValue(L"type", string(L"image"));
        image.SetNamedValue(L"mimeType", string(L"image/png"));
        image.SetNamedValue(L"data", JsonValue::CreateStringValue(to_hstring(next.png)));
        content.Append(image);

        std::string().swap(next.png);
        const HWND captured = next.target.handle;
        frames.emplace_back(next_id, std::move(next));
        std::erase_if(frames, [&](const auto& frame) {
            return frame.first != next_id && frame.second.target.handle == captured;
        });
        if (frames.size() > max_cached_frames) frames.pop_front();
        ++sequence;
        return result;
    }

    JsonObject annotate(const JsonObject& arguments) {
        const auto frame_id = arguments.GetNamedString(L"frame_id", L"");
        const auto frame = std::find_if(frames.begin(), frames.end(), [&](const auto& entry) {
            return frame_id == entry.first;
        });
        if (frame == frames.end()) {
            return text_result(L"Frame is unavailable. Inspect the target window again.", true);
        }
        const auto& snapshot = frame->second;
        if (arguments.HasKey(L"append") && arguments.GetNamedValue(L"append").ValueType() != JsonValueType::Boolean) {
            return text_result(L"append must be a boolean.", true);
        }
        const auto append = arguments.GetNamedBoolean(L"append", false);
        const auto box = arguments.GetNamedArray(L"box", JsonArray());
        const std::wstring comment(arguments.GetNamedString(L"comment", L""));
        if (box.Size() != 4 || comment.empty() || comment.size() > 80 ||
            comment.find_first_of(L"\r\n") != std::wstring::npos) {
            return text_result(L"Provide [x,y,width,height] and a single-line comment of 1 to 80 characters.", true);
        }
        LONG coordinates[4]{};
        for (uint32_t index = 0; index < 4; ++index) {
            const auto value = box.GetAt(index);
            const double limit = index % 2 == 0 ? snapshot.width : snapshot.height;
            if (value.ValueType() != JsonValueType::Number) return text_result(L"Box values must be integers.", true);
            const double number = value.GetNumber();
            if (number < 0 || number > limit || std::floor(number) != number) {
                return text_result(L"Box values must be integers inside the image.", true);
            }
            coordinates[index] = static_cast<LONG>(number);
        }
        const auto [x, y, width, height] = coordinates;
        if (!width || !height || x + width > snapshot.width || y + height > snapshot.height) {
            return text_result(L"The box must have positive size and fit inside the image.", true);
        }
        overlay.show(snapshot, {x, y, x + width, y + height}, comment, append);
        return text_result(L"ok");
    }

    JsonObject call(const JsonObject& params) {
        const auto name = params.GetNamedString(L"name", L"");
        const auto arguments = params.GetNamedObject(L"arguments", JsonObject());
        try {
            if (name == L"inspect_window") return inspect(arguments);
            if (name == L"annotate") return annotate(arguments);
            if (name == L"clear") {
                overlay.clear();
                return text_result(L"ok");
            }
            return text_result(L"Unknown tool.", true);
        } catch (const hresult_error& error) {
            return text_result(L"Windows operation failed: " + std::wstring(error.message()), true);
        } catch (const std::exception& error) {
            return text_result(std::wstring(to_hstring(error.what())), true);
        }
    }

    std::string respond(const std::string& line) {
        if (line.empty()) return {};
        JsonObject response;
        response.SetNamedValue(L"jsonrpc", string(L"2.0"));
        response.SetNamedValue(L"id", JsonValue::CreateNullValue());
        auto error = [&](int code, const wchar_t* message) {
            JsonObject body;
            body.SetNamedValue(L"code", JsonValue::CreateNumberValue(code));
            body.SetNamedValue(L"message", string(message));
            response.SetNamedValue(L"error", body);
        };
        JsonObject request;
        if (line.size() > 16384 || !JsonObject::TryParse(to_hstring(line), request)) {
            error(-32700, L"Invalid JSON request.");
            return to_string(response.Stringify());
        }

        try {
            if (request.HasKey(L"id")) response.SetNamedValue(L"id", request.GetNamedValue(L"id"));
            if (request.GetNamedString(L"jsonrpc", L"") != L"2.0" || !request.HasKey(L"method")) {
                error(-32600, L"Invalid request.");
            } else if (!request.HasKey(L"id")) {
                return {};
            } else {
                const auto method = request.GetNamedString(L"method");
                JsonObject result;
                if (method == L"initialize") {
                    const auto requested = request.GetNamedObject(L"params", JsonObject())
                        .GetNamedString(L"protocolVersion", protocol);
                    const auto selected = requested == L"2024-11-05" || requested == L"2025-03-26" ||
                        requested == L"2025-06-18" ? requested : hstring(protocol);
                    result.SetNamedValue(L"protocolVersion", JsonValue::CreateStringValue(selected));
                    result.SetNamedValue(L"capabilities", JsonObject::Parse(LR"({"tools":{}})"));
                    JsonObject identity;
                    identity.SetNamedValue(L"name", string(L"screen-annotator"));
                    identity.SetNamedValue(L"version", string(version));
                    result.SetNamedValue(L"serverInfo", identity);
                    result.SetNamedValue(L"instructions", string(
                        L"When a user asks where a button or menu is in a currently open Windows app, inspect_window then annotate the location with a short note in the user's language."));
                } else if (method == L"tools/list") {
                    result = tool_catalog();
                } else if (method == L"tools/call") {
                    result = call(request.GetNamedObject(L"params", JsonObject()));
                } else if (method != L"ping") {
                    error(-32601, L"Method not found.");
                }
                if (!response.HasKey(L"error")) response.SetNamedValue(L"result", result);
            }
        } catch (const hresult_error&) {
            error(-32602, L"Invalid parameters.");
        }
        return to_string(response.Stringify());
    }

    Overlay overlay;
    std::deque<std::pair<std::wstring, Snapshot>> frames;
    unsigned long long sequence = 0;
};

struct Dispatcher {
    std::mutex mutex;
    std::function<void()> pending;
    std::atomic_bool closing = false;
};

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        auto info = reinterpret_cast<CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(info->lpCreateParams));
    }
    auto dispatcher = reinterpret_cast<Dispatcher*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == process_request && dispatcher) {
        std::function<void()> task;
        {
            std::lock_guard lock(dispatcher->mutex);
            task = std::move(dispatcher->pending);
        }
        if (task) task();
        return 0;
    }
    if (message == WM_CLOSE) {
        if (dispatcher && dispatcher->closing) PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}
}

int main() {
    try {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        ULONG_PTR graphics = 0;
        Gdiplus::GdiplusStartupInput input;
        if (Gdiplus::GdiplusStartup(&graphics, &input, nullptr) != Gdiplus::Ok) {
            throw std::runtime_error("Unable to initialize Windows drawing.");
        }
        Dispatcher dispatcher;
        WNDCLASSW type{};
        type.lpfnWndProc = window_proc;
        type.hInstance = GetModuleHandleW(nullptr);
        type.lpszClassName = L"AgentFactoryScreenAnnotatorDispatcher";
        winrt::check_bool(RegisterClassW(&type));
        const HWND window = CreateWindowExW(0, type.lpszClassName, L"", 0, 0, 0, 0, 0,
            HWND_MESSAGE, nullptr, type.hInstance, &dispatcher);
        winrt::check_pointer(window);
        {
            Server server(window);
            std::thread reader([&]() {
                for (std::string line; std::getline(std::cin, line);) {
                    std::string reply;
                    {
                        std::lock_guard lock(dispatcher.mutex);
                        dispatcher.pending = [&]() {
                            try {
                                reply = server.respond(line);
                            } catch (...) {
                                reply = R"({"jsonrpc":"2.0","id":null,"error":{"code":-32603,"message":"Internal error"}})";
                            }
                        };
                    }
                    SendMessageW(window, process_request, 0, 0);
                    if (!reply.empty()) std::cout << reply << std::endl;
                }
                dispatcher.closing = true;
                PostMessageW(window, WM_CLOSE, 0, 0);
            });
            MSG message{};
            while (GetMessageW(&message, nullptr, 0, 0) > 0) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            reader.join();
        }
        DestroyWindow(window);
        Gdiplus::GdiplusShutdown(graphics);
        winrt::uninit_apartment();
        return 0;
    } catch (const winrt::hresult_error& error) {
        std::cerr << winrt::to_string(error.message()) << '\n';
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
    }
    return 1;
}
