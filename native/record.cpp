#include "pastepin.hpp"
#include "encoder.hpp"
#include "recording_job.hpp"
#include "toolbar.hpp"

#include <commdlg.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>

#include <atomic>
#include <chrono>
#include <cwchar>
#include <filesystem>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace pastepin {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr int frames_per_second = 30;
constexpr int toolbar_width = 320;
constexpr int toolbar_height = 112;
constexpr int saved_height = 166;
constexpr wchar_t controls_class[] = L"PastepinRecordingControls";
constexpr UINT_PTR refresh_timer = 1;
constexpr int system_audio_id = 101;
constexpr int microphone_id = 102;
constexpr int pause_id = 201;
constexpr int stop_id = 202;
constexpr int folder_id = 203;

struct Options {
    CaptureTarget target;
    bool system_audio = false;
    bool microphone = false;
};

#pragma pack(push, 2)
struct OptionsTemplate {
    DLGTEMPLATE dialog{};
    WORD menu = 0;
    WORD class_name = 0;
    WORD title = 0;
    WORD font_size = 9;
    wchar_t font_face[9] = L"Segoe UI";
};
#pragma pack(pop)

const wchar_t* target_name(CaptureTarget target) {
    switch (target) {
    case CaptureTarget::Region:
        return L"录制区域";
    case CaptureTarget::Window:
        return L"录制窗口";
    case CaptureTarget::Display:
        return L"录制显示器";
    }
    return L"录制视频";
}

void dialog_control(HWND dialog, const wchar_t* kind, const wchar_t* text, DWORD style,
    int id, int x, int y, int width, int height) {
    RECT dimensions{x, y, x + width, y + height};
    MapDialogRect(dialog, &dimensions);
    HWND control = CreateWindowExW(0, kind, text, WS_VISIBLE | WS_CHILD | style,
        dimensions.left, dimensions.top, dimensions.right - dimensions.left, dimensions.bottom - dimensions.top,
        dialog, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
    SendMessageW(control, WM_SETFONT, SendMessageW(dialog, WM_GETFONT, 0, 0), TRUE);
}

INT_PTR CALLBACK options_proc(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_INITDIALOG) {
        auto* options = reinterpret_cast<Options*>(lparam);
        SetWindowLongPtrW(dialog, DWLP_USER, lparam);
        SetWindowTextW(dialog, target_name(options->target));
        dialog_control(dialog, L"STATIC", L"录制声音", 0, -1, 10, 8, 160, 12);
        dialog_control(dialog, L"BUTTON", L"系统声音", BS_AUTOCHECKBOX | WS_TABSTOP, system_audio_id, 10, 25, 160, 12);
        dialog_control(dialog, L"BUTTON", L"麦克风", BS_AUTOCHECKBOX | WS_TABSTOP, microphone_id, 10, 41, 160, 12);
        dialog_control(dialog, L"BUTTON", L"继续", BS_DEFPUSHBUTTON | WS_TABSTOP, IDOK, 66, 61, 49, 15);
        dialog_control(dialog, L"BUTTON", L"取消", BS_PUSHBUTTON | WS_TABSTOP, IDCANCEL, 122, 61, 49, 15);
        SendMessageW(dialog, DM_SETDEFID, IDOK, 0);
        return TRUE;
    }
    if (message == WM_COMMAND && LOWORD(wparam) == IDOK) {
        auto* options = reinterpret_cast<Options*>(GetWindowLongPtrW(dialog, DWLP_USER));
        options->system_audio = IsDlgButtonChecked(dialog, system_audio_id) == BST_CHECKED;
        options->microphone = IsDlgButtonChecked(dialog, microphone_id) == BST_CHECKED;
        EndDialog(dialog, IDOK);
        return TRUE;
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wparam) == IDCANCEL)) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

