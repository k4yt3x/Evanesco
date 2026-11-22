#include <windows.h>

#include <cstdio>
#include <cstring>

namespace {
constexpr UINT kReadAffinity = WM_APP + 1;
constexpr UINT kReadToolWindow = WM_APP + 2;
constexpr UINT kSetMonitorAffinity = WM_APP + 3;
constexpr UINT kSetOriginalToolWindow = WM_APP + 4;

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
        case kReadAffinity: {
            DWORD affinity = 0;
            return GetWindowDisplayAffinity(window, &affinity) ? affinity : -1;
        }
        case kReadToolWindow:
            return (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0;
        case kSetMonitorAffinity:
            return SetWindowDisplayAffinity(window, WDA_MONITOR);
        case kSetOriginalToolWindow:
            SetWindowLongPtrW(window, GWL_EXSTYLE, GetWindowLongPtrW(window, GWL_EXSTYLE) | WS_EX_TOOLWINDOW);
            return (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0;
        case WM_CLOSE:
            DestroyWindow(window);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(window, message, wParam, lParam);
    }
}
}  // namespace

int main(int argc, char* argv[]) {
    if (argc == 2 && std::strcmp(argv[1], "--no-windows") == 0) {
        std::printf("%lu\n", static_cast<unsigned long>(GetCurrentProcessId()));
        std::fflush(stdout);
        Sleep(INFINITE);
        return 0;
    }
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.lpfnWndProc = windowProc;
    cls.hInstance = instance;
    cls.lpszClassName = L"EvanescoTestWindow";
    if (!RegisterClassW(&cls)) {
        return 1;
    }
    HWND first = CreateWindowExW(
        0,
        cls.lpszClassName,
        L"Evanesco target one",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        100,
        100,
        300,
        200,
        nullptr,
        nullptr,
        instance,
        nullptr
    );
    HWND second = CreateWindowExW(
        0,
        cls.lpszClassName,
        L"Evanesco target two",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        450,
        100,
        300,
        200,
        nullptr,
        nullptr,
        instance,
        nullptr
    );
    HWND hidden = CreateWindowExW(
        0, cls.lpszClassName, L"Hidden helper", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, nullptr, nullptr, instance, nullptr
    );
    if (!first || !second || !hidden) {
        return 2;
    }
    std::printf("%lu %p %p\n", static_cast<unsigned long>(GetCurrentProcessId()), first, second);
    std::fflush(stdout);
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return 0;
}
