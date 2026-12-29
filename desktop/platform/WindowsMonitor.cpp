// SPDX-License-Identifier: GPL-3.0-only
// Window selection based on the Windows boot animations by wynneceles.
#include "../platform.h"

#include <windows.h>
#include <dwmapi.h>
#include <oleacc.h>
#include <wtsapi32.h>
#include <QHash>
#include <QTimer>
#include <QWinEventNotifier>
#include <iterator>
#include <optional>
#include <vector>

namespace boot {
namespace {
std::optional<App> identify(DWORD pid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return {};
    wchar_t path[32768];
    DWORD length = DWORD(std::size(path));
    const bool valid = QueryFullProcessImageNameW(process, 0, path, &length);
    CloseHandle(process);
    if (!valid) return {};
    const wchar_t *base = wcsrchr(path, L'\\');
    base = base ? base + 1 : path;
    if (!_wcsicmp(base, L"Codex.exe") || !_wcsicmp(base, L"ChatGPT.exe")) return App::Codex;
    if (!_wcsicmp(base, L"Antigravity.exe")) return App::Antigravity;
    return {};
}

struct ProcessWatch {
    DWORD pid = 0;
    HANDLE handle = nullptr;
    HWINEVENTHOOK location = nullptr;
    std::unique_ptr<QWinEventNotifier> exited;

    void clear() {
        if (location) UnhookWinEvent(location);
        location = nullptr;
        exited.reset();
        if (handle) CloseHandle(handle);
        handle = nullptr;
        pid = 0;
    }
    ~ProcessWatch() { clear(); }
};

class WindowsMonitor final : public QObject, public Monitor {
public:
    explicit WindowsMonitor(Notify notify) : notify_(std::move(notify)) {
        current_ = this;
        merge_.setSingleShot(true);
        merge_.setTimerType(Qt::PreciseTimer);
        connect(&merge_, &QTimer::timeout, this, [this] {
            const auto change = pending_;
            pending_ = Change::Geometry;
            notify_(change);
        });
        // Out-of-context WinEvents are delivered on the installing GUI thread.
        watch(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, false);
        watch(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND);
        watch(EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND);
        if (!watch(EVENT_OBJECT_CREATE, EVENT_OBJECT_HIDE)) {
            // Without a creation hook, no controller timer runs before the
            // first target exists. Keep startup detection available.
            auto fallback = new QTimer(this);
            connect(fallback, &QTimer::timeout, this, [this] { enqueue(Change::Applications); });
            fallback->start(2000);
        }
        watch(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED);
        registerPowerEvents();
    }

    ~WindowsMonitor() override {
        current_ = nullptr;
        for (auto hook : global_) UnhookWinEvent(hook);
        if (power_) UnregisterPowerSettingNotification(power_);
        if (sink_) {
            WTSUnRegisterSessionNotification(sink_);
            DestroyWindow(sink_);
        }
    }

