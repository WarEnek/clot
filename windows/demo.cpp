#include "demo.h"
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <future>
#include <map>
#include <stdexcept>
#include <thread>

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "ole32.lib")

namespace {
using Microsoft::WRL::ComPtr;
using namespace D2D1;
constexpr int W = 1120, H = 670;
constexpr double pi = 3.141592653589793, cues[] = {1.30, 4.08, 7.04};
constexpr unsigned black = 0x080809, white = 0xffffff, light = 0xe2e2e4, red = 0xe51a31;

double ease(double t) {
    t = std::clamp(t, 0., 1.);
    return t * t * (3 - 2 * t);
}

// Same parametric curves and depth-sorted ribs as the AppKit studio in src/demo.m.
struct V3 {
    double x, y, z;
};
V3 curve(int i, double a) {
    if (i == 1)
        return {.248 * (sin(a) + 2 * sin(2 * a)), .248 * (cos(a) - 2 * cos(2 * a)), -.34 * sin(3 * a)};
    double r = .58 + .135 * cos(3 * a);
    if (i == 2) return {r * cos(a), r * sin(a), .29 * sin(5 * a)};
    return {.65 * cos(a), .65 * sin(a), .24 * sin(2 * a)};
}

V3 project(double a, double t) {
    V3 p = curve(0, a), q = curve(1, a);
    double blend = ease((t - cues[0]) / .67);
    double x = p.x + (q.x - p.x) * blend, y = p.y + (q.y - p.y) * blend, z = p.z + (q.z - p.z) * blend;
    double pitch = .42 + .31 * sin(.95 * t + .54), roll = .39 * t - .65;
    double v = y * cos(pitch) - z * sin(pitch);
    return {x * cos(roll) - v * sin(roll), x * sin(roll) + v * cos(roll), y * sin(pitch) + z * cos(pitch)};
}

void check(HRESULT hr) {
    if (FAILED(hr)) throw std::runtime_error("Cannot render Forma with Direct2D.");
}

class Studio {
    ComPtr<ID2D1Factory> factory;
    ComPtr<IDWriteFactory> type;
    ComPtr<ID2D1HwndRenderTarget> canvas;
    ComPtr<ID2D1SolidColorBrush> brush;
    std::map<int, ComPtr<IDWriteTextFormat>> fonts;
    ID2D1Brush *ink(unsigned rgb) {
        brush->SetColor(ColorF(rgb));
        return brush.Get();
    }
    void box(float x, float y, float w, float h, float r, unsigned color) {
        if (w <= 0) return;
        auto rect = RectF(x, y, x + w, y + h);
        if (r)
            canvas->FillRoundedRectangle(RoundedRect(rect, r, r), ink(color));
        else
            canvas->FillRectangle(rect, ink(color));
    }
    void line(float x, float y, float u, float v, float width, unsigned color) {
        canvas->DrawLine(Point2F(x, y), Point2F(u, v), ink(color), width);
    }
    void label(const wchar_t *s, float x, float y, int size, unsigned color, bool mono = false) {
        auto &font = fonts[mono ? -size : size];
        if (!font) {
            auto weight = mono         ? DWRITE_FONT_WEIGHT_NORMAL
                          : size >= 22 ? DWRITE_FONT_WEIGHT_BOLD
                                       : DWRITE_FONT_WEIGHT_SEMI_BOLD;
            check(type->CreateTextFormat(mono ? L"Consolas" : L"Segoe UI", nullptr, weight,
                                         DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, float(size),
                                         L"en-us", &font));
        }
        canvas->DrawText(s, UINT32(wcslen(s)), font.Get(), RectF(x, y, x + 300, y + 50), ink(color));
    }
    void sculpture(double t, double width, double expand) {
        struct Rib {
            V3 p;
            double angle, radius, ratio;
        };
        constexpr int count = 144;
        Rib ribs[count];
        double top = 10, bottom = -10, left = 10, right = -10;
        for (int i = 0; i < count; i++) {
            double a = 2 * pi * i / count;
            V3 p = project(a, t), q = project(a + .001, t);
            double x = q.x - p.x, y = q.y - p.y, z = q.z - p.z;
            double angle = atan2(y, x) + pi / 2;
            double r = (.201 + .032 * cos(3 * a + t * 1.6)) * (1 + .11 * p.z);
            double ratio = fmax(.04, fabs(z) / sqrt(x * x + y * y + z * z));
            ribs[i] = {p, angle, r, ratio};
            double u = sin(angle), v = cos(angle);
            double h = r * hypot(u, v * ratio), w = r * hypot(v, u * ratio);
            top = fmin(top, p.y - h);
            bottom = fmax(bottom, p.y + h);
            left = fmin(left, p.x - w);
            right = fmax(right, p.x + w);
        }
        std::sort(ribs, ribs + count, [](const Rib &a, const Rib &b) { return a.p.z < b.p.z; });
        double size = fmin(264 + 15 * expand, (447 - 48 * expand) / (bottom - top));
        size = fmin(size, (620 - 110 * expand) / (right - left));
        double cx = width * .5 - size * (left + right) * .5,
               cy = 358 - 23 * expand - size * (bottom + top) * .5;
        for (auto &rib : ribs) {
            auto center = Point2F(float(cx + size * rib.p.x), float(cy + size * rib.p.y));
            canvas->SetTransform(Matrix3x2F::Rotation(float(rib.angle * 180 / pi), center));
            auto oval = Ellipse(center, float(size * rib.radius), float(size * rib.radius * rib.ratio));
            canvas->FillEllipse(oval, ink(0));
            canvas->DrawEllipse(oval, ink(t < cues[1] ? red : white), 1.9f);
        }
        canvas->SetTransform(Matrix3x2F::Identity());
    }
    void slider(const wchar_t *name, const wchar_t *value, float y, float fraction) {
        label(name, 805, y, 16, black);
        label(value, 1038, y + 1, 14, 0x606064, true);
        float pos = 270 * fraction;
        box(806, y + 37, 270, 4, 2, light);
        box(806, y + 37, pos, 4, 2, black);
        box(798 + pos, y + 31, 16, 16, 8, black);
        box(802 + pos, y + 35, 8, 8, 4, white);
    }
    void inspector(double t, float expand) {
        canvas->SetTransform(Matrix3x2F::Translation(350 * expand, 0));
        label(L"Geometry", 803, 90, 27, black);
        label(L"Form", 805, 146, 16, black);
        const wchar_t *names[] = {L"Orbit", L"Knot", L"Bloom"};
        for (int i = 0; i < 3; i++) {
            float x = 804.f + 96 * i;
            bool active = i == int(t >= cues[0]);
            unsigned color = active ? white : black;
            box(x, 182, 86, 80, 11, active ? black : light);
            if (!active) box(x + 1, 183, 84, 78, 10, white);
            V3 p = curve(i, 0);
            for (int j = 1; j <= 120; ++j) {
                V3 q = curve(i, j * pi / 60);
                line(x + 43 + float(p.x * 23), 211 + float(p.y * 23), x + 43 + float(q.x * 23),
                     211 + float(q.y * 23), 2.2f, color);
                p = q;
            }
            label(names[i], x + (i == 2 ? 23 : 27), 233, 13, color);
        }
        slider(L"Segments", L"144", 294, .70f);
        slider(L"Rotation", L"360\u00b0", 359, .44f);
        label(L"Ink", 805, 415, 16, black);
        const unsigned colors[] = {red, light, 0xa6a6aa, black};
        for (int i = 0; i < 4; i++) {
            float x = 804.f + 55 * i;
            if (i == int(t >= cues[1])) {
                box(x, 444, 42, 42, 21, black);
                box(x + 2, 446, 38, 38, 19, white);
            }
            box(x + 5, 449, 32, 32, 16, colors[i]);
            if (i == 1) box(x + 6, 450, 30, 30, 15, white);
        }
        box(804, 512, 276, 1, 0, light);
        label(L"Motion", 803, 537, 22, black);
        box(1036, 541, 43, 25, 13, black);
        box(1057, 544, 19, 19, 9, white);
        slider(L"Speed", L"1.0\u00d7", 586, .51f);
        canvas->SetTransform(Matrix3x2F::Identity());
    }