bool ask_options(HINSTANCE instance, Options& options) {
    alignas(DWORD) OptionsTemplate layout;
    layout.dialog.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_CENTER | DS_MODALFRAME | DS_SETFONT;
    layout.dialog.cx = 180;
    layout.dialog.cy = 84;
    auto result = DialogBoxIndirectParamW(instance, &layout.dialog, GetActiveWindow(), options_proc,
        reinterpret_cast<LPARAM>(&options));
    if (result == -1) {
        throw std::runtime_error("无法打开录制选项。");
    }
    return result == IDOK;
}

std::wstring recording_name() {
    SYSTEMTIME date{};
    GetLocalTime(&date);
    wchar_t name[64]{};
    std::swprintf(name, std::size(name), L"Pastepin-%04d%02d%02d-%02d%02d%02d-%03d.mp4",
        date.wYear, date.wMonth, date.wDay, date.wHour, date.wMinute, date.wSecond, date.wMilliseconds);
    return name;
}

std::filesystem::path ask_output(HWND owner) {
    wchar_t filename[32768]{};
    lstrcpynW(filename, recording_name().c_str(), static_cast<int>(std::size(filename)));
    OPENFILENAMEW choice{};
    choice.lStructSize = sizeof(choice);
    choice.hwndOwner = owner;
    choice.lpstrTitle = L"保存录制视频";
    choice.lpstrFilter = L"MP4 视频 (*.mp4)\0*.mp4\0";
    choice.lpstrFile = filename;
    choice.nMaxFile = static_cast<DWORD>(std::size(filename));
    choice.lpstrDefExt = L"mp4";
    choice.Flags = OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
    if (GetSaveFileNameW(&choice)) {
        return filename;
    }
    if (CommDlgExtendedError() != 0) {
        throw std::runtime_error("无法打开保存视频对话框。");
    }
    return {};
}

std::wstring wide_error(const char* message) {
    UINT code_page = CP_UTF8;
    int count = MultiByteToWideChar(code_page, MB_ERR_INVALID_CHARS, message, -1, nullptr, 0);
    if (count <= 0) {
        code_page = CP_ACP;
        count = MultiByteToWideChar(code_page, 0, message, -1, nullptr, 0);
    }
    if (count <= 1) {
        return L"录制失败。";
    }
    std::wstring result(static_cast<size_t>(count), L'\0');
    MultiByteToWideChar(code_page, 0, message, -1, result.data(), count);
    result.pop_back();
    return result;
}

struct ComApartment {
    ComApartment() {
        if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
            throw std::runtime_error("无法初始化录制组件。");
        }
    }
    ~ComApartment() { CoUninitialize(); }
};

struct PendingFile {
    explicit PendingFile(const std::filesystem::path& directory) {
        GUID id{};
        wchar_t text[39]{};
        if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, text, static_cast<int>(std::size(text)))) {
            throw std::runtime_error("无法创建录制文件名。");
        }
        path = directory / (std::wstring(L".Pastepin-") + text + L".mp4");
    }

    ~PendingFile() {
        if (!complete) {
            DeleteFileW(path.c_str());
        }
    }

    std::filesystem::path path;
    bool complete = false;
};

enum class Stage { Countdown, Starting, Recording, Paused, Saving, Saved };

struct Recording {
    HINSTANCE instance;
    Options options;
    Rect bounds;
    HWND target;
    std::filesystem::path output;
    bool replace;
    HWND panel = nullptr;
    HWND status = nullptr;
    HWND elapsed = nullptr;
    HWND pause_button = nullptr;
    HWND stop_button = nullptr;
    HWND open_folder_button = nullptr;
    HWND saved_path_edit = nullptr;
    HWND warning_label = nullptr;
    HFONT ui_font = nullptr;
    UINT font_dpi = 0;
    Stage stage = Stage::Countdown;
    Clock::time_point countdown_end = Clock::now() + std::chrono::seconds(3);
    std::optional<RecordingJob> job;
    RecordingResult outcome;

    Recording(HINSTANCE instance, Options options, Rect bounds, HWND target, std::filesystem::path output, bool replace)
        : instance(instance), options(options), bounds(bounds), target(target), output(std::move(output)),
          replace(replace) {}

