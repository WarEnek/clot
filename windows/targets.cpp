#include "clot.h"
#include <dwmapi.h>
#include <algorithm>

using winrt::Windows::Data::Json::JsonValue;

bool unlocked() {
    HDESK desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!desktop) return false;
    wchar_t name[128]{};
    DWORD needed = 0;
    bool available = GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof(name), &needed) &&
                     _wcsicmp(name, L"Winlogon") != 0;
    CloseDesktop(desktop);
    return available;
}

RECT windowBounds(HWND window) {
    RECT r{};
    if (!window) {
        r.right = GetSystemMetrics(SM_CXSCREEN);
        r.bottom = GetSystemMetrics(SM_CYSCREEN);
    } else if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) {
        GetWindowRect(window, &r);
    }
    return r;
}

static std::wstring oneLine(std::wstring s) {
    for (auto &c : s)
        if (c < 32 || (c >= 127 && c <= 159) || (c >= 0x2028 && c <= 0x202e)) c = L' ';
    if (!s.empty() && IS_HIGH_SURROGATE(s.back())) s.pop_back();
    return s;
}

static BOOL CALLBACK collect(HWND h, LPARAM context) {
    if (h == GetShellWindow() || !IsWindowVisible(h) || IsIconic(h) ||
        (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW))
        return TRUE;
    DWORD cloaked = 0;
    DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    if (cloaked) return TRUE;
    Window w;
    GetWindowThreadProcessId(h, &w.pid);
    if (!w.pid || w.pid == GetCurrentProcessId()) return TRUE;
    RECT r = windowBounds(h);
    w.width = r.right - r.left;
    w.height = r.bottom - r.top;
    if (w.width < 32 || w.height < 32) return TRUE;
    wchar_t title[241]{};
    if (!GetWindowTextW(h, title, 241)) return TRUE;
    w.title = oneLine(title);
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, w.pid);
    if (proc) {
        wchar_t name[2048]{};
        DWORD length = 2048;
        if (QueryFullProcessImageNameW(proc, 0, name, &length))
            w.app = oneLine(std::filesystem::path(name).stem().wstring());
        CloseHandle(proc);
    }
    w.id = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(h));
    reinterpret_cast<std::vector<Window> *>(context)->push_back(std::move(w));
    return TRUE;
}

std::vector<Window> listWindows() {
    if (!unlocked()) throw std::runtime_error("Unlock Windows before choosing a window.");
    std::vector<Window> windows;
    EnumWindows(collect, reinterpret_cast<LPARAM>(&windows));
    return windows;
}

Json Window::describe() const {
    Json j;
    j.SetNamedValue(L"window_id", JsonValue::CreateNumberValue(id));
    j.SetNamedValue(L"app", JsonValue::CreateStringValue(app));
    j.SetNamedValue(L"title", JsonValue::CreateStringValue(title));
    j.SetNamedValue(L"width", JsonValue::CreateNumberValue(width));
    j.SetNamedValue(L"height", JsonValue::CreateNumberValue(height));
    return j;
}

bool matchApp(const Window &w, const std::wstring &query) {
    return !w.app.empty() &&
           (!_wcsicmp(w.app.c_str(), query.c_str()) || !_wcsicmp((w.app + L".exe").c_str(), query.c_str()));
}

Window selectWindow(const std::wstring &query) {
    if (query.empty()) return pickWindow(false);
    auto windows = listWindows();
    if (query.find_first_not_of(L"0123456789") == query.npos) {
        auto id = _wcstoui64(query.c_str(), nullptr, 10);
        for (const auto &w : windows)
            if (id == w.id) return w;
    } else {
        auto contains = [&](const std::wstring &text) {
            return FindNLSStringEx(LOCALE_NAME_USER_DEFAULT, FIND_FROMSTART | NORM_IGNORECASE, text.c_str(),
                                   -1, query.c_str(), -1, nullptr, nullptr, nullptr, 0) >= 0;
        };
        for (int pass = 0; pass < 2; ++pass) {
            Window hit;
            for (const auto &w : windows) {
                bool match = pass ? contains(w.app) || contains(w.title)
                                  : matchApp(w, query) || !_wcsicmp(w.title.c_str(), query.c_str());
                if (!match) continue;
                if (hit.id)
                    throw std::runtime_error("Several windows match. Run clot windows and pass one ID.");
                hit = w;
            }
            if (hit.id) return hit;
        }
    }
    throw std::runtime_error("No matching window. Run clot windows for current IDs.");
}

struct Choices {
    const std::vector<Window> &windows;
    bool agent;
};

static INT_PTR CALLBACK picker(HWND dialog, UINT msg, WPARAM key, LPARAM data) {
    if (msg == WM_INITDIALOG) {
        auto &choices = *reinterpret_cast<Choices *>(data);
        bool ru = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN;
        SetDlgItemTextW(
            dialog, 102,
            choices.agent ? (ru ? L"Разрешить агенту одну запись выбранного окна в течение 5 минут. "
                                  L"Длительность до 10 минут. Агент может включить звук и микрофон."
                                : L"Allow an agent one recording within 5 minutes, lasting up to 10 minutes. "
                                  L"The agent can request app audio and microphone.")
                          : (ru ? L"Выберите окно для записи. Чтобы сохранить MP4, нажмите «Стоп» или Ctrl+C."
                                : L"Choose a window. Click Stop or press Ctrl+C to save your MP4."));
        SetDlgItemTextW(dialog, IDOK,
                        choices.agent ? (ru ? L"Разрешить" : L"Allow") : (ru ? L"Запись" : L"Record"));
        if (ru) SetDlgItemTextW(dialog, IDCANCEL, L"Отмена");
        HWND list = GetDlgItem(dialog, 103);
        if (!list) {
            EndDialog(dialog, -2);
            return TRUE;
        }
        for (const auto &w : choices.windows) {
            std::wstring label = w.app + L"   ·   " + w.title;
            auto row = SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
            if (row < 0 || SendMessageW(list, LB_SETITEMDATA, row, w.id) == LB_ERR) {
                EndDialog(dialog, -2);
                return TRUE;
            }
        }
        EnableWindow(GetDlgItem(dialog, IDOK), FALSE);
        SetTimer(dialog, 1, 100, nullptr);
        return TRUE;
    }
    if (msg == WM_CLOSE || (msg == WM_TIMER && interrupted) ||
        (msg == WM_COMMAND && LOWORD(key) == IDCANCEL)) {
        EndDialog(dialog, 0);
        return TRUE;
    }
    if (msg == WM_COMMAND) {
        int index = int(SendDlgItemMessageW(dialog, 103, LB_GETCURSEL, 0, 0));
        if (LOWORD(key) == 103) EnableWindow(GetDlgItem(dialog, IDOK), index >= 0);
        if (index >= 0 && (LOWORD(key) == IDOK || (LOWORD(key) == 103 && HIWORD(key) == LBN_DBLCLK)))
            EndDialog(dialog, SendDlgItemMessageW(dialog, 103, LB_GETITEMDATA, index, 0));
        return TRUE;
    }
    return FALSE;
}

Window pickWindow(bool agent) {
    auto windows = listWindows();
    if (windows.empty()) throw std::runtime_error("No visible windows available.");
    Choices choices{windows, agent};
    auto pick = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101), nullptr, picker,
                                reinterpret_cast<LPARAM>(&choices));
    if (!pick) throw std::runtime_error("Window selection cancelled.");
    for (const auto &w : windows)
        if (pick == w.id) return w;
    throw std::runtime_error("Could not load the window selection.");
}