  public:
    explicit Studio(HWND hwnd) {
        check(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf()));
        check(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                  reinterpret_cast<IUnknown **>(type.GetAddressOf())));
        check(factory->CreateHwndRenderTarget(
            RenderTargetProperties(),
            HwndRenderTargetProperties(hwnd, SizeU(W, H), D2D1_PRESENT_OPTIONS_IMMEDIATELY), &canvas));
        canvas->SetDpi(96, 96);
        canvas->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        check(canvas->CreateSolidColorBrush(ColorF(black), &brush));
    }
    void draw(double t) {
        canvas->BeginDraw();
        canvas->Clear(ColorF(white));
        for (int i = 0; i < 3; i++) {
            box(23.f + 20 * i, 25, 12, 12, 6, 0xd0d0d3);
            line(123.f + i * 7, 41, 134.f + i * 7, 20, 4, black);
        }
        line(98, 20, 98, 42, 1, light);
        label(L"Forma", 160, 15, 22, black);
        label(L"Kinetic study", 492, 19, 16, black);
        line(609, 29, 614, 34, 1.6f, 0x68686e);
        line(614, 34, 619, 29, 1.6f, 0x68686e);
        box(987, 13, 111, 36, 18, black);
        label(L"Export", 1007, 20, 15, white);
        line(1067, 36, 1077, 26, 1.7f, white);
        line(1068, 26, 1077, 26, 1.7f, white);
        line(1077, 26, 1077, 35, 1.7f, white);
        box(0, 62, W, 1, 0, light);
        float expand = float(ease((t - cues[2]) / .55));
        if (expand < 1) inspector(t, expand);
        float width = 770 + 350 * expand;
        box(0, 63, width, 607, 0, 0);
        for (float y = 103; y < 634; y += 26)
            for (float x = 36; x < width - 30; x += 26)
                box(x, y, 1.2f, 1.2f, 0, 0x2b2b2b);
        sculpture(t, width, expand);
        label(t < cues[0] ? L"01  /  ORBIT" : L"02  /  KNOT", 35, 102, 14, white, true);
        float x = width - 53;
        box(x - 20, 315, 40, 40, 10, 0x242426);
        for (float i : {-1.f, 1.f}) {
            line(x + i * 7, 335 - i * 7, x + i * 7, 335 - i, 1.6f, white);
            line(x + i * 7, 335 - i * 7, x + i, 335 - i * 7, 1.6f, white);
        }
        line(x - 7, 342, x + 7, 328, 1.6f, white);
        box(35, 608, 4, 15, 1, white);
        box(43, 608, 4, 15, 1, white);
        float progress = (width - 218) * float(fmod(t / 10, 1));
        box(68, 614, width - 218, 3, 1, 0x414143);
        box(68, 614, progress, 3, 1, white);
        box(63 + progress, 610, 11, 11, 6, white);
        int f = int(t * 60) % 600;
        wchar_t clock[16];
        swprintf_s(clock, L"00:%02d:%02d", f / 60, f % 60);
        label(clock, width - 119, 605, 16, white, true);
        check(canvas->EndDraw());
    }
};

