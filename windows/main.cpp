#include "movie.h"
#include "clot_version.h"
#include <mfapi.h>
#include <algorithm>
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#include <set>
#include <sstream>

namespace fs = std::filesystem;
using winrt::to_hstring;
using winrt::to_string;
using winrt::Windows::Data::Json::JsonArray;
using winrt::Windows::Data::Json::JsonValue;

StopSignal interrupted;

static BOOL WINAPI ctrl(DWORD event) {
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT) return FALSE;
    interrupted.request();
    return TRUE;
}

static constexpr auto help = "clot " CLOT_VERSION R"( for Windows 10/11 x64

  clot doctor                     Check capture, codecs and audio devices
  clot windows                    List visible windows with numeric IDs
  clot record                     Choose a window locally
  clot record --window NAME_OR_ID Record by process, title or window ID
  clot record --display           Capture the entire primary monitor
  clot demo                       Record Forma (10 seconds by default)
  clot mcp                        Start the local MCP server on stdio

  --duration SEC    0.1 to 86400, or press Ctrl+C or Stop to finish
  --out FILE.mp4    New file, defaults to clot-DATE-TIME-ID.mp4
  --fps N           1 to 60 (default 60)
  --res MODE        1080p (default) or 4k
  --codec NAME      h264 (default) or hevc
  --theme NAME      blood (default), minimal or macos
  --blur x,y,w,h    Fractions of source bounds, repeat up to 8 times
  --no-pointer      Hide pointer, click ring and zoom (record only)
  --audio [MODE]    none (default), system (bare --audio), mic or both
  --mic             Same as --audio=mic
  --json            Machine-readable results
  -V, --version     Print the version
  -h, --help        Show this help

  mcp [--allow-window ID | --allow-app NAME] [--output-dir DIR]
)";