    Snapshot snapshot() override {
        result_ = {};
        DWORD foreground = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
        for (auto app : apps) {
            auto &watch = processes_[index(app)];
            if (watch.handle && WaitForSingleObject(watch.handle, 0) == WAIT_TIMEOUT)
                result_[index(app)].pid = watch.pid;
        }
        EnumWindows(enumerate, reinterpret_cast<LPARAM>(this));
        for (auto app : apps) {
            auto &w = result_[index(app)];
            w.focused = w.id && w.pid == foreground;
            w.dragging = w.id && reinterpret_cast<HWND>(w.id) == moving_;
            watchProcess(processes_[index(app)], DWORD(w.pid));
        }
        return result_;
    }

private:
    static BOOL CALLBACK enumerate(HWND hwnd, LPARAM context) {
        auto &self = *reinterpret_cast<WindowsMonitor *>(context);
        if (GetWindow(hwnd, GW_OWNER) || GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)
            return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (!pid || pid == GetCurrentProcessId()) return TRUE;
        if (!self.names_.contains(pid)) self.names_.insert(pid, identify(pid));
        auto app = self.names_.value(pid);
        if (!app) return TRUE;
        auto &w = self.result_[index(*app)];
        // Electron can assign a title after EVENT_OBJECT_SHOW. Start the
        // controller's bounded startup wait even before the first title.
        if (!w.pid) w.pid = pid;
        if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || !GetWindowTextLengthW(hwnd)) return TRUE;
        DWORD cloaked = 0;
        DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
        if (cloaked) return TRUE;
        RECT r{};
        if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))
            && !GetWindowRect(hwnd, &r)) return TRUE;
        const int width = r.right - r.left, height = r.bottom - r.top;
        if (width < 400 || height < 300 ||
            qint64(width) * height <= qint64(w.bounds.width()) * w.bounds.height()) return TRUE;
        w.pid = pid;
        w.id = reinterpret_cast<quintptr>(hwnd);
        w.bounds = QRect(r.left, r.top, width, height);
        return TRUE;
    }

    bool watch(DWORD first, DWORD last, bool skipSelf = true) {
        auto hook = SetWinEventHook(first, last, nullptr, winEvent, 0, 0,
                WINEVENT_OUTOFCONTEXT | (skipSelf ? WINEVENT_SKIPOWNPROCESS : 0));
        if (!hook) return false;
        global_.push_back(hook);
        return true;
    }

    void watchProcess(ProcessWatch &watch, DWORD pid) {
        if (pid == watch.pid) return;
        watch.clear();
        if (!pid) return;
        watch.pid = pid;
        // Location changes are noisy, especially in browsers. Only subscribe to the target.
        watch.location = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE,
                                         nullptr, winEvent, pid, 0, WINEVENT_OUTOFCONTEXT);
        watch.handle = OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (watch.handle) {
            watch.exited = std::make_unique<QWinEventNotifier>(watch.handle);
            connect(watch.exited.get(), &QWinEventNotifier::activated, this, [this, pid, &watch] {
                watch.exited->setEnabled(false);
                names_.remove(pid);
                enqueue(Change::Applications);
            });
        }
    }

    static void CALLBACK winEvent(HWINEVENTHOOK, DWORD type, HWND hwnd, LONG object,
                                  LONG child, DWORD, DWORD) {
        auto self = current_;
        if (!self) return;
        if (type == EVENT_SYSTEM_FOREGROUND) {
            self->enqueue(Change::Visibility);
            return;
        }
        if (!hwnd || object != OBJID_WINDOW || child != CHILDID_SELF) return;
        if (type == EVENT_OBJECT_DESTROY) {
            for (const auto &window : self->result_) {
                if (window.id == reinterpret_cast<quintptr>(hwnd)) {
                    self->enqueue(Change::Applications);
                    break;
                }
            }
            if (self->moving_ == hwnd) self->moving_ = nullptr;
            return;
        }
        if (GetAncestor(hwnd, GA_ROOT) != hwnd || GetWindow(hwnd, GW_OWNER)) return;
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (type == EVENT_OBJECT_CREATE) {
            if (self->names_.size() > 512) self->names_.clear();
            self->names_.remove(pid); // A new process may reuse a previous pid.
        }
        if (!pid) return;
        if (!self->names_.contains(pid)) self->names_.insert(pid, identify(pid));
        if (!self->names_.value(pid)) return;
        if (type == EVENT_SYSTEM_MOVESIZESTART) self->moving_ = hwnd;
        if (type == EVENT_SYSTEM_MOVESIZEEND) self->moving_ = nullptr;
        if (type == EVENT_OBJECT_CREATE || type == EVENT_OBJECT_SHOW)
            self->enqueue(Change::Applications);
        else if (type == EVENT_OBJECT_LOCATIONCHANGE || type == EVENT_SYSTEM_MOVESIZESTART ||
                 type == EVENT_SYSTEM_MOVESIZEEND)
            self->enqueue(Change::Geometry);
        else self->enqueue(Change::Visibility);
    }

    void enqueue(Change change) {
        if (pending_ == Change::Geometry || change == Change::Applications) pending_ = change;
        // Controller already bounds geometry processing to one refresh per frame.
        if (!merge_.isActive()) merge_.start(0);
    }

    void registerPowerEvents() {
        WNDCLASSW cls{};
        cls.lpfnWndProc = powerEvent;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"BootAnimationPowerEvents";
        RegisterClassW(&cls);
        sink_ = CreateWindowExW(WS_EX_TOOLWINDOW, cls.lpszClassName, L"", WS_POPUP,
                                0, 0, 0, 0, nullptr, nullptr, cls.hInstance, nullptr);
        if (sink_) {
            WTSRegisterSessionNotification(sink_, NOTIFY_FOR_THIS_SESSION);
            power_ = RegisterPowerSettingNotification(sink_, &GUID_CONSOLE_DISPLAY_STATE,
                                                       DEVICE_NOTIFY_WINDOW_HANDLE);
        }
    }

    static LRESULT CALLBACK powerEvent(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
        auto self = current_;
        if (self && msg == WM_POWERBROADCAST) {
            if (w == PBT_APMSUSPEND) self->suspended_ = true;
            if (w == PBT_APMRESUMEAUTOMATIC || w == PBT_APMRESUMESUSPEND) self->suspended_ = false;
            if (w == PBT_POWERSETTINGCHANGE && l) {
                auto setting = reinterpret_cast<const POWERBROADCAST_SETTING *>(l);
                if (setting->PowerSetting == GUID_CONSOLE_DISPLAY_STATE && setting->DataLength)
                    self->screenOff_ = setting->Data[0] == 0;
            }
            self->updateSleep();
            return TRUE;
        }
        if (self && msg == WM_WTSSESSION_CHANGE) {
            if (w == WTS_SESSION_LOCK) self->locked_ = true;
            if (w == WTS_SESSION_UNLOCK) self->locked_ = false;
            self->updateSleep();
            self->enqueue(Change::Visibility);
        }
        if (self && msg == WM_DISPLAYCHANGE) self->enqueue(Change::Visibility);
        return DefWindowProcW(hwnd, msg, w, l);
    }

    void updateSleep() {
        const bool sleep = suspended_ || locked_ || screenOff_;
        if (sleep == sleeping_) return;
        sleeping_ = sleep;
        QMetaObject::invokeMethod(this, [this, sleep] {
            notify_(sleep ? Change::Sleep : Change::Wake);
        }, Qt::QueuedConnection);
    }

    inline static thread_local WindowsMonitor *current_ = nullptr;
    Notify notify_;
    Snapshot result_{};
    QTimer merge_;
    Change pending_ = Change::Geometry;
    std::vector<HWINEVENTHOOK> global_;
    std::array<ProcessWatch, 2> processes_;
    QHash<DWORD, std::optional<App>> names_;
    HWND moving_ = nullptr, sink_ = nullptr;
    HPOWERNOTIFY power_ = nullptr;
    bool suspended_ = false, locked_ = false, screenOff_ = false, sleeping_ = false;
};
} // namespace

std::unique_ptr<Monitor> monitor(Notify notify) {
    return std::make_unique<WindowsMonitor>(std::move(notify));
}
} // namespace boot
