#pragma once
#include <windows.h>
#include <objbase.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

using Json = winrt::Windows::Data::Json::JsonObject;
inline std::wstring newId() {
    GUID id{};
    winrt::check_hresult(CoCreateGuid(&id));
    wchar_t text[40]{};
    StringFromGUID2(id, text, 40);
    return std::wstring(text + 1, 36);
}
bool unlocked();
RECT windowBounds(HWND window);
struct Window {
    uint32_t id = 0;
    DWORD pid = 0;
    std::wstring app, title;
    int width = 0, height = 0;
    HWND hwnd() const { return reinterpret_cast<HWND>(static_cast<uintptr_t>(id)); }
    Json describe() const;
};
std::vector<Window> listWindows();
Window pickWindow(bool agent);
Window selectWindow(const std::wstring &query);
bool matchApp(const Window &window, const std::wstring &query);

struct Blur {
    double x, y, w, h;
};
struct Settings {
    Window window;
    bool demo = false, display = false, agent = false, pointer = true;
    int fps = 60;
    double duration = 0;
    std::wstring theme = L"blood", res = L"1080p", codec = L"h264", audio = L"none";
    std::filesystem::path out;
    std::vector<Blur> blur;
};
struct Control {
    std::atomic<bool> stop{false}, started{false};
    uint32_t windowId = 0; // published by the first store to started
    std::mutex lock;
    struct Cue {
        double x, y;
        bool click;
    };
    std::vector<Cue> cues;
};
extern std::atomic<bool> interrupted;
void validate(Settings &settings); // resolves output path, throws on invalid options, including collisions
Json record(Settings settings, Control &control); // caller initializes MTA. Throws on failure.
int runMcp(const std::vector<std::wstring> &args);