static void print(const std::wstring &s, FILE *file = stdout) {
    auto h = GetStdHandle(file == stdout ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
    DWORD mode;
    if (GetConsoleMode(h, &mode))
        WriteConsoleW(h, s.data(), DWORD(s.size()), nullptr, nullptr);
    else {
        auto bytes = to_string(s);
        fwrite(bytes.data(), 1, bytes.size(), file);
        fflush(file);
    }
}

static void emit(const Json &j) {
    print(std::wstring(j.Stringify()) + L"\n");
}

void validate(Settings &s) {
    if (s.fps < 1 || s.fps > 60) throw std::runtime_error("Expected fps in 1..60.");
    if (s.duration != 0 && !(s.duration >= .1 && s.duration <= (s.agent ? 600 : 86400)))
        throw std::runtime_error("Invalid recording duration.");
    if (s.res != L"1080p" && s.res != L"4k") throw std::runtime_error("Resolution must be 1080p or 4k.");
    if (s.theme != L"blood" && s.theme != L"minimal" && s.theme != L"macos")
        throw std::runtime_error("Theme must be blood, minimal or macos.");
    if (s.codec != L"h264" && s.codec != L"hevc") throw std::runtime_error("Codec must be h264 or hevc.");
    if (s.audio != L"none" && s.audio != L"system" && s.audio != L"mic" && s.audio != L"both")
        throw std::runtime_error("Audio must be none, system, mic or both.");
    if (s.blur.size() > 8) throw std::runtime_error("Too many blur regions.");
    if (s.agent && (s.display || (!s.demo && !s.window.id)))
        throw std::runtime_error("An approved window is required.");
    if (s.out.empty() || s.out.filename().empty()) {
        SYSTEMTIME t{};
        GetLocalTime(&t);
        wchar_t name[80];
        swprintf_s(name, L"clot-%04d%02d%02d-%02d%02d%02d-%.6s.mp4", t.wYear, t.wMonth, t.wDay, t.wHour,
                   t.wMinute, t.wSecond, newId().c_str());
        s.out /= name;
    }
    s.out = fs::absolute(s.out);
    if (_wcsicmp(s.out.extension().c_str(), L".mp4") ||
        s.out.filename().native().find_first_of(L"<>:\"|?*") != std::wstring::npos)
        throw std::runtime_error("Choose a new filename ending in .mp4.");
    if (!fs::is_directory(s.out.parent_path()))
        throw std::runtime_error("Output directory must already exist.");
    if (GetFileAttributesW(s.out.c_str()) != INVALID_FILE_ATTRIBUTES ||
        GetLastError() != ERROR_FILE_NOT_FOUND)
        throw std::runtime_error("Output already exists or is inaccessible. Choose another .mp4 file.");
}

static int doctor(bool json) {
    bool capture = captureSupported(), ready = unlocked(), mic = hasMicrophone();
    bool hw264 = hasEncoder(false, true), hw265 = hasEncoder(true, true);
    bool h264 = hw264 || hasEncoder(false, false), hevc = hw265 || hasEncoder(true, false);
    if (json) {
        Json j;
        auto flag = [&](auto key, bool value) { j.SetNamedValue(key, JsonValue::CreateBooleanValue(value)); };
        flag(L"screen_recording", capture);
        flag(L"unlocked", ready);
        flag(L"hardware_h264", hw264);
        flag(L"hardware_hevc", hw265);
        flag(L"h264", h264);
        flag(L"hevc", hevc);
        j.SetNamedValue(L"microphone", JsonValue::CreateStringValue(mic ? L"available" : L"unavailable"));
        emit(j);
    } else {
        printf("Windows Graphics Capture  %s\nDesktop                   %s\nH.264                     "
               "%s\nHEVC                      %s\nMicrophone device         %s\n",
               capture ? "available" : "unavailable", ready ? "unlocked" : "locked",
               hw264  ? "hardware available"
               : h264 ? "software available"
                      : "unavailable",
               hw265  ? "hardware available"
               : hevc ? "software available"
                      : "unavailable",
               mic ? "available" : "unavailable");
    }
    return capture && ready && h264 ? 0 : 1;
}

static double number(const std::wstring &value, const char *error) {
    wchar_t *end = nullptr;
    double v = wcstod(value.c_str(), &end);
    if (!std::isfinite(v) || end == value.c_str() || *end) throw std::invalid_argument(error);
    return v;
}

static Blur rectangle(const std::wstring &s) {
    const char *error = "--blur requires x,y,w,h inside 0..1 with positive dimensions.";
    std::wistringstream stream(s);
    std::wstring item;
    Blur b{};
    for (auto v : {&b.x, &b.y, &b.w, &b.h}) {
        if (!std::getline(stream, item, L',')) throw std::invalid_argument(error);
        item.erase(item.find_last_not_of(L" \t\r\n") + 1);
        *v = number(item, error);
    }
    if (!stream.eof() || !b.valid()) throw std::invalid_argument(error);
    return b;
}

static int execute(std::vector<std::wstring> args, bool &json, bool interactive) {
    if (interactive) args.push_back(L"record");
    if (args.empty() || args.front() == L"help" ||
        std::find(args.begin(), args.end(), L"--help") != args.end() ||
        std::find(args.begin(), args.end(), L"-h") != args.end()) {
        puts(help);
        return 0;
    }
    std::wstring command = args.front();
    if (command == L"--version" || command == L"-V") {
        puts("clot " CLOT_VERSION);
        return 0;
    }
    if (command == L"mcp") return runMcp({args.begin() + 1, args.end()});
    Settings s;
    s.demo = command == L"demo";
    if (s.demo) s.duration = 10;
    bool movie = command == L"record" || s.demo;
    if (!movie && command != L"doctor" && command != L"windows")
        throw std::invalid_argument("Unknown command.");
    std::set<std::wstring> seen;
    std::wstring query;
    for (size_t i = 1; i < args.size(); ++i) {
        auto raw = args[i];
        auto opt = (raw == L"--mic" || raw.rfind(L"--audio=", 0) == 0) ? L"--audio" : raw;
        auto value = [&]() -> const std::wstring & {
            if (++i == args.size() || args[i].empty() || args[i].rfind(L"--", 0) == 0)
                throw std::invalid_argument(to_string(opt) + " needs a value");
            return args[i];
        };
        if (opt != L"--blur" && !seen.insert(opt).second)
            throw std::invalid_argument("Duplicate " + to_string(opt));
        if (opt == L"--json")
            json = true;
        else if (!movie)
            throw std::invalid_argument("Unexpected option " + to_string(opt));
        else if (!s.demo && opt == L"--window")
            query = value();
        else if (!s.demo && opt == L"--display")
            s.display = true;
        else if (!s.demo && opt == L"--no-pointer")
            s.pointer = false;
        else if (opt == L"--theme")
            s.theme = value();
        else if (opt == L"--res")
            s.res = value();
        else if (opt == L"--codec")
            s.codec = value();
        else if (opt == L"--out") {
            s.out = value();
            if (s.out.filename().empty()) throw std::invalid_argument("--out needs a filename.");
        } else if (opt == L"--fps") {
            auto n = value();
            auto fps = n.find_first_not_of(L"0123456789") == n.npos ? wcstoul(n.c_str(), nullptr, 10) : 0;
            if (fps < 1 || fps > 60) throw std::invalid_argument("Expected 1-60 for --fps.");
            s.fps = int(fps);
        } else if (opt == L"--duration") {
            s.duration = number(value(), "Invalid --duration.");
            if (s.duration < .1 || s.duration > 86400)
                throw std::invalid_argument("Duration must be 0.1-86400 seconds.");
        } else if (opt == L"--audio") {
            if (raw == L"--mic")
                s.audio = L"mic";
            else if (raw != L"--audio")
                s.audio = raw.substr(8);
            else if (i + 1 == args.size() || args[i + 1].rfind(L"--", 0) == 0)
                s.audio = L"system";
            else
                s.audio = value();
            if (s.audio != L"none" && s.audio != L"mic" && s.audio != L"system" && s.audio != L"both")
                throw std::invalid_argument("Invalid --audio mode.");
        } else if (opt == L"--blur") {
            if (s.blur.size() == 8) throw std::invalid_argument("At most 8 --blur regions are allowed.");
            s.blur.push_back(rectangle(value()));
        } else
            throw std::invalid_argument("Unexpected option " + to_string(opt));
    }
    if (command == L"doctor") return doctor(json);
    if (command == L"windows") {
        JsonArray rows;
        for (const auto &w : listWindows()) {
            if (json)
                rows.Append(w.describe());
            else
                print(std::to_wstring(w.id) + L"\t" + w.app + L"\t" + w.title + L"\n");
        }
        if (json) {
            Json j;
            j.SetNamedValue(L"windows", rows);
            emit(j);
        }
        return 0;
    }
    if (s.display && !query.empty()) throw std::invalid_argument("Choose either --window or --display.");
    validate(s);
    if (!s.demo && !s.display) s.window = selectWindow(query);
    if (!json) print(L"Recording to " + s.out.native() + L"\nPress Ctrl+C or Stop to save.\n", stderr);
    Control control;
    auto result = record(s, control);
    if (json)
        emit(result);
    else {
        std::wstring message = std::wstring(result.GetNamedString(L"path")) + L"\n";
        if (result.HasKey(L"warning")) message += std::wstring(result.GetNamedString(L"warning")) + L"\n";
        print(message);
        if (interactive) MessageBoxW(nullptr, message.c_str(), L"clot · MP4", MB_OK | MB_ICONINFORMATION);
    }
    return 0;
}

int wmain(int argc, wchar_t **argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    SetConsoleCtrlHandler(ctrl, TRUE);
    _setmode(_fileno(stdout), _O_BINARY);
    // Double-clicking in Explorer starts a new console. A bare command in
    // an existing shell or with redirected output prints help like Blood.
    DWORD processes[2], mode;
    bool interactive = argc == 1 && GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode) &&
                       GetConsoleProcessList(processes, 2) == 1;
    bool json = false;
    winrt::init_apartment();
    int code = 1;
    auto error = [&](std::wstring message) {
        if (json) {
            Json j;
            j.SetNamedValue(L"error", JsonValue::CreateStringValue(message));
            emit(j);
        } else
            print(L"clot: " + message + L"\n", stderr);
        if (interactive && message != L"Window selection cancelled.")
            MessageBoxW(nullptr, message.c_str(), L"clot", MB_ICONERROR);
    };
    HRESULT init = MFStartup(MF_VERSION);
    try {
        winrt::check_hresult(init);
        code = execute({argv + 1, argv + argc}, json, interactive);
    } catch (const std::invalid_argument &e) {
        fprintf(stderr, "clot: %s\nRun clot --help for usage.\n", e.what());
        code = 2;
    } catch (const winrt::hresult_error &e) {
        wchar_t hex[32];
        swprintf_s(hex, L" (0x%08X)", unsigned(e.code().value));
        error(std::wstring(e.message()) + hex);
    } catch (const std::exception &e) {
        error(to_hstring(e.what()).c_str());
    }
    if (SUCCEEDED(init)) MFShutdown();
    winrt::uninit_apartment();
    return code;
}
