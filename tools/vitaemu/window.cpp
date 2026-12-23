#include "window.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

using Clock = std::chrono::steady_clock;

struct Window::State {
    std::thread thread;
    HWND window = nullptr;
    std::atomic<bool> closed = false;
    std::mutex lock;  // for the two below
    unsigned width = 960, height = 544;
    std::vector<std::uint32_t> pixels;
    Clock::time_point shown{};

    void paint(HDC to, const RECT& area) {
        const std::lock_guard hold(lock);
        // As large as it fits, in its own proportions.
        const int w = area.right, h = area.bottom;
        const double scale = std::min(double(w) / width, double(h) / height);
        const int pw = static_cast<int>(width * scale), ph = static_cast<int>(height * scale), x = (w - pw) / 2, y = (h - ph) / 2;
        const HBRUSH black = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
        for (const RECT& edge : {RECT{0, 0, w, y}, RECT{0, y + ph, w, h}, RECT{0, y, x, y + ph}, RECT{x + pw, y, w, y + ph}})
            FillRect(to, &edge, black);
        if (pixels.empty()) {
            const RECT all{x, y, x + pw, y + ph};
            FillRect(to, &all, black);
            return;
        }
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof info.bmiHeader;
        info.bmiHeader.biWidth = static_cast<LONG>(width);
        info.bmiHeader.biHeight = -static_cast<LONG>(height);
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        SetStretchBltMode(to, HALFTONE);
        StretchDIBits(to, x, y, pw, ph, 0, 0, static_cast<int>(width), static_cast<int>(height), pixels.data(), &info, DIB_RGB_COLORS, SRCCOPY);
    }

    static LRESULT CALLBACK handle(HWND window, UINT message, WPARAM w, LPARAM l) {
        auto* self = reinterpret_cast<State*>(GetWindowLongPtrA(window, GWLP_USERDATA));
        switch (message) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            const HDC to = BeginPaint(window, &ps);
            RECT area;
            GetClientRect(window, &area);
            if (self)
                self->paint(to, area);
            EndPaint(window, &ps);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_CLOSE:
            if (self)
                self->closed = true;
            DestroyWindow(window);
            return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
        default: return DefWindowProcA(window, message, w, l);
        }
    }
};

Window::Window() : state_(std::make_unique<State>()) {
    std::promise<bool> opened;
    std::future<bool> result = opened.get_future();
    state_->thread = std::thread([s = state_.get(), opened = std::move(opened)]() mutable {
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        WNDCLASSA kind{};
        kind.lpfnWndProc = State::handle;
        kind.hInstance = GetModuleHandleA(nullptr);
        kind.hCursor = LoadCursorA(nullptr, MAKEINTRESOURCEA(32512));
        kind.lpszClassName = "VitaEMU";
        RegisterClassA(&kind);
        RECT area{0, 0, 960, 544};
        AdjustWindowRect(&area, WS_OVERLAPPEDWINDOW, FALSE);
        s->window = CreateWindowExA(0, "VitaEMU", "VitaEMU", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, area.right - area.left,
                                    area.bottom - area.top, nullptr, nullptr, kind.hInstance, nullptr);
        if (s->window) {
            SetWindowLongPtrA(s->window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(s));
            ShowWindow(s->window, SW_SHOWNORMAL);
        }
        opened.set_value(s->window != nullptr);
        MSG message;
        while (s->window && GetMessageA(&message, nullptr, 0, 0) > 0)
            DispatchMessageA(&message);
    });
    if (!result.get()) {
        state_->thread.join();
        throw std::runtime_error("no window could be opened");
    }
}

Window::~Window() {
    if (!state_->closed)
        PostMessageA(state_->window, WM_CLOSE, 0, 0);
    state_->thread.join();
}

void Window::show(const vitaemu::Picture& picture) {
    {
        const std::lock_guard hold(state_->lock);
        state_->width = picture.width;
        state_->height = picture.height;
        state_->pixels.resize(picture.pixels.size());
        for (std::size_t i = 0; i < picture.pixels.size(); i++) {
            const std::uint32_t p = picture.pixels[i];  // red is the low byte; Windows wants blue there
            state_->pixels[i] = (p & 0xFF00) | (p & 0xFF) << 16 | (p >> 16 & 0xFF);
        }
        state_->shown = Clock::now();
    }
    if (!state_->closed)
        InvalidateRect(state_->window, nullptr, FALSE);
}

bool Window::wants_more() const { return !state_->closed && Clock::now() - state_->shown >= std::chrono::microseconds(16600); }
bool Window::closed() const { return state_->closed; }

#else

struct Window::State {};
Window::Window() { throw std::runtime_error("there is no window on this system yet; use --picture"); }
Window::~Window() = default;
void Window::show(const vitaemu::Picture&) {}
bool Window::wants_more() const { return false; }
bool Window::closed() const { return false; }

#endif