    void start_worker() {
        stage = Stage::Starting;
        SetWindowTextW(status, L"正在启动录制…");
        try {
            job.emplace(RecordingRequest{bounds, target, output, replace, options.system_audio, options.microphone});
        } catch (const std::exception& failure) {
            outcome.error = wide_error(failure.what());
            finish();
        }
    }

    void request_stop() {
        if (stage == Stage::Countdown || stage == Stage::Saved) {
            DestroyWindow(panel);
            return;
        }
        if (stage == Stage::Saving) {
            return;
        }
        stage = Stage::Saving;
        SetWindowTextW(status, L"正在保存视频…");
        EnableWindow(stop_button, FALSE);
        EnableWindow(pause_button, FALSE);
        job->stop();
    }

    void toggle_pause() {
        if (stage != Stage::Recording && stage != Stage::Paused) {
            return;
        }
        bool pause = stage == Stage::Recording;
        job->pause(pause);
        stage = pause ? Stage::Paused : Stage::Recording;
        SetWindowTextW(pause_button, pause ? L"继续" : L"暂停");
        SetWindowTextW(status, pause ? L"录制已暂停" : L"正在录制");
    }

    void refresh_clock() {
        wchar_t text[32]{};
        auto seconds = job ? std::chrono::duration_cast<std::chrono::seconds>(job->elapsed()).count() : 0;
        std::swprintf(text, std::size(text), L"%02lld:%02lld:%02lld",
            static_cast<long long>(seconds / 3600),
            static_cast<long long>(seconds / 60 % 60),
            static_cast<long long>(seconds % 60));
        SetWindowTextW(elapsed, text);
    }

    void on_timer() {
        if (stage == Stage::Countdown) {
            auto left = std::chrono::ceil<std::chrono::seconds>(countdown_end - Clock::now()).count();
            if (left <= 0) {
                start_worker();
            } else {
                auto text = L"将在 " + std::to_wstring(left) + L" 秒后开始录制";
                SetWindowTextW(status, text.c_str());
            }
        } else if (job) {
            if (job->done()) {
                finish();
                return;
            }
            if (job->started()) on_started();
            refresh_clock();
        }
    }

    void on_started() {
        if (stage != Stage::Starting) {
            return;
        }
        stage = Stage::Recording;
        SetWindowTextW(status, L"正在录制");
        SetWindowTextW(stop_button, L"停止");
        ShowWindow(pause_button, SW_SHOW);
    }

    void finish() {
        if (job) {
            refresh_clock();
            outcome = job->finish();
            job.reset();
        }
        KillTimer(panel, refresh_timer);
        if (outcome.saved_path.empty()) {
            auto failure = std::move(outcome.error);
            DestroyWindow(panel);
            if (!failure.empty()) {
                MessageBoxW(nullptr, failure.c_str(), L"录制失败", MB_OK | MB_ICONERROR);
            }
            return;
        }

        stage = Stage::Saved;
        SetWindowTextW(status, L"视频已保存");
        SetWindowTextW(saved_path_edit, outcome.saved_path.c_str());
        SetWindowTextW(warning_label, outcome.warning.c_str());
        SetWindowTextW(stop_button, L"关闭");
        EnableWindow(stop_button, TRUE);
        ShowWindow(pause_button, SW_HIDE);
        ShowWindow(open_folder_button, SW_SHOW);
        ShowWindow(saved_path_edit, SW_SHOW);
        ShowWindow(warning_label, outcome.warning.empty() ? SW_HIDE : SW_SHOW);
        place_outside_region(panel, bounds, toolbar_width, saved_height);
        resize_controls(GetDpiForWindow(panel));
    }

    void open_folder() {
        if (!open_recording_folder(panel, outcome.saved_path)) {
            MessageBoxW(panel, L"无法打开保存文件夹。", L"Pastepin", MB_OK | MB_ICONERROR);
        }
    }