LRESULT CALLBACK procedure(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace

struct Demo::State {
    std::atomic<HWND> hwnd{nullptr};
    std::atomic<double> time{0};
    std::atomic<bool> pending{false};
    std::thread ui;

    void run(std::promise<void> ready) {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        bool shown = false;
        try {
            check(com);
            WNDCLASSW wc{};
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpfnWndProc = procedure;
            wc.lpszClassName = L"ClotForma";
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
                throw std::runtime_error("Could not register the Forma window.");
            // On Windows 10, CreateForWindow rejects a non-activating popup
            // unless it is explicitly eligible for the taskbar.
            HWND w = CreateWindowExW(WS_EX_APPWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"Forma", WS_POPUP,
                                     32, 48, W, H, nullptr, nullptr, wc.hInstance, nullptr);
            if (!w) throw std::runtime_error("Could not open the Forma window.");
            hwnd = w;
            Studio studio(w);
            ShowWindow(w, SW_SHOWNOACTIVATE);
            UpdateWindow(w);
            studio.draw(0);
            ready.set_value();
            shown = true;
            MSG msg{};
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                if (msg.message == WM_APP && msg.hwnd == w) {
                    pending = false;
                    studio.draw(time.load());
                } else {
                    DispatchMessageW(&msg);
                }
            }
        } catch (...) {
            if (!shown) ready.set_exception(std::current_exception());
        }
        if (auto w = hwnd.exchange(nullptr); w && IsWindow(w)) DestroyWindow(w);
        if (SUCCEEDED(com)) CoUninitialize();
    }
};

Demo::Demo() : state(std::make_unique<State>()) {
    std::promise<void> ready;
    auto result = ready.get_future();
    state->ui = std::thread(&State::run, state.get(), std::move(ready));
    try {
        result.get();
    } catch (...) {
        state->ui.join();
        throw;
    }
}

Demo::~Demo() {
    if (auto w = window()) PostMessageW(w, WM_CLOSE, 0, 0);
    state->ui.join();
}

HWND Demo::window() const {
    return state->hwnd.load();
}

void Demo::tick(double t, float &x, float &y, bool &click) {
    double a = ease((t - .39) / .84), b = ease((t - 3.23) / .77), c = ease((t - 5.92) / 1.04),
           d = ease((t - 8.32) / .97);
    x = float((451 + 493 * a - 64 * b - 163 * c + 157 * d) / W);
    y = float((371 - 148 * a - 72 * sin(pi * a) + 242 * b + 13 * sin(pi * b) - 130 * c + 44 * sin(pi * c) -
               80 * d) /
              H);
    click = nextClick < 3 && t >= cues[nextClick];
    while (nextClick < 3 && t >= cues[nextClick])
        ++nextClick;
    // Coalesce late paint requests rather than letting the studio lag behind the recording clock.
    state->time = t;
    HWND w = window();
    if (!w || (!state->pending.exchange(true) && !PostMessageW(w, WM_APP, 0, 0)))
        throw std::runtime_error("Forma window closed.");
}