    HWND control(const wchar_t* type, const wchar_t* text, DWORD style, int id = -1) {
        HWND handle = CreateWindowExW(0, type, text, WS_CHILD | style, 0, 0, 0, 0, panel,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
        SendMessageW(handle, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
        return handle;
    }

    void create_controls() {
        status = control(L"STATIC", L"将在 3 秒后开始录制", WS_VISIBLE);
        elapsed = control(L"STATIC", L"00:00:00", WS_VISIBLE);
        pause_button = control(L"BUTTON", L"暂停", WS_TABSTOP, pause_id);
        stop_button = control(L"BUTTON", L"取消", WS_VISIBLE | WS_TABSTOP, stop_id);
        open_folder_button = control(L"BUTTON", L"打开文件夹", WS_TABSTOP, folder_id);
        saved_path_edit = control(L"EDIT", L"", WS_BORDER | WS_TABSTOP | ES_READONLY | ES_AUTOHSCROLL);
        warning_label = control(L"STATIC", L"", SS_LEFT);
        resize_controls(GetDpiForWindow(panel));
    }

    void resize_controls(UINT dpi) {
        if (dpi && dpi != font_dpi) {
            NONCLIENTMETRICSW metrics{};
            metrics.cbSize = sizeof(metrics);
            if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi)) {
                HFONT replacement = CreateFontIndirectW(&metrics.lfMessageFont);
                if (replacement) {
                    for (HWND control : {status, elapsed, pause_button, stop_button, open_folder_button, saved_path_edit, warning_label}) {
                        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(replacement), TRUE);
                    }
                    if (ui_font) {
                        DeleteObject(ui_font);
                    }
                    ui_font = replacement;
                    font_dpi = dpi;
                }
            }
        }
        auto move = [dpi](HWND control, int x, int y, int width, int height) {
            MoveWindow(control, MulDiv(x, dpi, 96), MulDiv(y, dpi, 96),
                MulDiv(width, dpi, 96), MulDiv(height, dpi, 96), TRUE);
        };
        move(status, 12, 9, 284, 20);
        move(elapsed, 12, 33, 284, 19);
        move(saved_path_edit, 12, 54, 282, 24);
        move(warning_label, 12, 82, 282, 34);

        int buttons_top = stage == Stage::Saved ? 118 : 55;
        move(pause_button, 143, buttons_top, 72, 24);
        move(open_folder_button, 109, buttons_top, 106, 24);
        move(stop_button, 222, buttons_top, 72, 24);
    }

    LRESULT dispatch(UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_CREATE:
            create_controls();
            return 0;
        case WM_DPICHANGED: {
            auto* next = reinterpret_cast<RECT*>(lparam);
            SetWindowPos(panel, nullptr, next->left, next->top, next->right - next->left,
                next->bottom - next->top, SWP_NOACTIVATE | SWP_NOZORDER);
            resize_controls(LOWORD(wparam));
            return 0;
        }
        case WM_TIMER:
            if (wparam == refresh_timer) {
                on_timer();
            }
            return 0;
        case WM_COMMAND:
            if (LOWORD(wparam) == pause_id) {
                toggle_pause();
            } else if (LOWORD(wparam) == stop_id) {
                request_stop();
            } else if (LOWORD(wparam) == folder_id) {
                open_folder();
            }
            return 0;
        case WM_CLOSE:
            request_stop();
            return 0;
        case WM_NCDESTROY: {
            HWND destroyed = panel;
            auto result = DefWindowProcW(destroyed, message, wparam, lparam);
            SetWindowLongPtrW(destroyed, GWLP_USERDATA, 0);
            if (ui_font) {
                DeleteObject(ui_font);
                ui_font = nullptr;
            }
            panel = nullptr;
            return result;
        }
        }
        return DefWindowProcW(panel, message, wparam, lparam);
    }

    static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* state = reinterpret_cast<Recording*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            auto* creation = reinterpret_cast<CREATESTRUCTW*>(lparam);
            state = static_cast<Recording*>(creation->lpCreateParams);
            state->panel = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        }
        return state ? state->dispatch(message, wparam, lparam) : DefWindowProcW(hwnd, message, wparam, lparam);
    }

    void show() {
        WNDCLASSW wc{};
        wc.hInstance = instance;
        wc.lpszClassName = controls_class;
        wc.lpfnWndProc = window_proc;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            throw std::runtime_error("无法初始化录制控制窗口。");
        }
        if (!CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, controls_class, L"Pastepin 录制",
                WS_POPUP | WS_CAPTION | WS_SYSMENU, 0, 0, toolbar_width, toolbar_height,
                nullptr, nullptr, instance, this)) {
            throw std::runtime_error("无法打开录制控制窗口。");
        }
        place_outside_region(panel, bounds, toolbar_width, toolbar_height);
        resize_controls(GetDpiForWindow(panel));
        SetWindowDisplayAffinity(panel, WDA_EXCLUDEFROMCAPTURE);
        ShowWindow(panel, SW_SHOWNOACTIVATE);
        countdown_end = Clock::now() + std::chrono::seconds(3);
        if (!SetTimer(panel, refresh_timer, 125, nullptr)) {
            DestroyWindow(panel);
            throw std::runtime_error("无法启动录制倒计时。");
        }
    }

    void shutdown() {
        if (job) {
            job->stop();
            outcome = job->finish();
            job.reset();
        }
        if (panel) {
            DestroyWindow(panel);
        }
    }
};

std::unique_ptr<Recording> active;
bool selecting = false;

struct SelectionScope {
    SelectionScope() { selecting = true; }
    ~SelectionScope() { selecting = false; }
};

void start_recording(HINSTANCE instance, CaptureTarget type) {
    if (selecting) {
        return;
    }
    if (active && active->panel && active->stage != Stage::Saved) {
        SetForegroundWindow(active->panel);
        return;
    }
    SelectionScope choosing;
    if (active) {
        active->shutdown();
        active.reset();
    }
    Rect bounds = type == CaptureTarget::Display ? display_at_cursor() : Rect{};
    Options options{type};
    if (!ask_options(instance, options)) {
        return;
    }
    std::filesystem::path output = choose_recording_path(GetActiveWindow());
    if (output.empty()) {
        return;
    }
    bool replace = GetFileAttributesW(output.c_str()) != INVALID_FILE_ATTRIBUTES;

    HWND target = nullptr;
    if (type == CaptureTarget::Region) {
        auto region = select_region(instance);
        if (!region) {
            return;
        }
        bounds = *region;
    } else if (type == CaptureTarget::Window) {
        target = select_window(instance);
        if (!target) {
            return;
        }
        bounds = window_bounds(target);
    }
    if (bounds.width < 16 || bounds.height < 16) {
        MessageBoxW(nullptr, L"录制范围的宽度和高度至少需要 16 像素。", L"Pastepin", MB_OK | MB_ICONINFORMATION);
        return;
    }
    active = std::make_unique<Recording>(instance, options, bounds, target, std::move(output), replace);
    active->show();
}

} // namespace

RecordingJob::RecordingJob(RecordingRequest request) : request_(std::move(request)) {
    worker_ = std::jthread([this](std::stop_token stop) {
        try {
            if (!stop.stop_requested()) run(stop);
        } catch (const std::exception& failure) {
            result_.error = wide_error(failure.what());
        } catch (...) {
            result_.error = L"录制失败。";
        }
        done_ = true;
    });
}

RecordingResult RecordingJob::finish() {
    if (worker_.joinable()) worker_.join();
    return std::move(result_);
}

void RecordingJob::run(std::stop_token stop) {
    const auto& [bounds, target, output, replace, system_audio, microphone] = request_;
    ComApartment com;
    (void)target;
    PendingFile pending(output.parent_path());
    double scale = std::min({1.0, 1920.0 / bounds.width, 1080.0 / bounds.height});
    int width = std::max(64, static_cast<int>(bounds.width * scale) & ~1);
    int height = std::max(64, static_cast<int>(bounds.height * scale) & ~1);
    {
        RecordingEncoder encoder(pending.path, width, height, frames_per_second, system_audio, microphone);
        if (!capture_frames(encoder, stop)) {
            return;
        }
        encoder.finish();
    }
    pending.complete = true;
    DWORD flags = replace ? MOVEFILE_REPLACE_EXISTING : 0;
    if (MoveFileExW(pending.path.c_str(), output.c_str(), flags)) {
        result_.saved_path = output;
        return;
    }
    result_.saved_path = pending.path;
    if (!result_.warning.empty()) {
        result_.warning += L" ";
    }
    result_.warning += L"无法移至所选位置。请使用下方路径。";
}

bool RecordingJob::capture_frames(RecordingEncoder& encoder, std::stop_token stop) {
    const auto& bounds = request_.bounds;
    auto target = request_.target;
    const auto frame_period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / frames_per_second));
    Clock::duration active_time{};
    auto segment_start = Clock::now();
    auto next_frame = segment_start;
    bool have_frame = false;
    bool paused_here = false;
    while (!stop.stop_requested()) {
        auto now = Clock::now();
        bool requested_pause = paused_.load();
        if (requested_pause != paused_here) {
            paused_here = requested_pause;
            if (paused_here) {
                active_time += now - segment_start;
                encoder.pause();
                elapsed_ms_ = std::chrono::duration_cast<milliseconds>(active_time).count();
            } else {
                encoder.resume();
                segment_start = Clock::now();
                next_frame = segment_start;
            }
        }
        if (paused_here) {
            std::this_thread::sleep_for(milliseconds(15));
            continue;
        }
        if (now < next_frame) {
            std::this_thread::sleep_until(next_frame);
            continue;
        }

        Image frame;
        try {
            frame = target ? capture_window(target) : capture_rect(bounds);
            if (frame.empty()) {
                throw std::runtime_error("没有取得录制画面。");
            }
        } catch (const std::exception& failure) {
            if (!have_frame) {
                throw;
            }
            result_.warning = L"采集已中断。中断前录制的视频已保存。 " + wide_error(failure.what());
            break;
        }
        encoder.write_frame(frame);
        auto after_frame = Clock::now();
        if (!have_frame) {
            have_frame = true;
            segment_start = after_frame;
            started_ = true;
        }
        elapsed_ms_ = std::chrono::duration_cast<milliseconds>(active_time + after_frame - segment_start).count();

        // Drop missed intervals after a stall to avoid capture bursts.
        next_frame += frame_period;
        if (next_frame + frame_period < after_frame) {
            next_frame = after_frame;
        }
    }
    if (have_frame && !paused_here) {
        elapsed_ms_ = std::chrono::duration_cast<milliseconds>(active_time + Clock::now() - segment_start).count();
    }
    return have_frame;
}

bool recording_in_progress() {
    return active && active->panel && active->stage != Stage::Saved;
}

std::filesystem::path default_recording_path() {
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Videos, KF_FLAG_CREATE, nullptr, &raw))) return {};
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> folder(raw, CoTaskMemFree);
    return std::filesystem::path(folder.get()) / recording_name();
}

std::filesystem::path choose_recording_path(HWND owner) { return ask_output(owner); }

bool open_recording_folder(HWND owner, const std::filesystem::path& file) {
    const auto folder = file.parent_path();
    return reinterpret_cast<INT_PTR>(
        ShellExecuteW(owner, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
}

void record(HINSTANCE instance, CaptureTarget type) {
    start_recording(instance, type);
}

void stop_recording() {
    auto ending = std::move(active);
    if (!ending) {
        return;
    }
    bool finalizing = ending->job.has_value();
    ending->shutdown();
    if (finalizing && !ending->outcome.error.empty()) {
        MessageBoxW(nullptr, ending->outcome.error.c_str(), L"录制失败", MB_OK | MB_ICONERROR);
    } else if (finalizing && !ending->outcome.saved_path.empty()) {
        auto message = ending->outcome.warning.empty() ? ending->outcome.saved_path.wstring() : ending->outcome.warning + L"\n\n" + ending->outcome.saved_path.wstring();
        MessageBoxW(nullptr, message.c_str(), L"视频已保存", MB_OK | MB_ICONINFORMATION);
    }
}

} // namespace pastepin
