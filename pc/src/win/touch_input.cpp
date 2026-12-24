#include "touch_input.h"

#include <chrono>

#include "core/log.h"
#include "util.h"

namespace td::win {

namespace {

// Windows drops an injected contact that is not refreshed; Android sends nothing for a finger that rests.
constexpr auto kRefresh = std::chrono::milliseconds(40);
constexpr size_t kMaxQueue = 512;

DWORD integrity_of(DWORD pid) {
    Handle p(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!p.valid()) return MAXDWORD;
    HANDLE th = nullptr;
    if (!OpenProcessToken(p.get(), TOKEN_QUERY, &th)) return MAXDWORD;
    Handle token(th);
    alignas(TOKEN_MANDATORY_LABEL) BYTE buf[128];
    DWORD n = 0;
    if (!GetTokenInformation(token.get(), TokenIntegrityLevel, buf, sizeof buf, &n)) return MAXDWORD;
    PSID sid = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buf)->Label.Sid;
    return *GetSidSubAuthority(sid, DWORD(*GetSidSubAuthorityCount(sid) - 1));
}

bool on_default_desktop() {
    HDESK d = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!d) return false;
    wchar_t name[64] = L"";
    DWORD n = 0;
    bool ok = GetUserObjectInformationW(d, UOI_NAME, name, sizeof name, &n) && _wcsicmp(name, L"Default") == 0;
    CloseDesktop(d);
    return ok;
}

}  // namespace

void TouchInput::start(const std::wstring& gdi_name) {
    stop();
    gdi_ = gdi_name;
    stop_ = false;
    thread_ = std::thread([this] { run(); });
}

void TouchInput::push(const proto::Touch& t) {
    std::lock_guard lk(mu_);
    if (!thread_.joinable() || stop_) return;
    if (queue_.size() >= kMaxQueue) {
        // only moves may be lost: a lost "up" would leave a finger pressed
        if ((t.action & proto::Touch::kActionMask) == proto::Touch::kMove) return;
    }
    queue_.push_back(t);
    cv_.notify_one();
}

void TouchInput::stop() {
    {
        std::lock_guard lk(mu_);
        stop_ = true;
        cv_.notify_all();
    }
    if (thread_.joinable()) thread_.join();
    queue_.clear();
}

void TouchInput::run() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    create_devices();
    std::unique_lock lk(mu_);
    while (!stop_) {
        bool timed_out = false;
        if (tracker_.empty()) cv_.wait(lk, [&] { return stop_ || !queue_.empty(); });
        else timed_out = !cv_.wait_for(lk, kRefresh, [&] { return stop_ || !queue_.empty(); });
        if (stop_) break;
        if (timed_out) {
            lk.unlock();
            inject(tracker_.take_frame());
            lk.lock();
            continue;
        }
        auto t = queue_.front();
        queue_.pop_front();
        lk.unlock();
        if (tracker_.add(t)) inject(tracker_.take_frame());
        lk.lock();
    }
    lk.unlock();
    tracker_.cancel_all();
    inject(tracker_.take_frame());
    tracker_.clear();
    if (touch_) DestroySyntheticPointerDevice(touch_);
    if (pen_) DestroySyntheticPointerDevice(pen_);
    touch_ = pen_ = nullptr;
}

void TouchInput::create_devices() {
    if (!touch_) touch_ = CreateSyntheticPointerDevice(PT_TOUCH, ULONG(TouchTracker::kMaxContacts), POINTER_FEEDBACK_DEFAULT);
    if (!pen_) pen_ = CreateSyntheticPointerDevice(PT_PEN, 1, POINTER_FEEDBACK_DEFAULT);
    if (!touch_ || !pen_) TD_LOGW("cannot create touch devices: %s", last_error_str().c_str());
}

bool TouchInput::update_monitor_rect() {
    DEVMODEW dm{};
    dm.dmSize = sizeof dm;
    if (!EnumDisplaySettingsExW(gdi_.c_str(), ENUM_CURRENT_SETTINGS, &dm, 0)) return false;
    rect_ = {dm.dmPosition.x, dm.dmPosition.y, dm.dmPosition.x + LONG(dm.dmPelsWidth),
             dm.dmPosition.y + LONG(dm.dmPelsHeight)};
    return dm.dmPelsWidth && dm.dmPelsHeight;
}

POINT TouchInput::to_screen(const TouchContact& c) const {
    LONG w = rect_.right - rect_.left, h = rect_.bottom - rect_.top;
    return {rect_.left + LONG(int64_t(c.x) * (w - 1) / 65535), rect_.top + LONG(int64_t(c.y) * (h - 1) / 65535)};
}

bool TouchInput::allowed_at(POINT p) {
    if (!on_default_desktop()) return false;
    HWND w = WindowFromPoint(p);
    if (!w) return true;  // nothing there to operate
    DWORD pid = 0, shell_pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid == GetCurrentProcessId()) return true;  // our own window
    DWORD limit = SECURITY_MANDATORY_MEDIUM_RID;
    if (HWND shell = GetShellWindow()) {
        GetWindowThreadProcessId(shell, &shell_pid);
        // UAC switched off: the user's shell itself is elevated
        if (DWORD il = integrity_of(shell_pid); il != MAXDWORD) limit = il;
    }
    return integrity_of(pid) <= limit;
}

void TouchInput::inject(std::vector<TouchContact> frame) {
    if (frame.empty()) return;
    bool any_down = std::any_of(frame.begin(), frame.end(),
                                [](const TouchContact& c) { return c.phase == TouchContact::Phase::Down; });
    if (any_down) {
        // the user may have moved the monitor in display settings; not while other fingers are down
        if (frame.size() == 1 && !update_monitor_rect()) {
            TD_LOGW("touch: monitor %ls not found", gdi_.c_str());
            tracker_.clear();
            return;
        }
        std::erase_if(frame, [&](const TouchContact& c) {
            if (c.phase != TouchContact::Phase::Down || allowed_at(to_screen(c))) return false;
            TD_LOGI("touch ignored: elevated window or secure desktop");
            tracker_.drop(c.id, c.pen);
            return true;
        });
    }
    std::vector<TouchContact> fingers, pens;
    for (auto& c : frame) (c.pen ? pens : fingers).push_back(c);
    bool ok = send(false, fingers);
    if (pens.size() > 1) pens.resize(1);
    ok = send(true, pens) && ok;
    if (!ok) {
        // start clean: with a contact out of step Windows would reject every following frame
        DWORD err = GetLastError();
        if (!failed_logged_) TD_LOGW("touch injection failed: %s", last_error_str(err).c_str());
        failed_logged_ = true;
        tracker_.clear();
        if (touch_) DestroySyntheticPointerDevice(touch_);
        if (pen_) DestroySyntheticPointerDevice(pen_);
        touch_ = pen_ = nullptr;
        create_devices();
    } else {
        failed_logged_ = false;
    }
}

bool TouchInput::send(bool pen, const std::vector<TouchContact>& contacts) {
    if (contacts.empty()) return true;
    auto dev = pen ? pen_ : touch_;
    if (!dev) return false;
    // Synthetic devices count from the corner of the virtual desktop, not from the primary monitor (undocumented;
    // InjectTouchInput does not). They differ when a monitor stands to the left of or above the primary one.
    const LONG vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    std::vector<POINTER_TYPE_INFO> infos;
    for (auto& c : contacts) {
        POINTER_TYPE_INFO ti{};
        ti.type = pen ? PT_PEN : PT_TOUCH;
        auto& pi = pen ? ti.penInfo.pointerInfo : ti.touchInfo.pointerInfo;
        pi.pointerType = ti.type;
        pi.pointerId = c.id;
        const POINT at = to_screen(c);
        pi.ptPixelLocation = {at.x - vx, at.y - vy};
        switch (c.phase) {
            case TouchContact::Phase::Down:
                pi.pointerFlags = POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_DOWN;
                break;
            case TouchContact::Phase::Update:
                pi.pointerFlags = POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_UPDATE;
                break;
            case TouchContact::Phase::Up: pi.pointerFlags = POINTER_FLAG_UP; break;
            case TouchContact::Phase::Cancel: pi.pointerFlags = POINTER_FLAG_UP | POINTER_FLAG_CANCELED; break;
        }
        if (pen) {
            ti.penInfo.penMask = PEN_MASK_PRESSURE;
            ti.penInfo.pressure = c.pressure;
        } else {
            POINT p = pi.ptPixelLocation;
            ti.touchInfo.touchMask = TOUCH_MASK_CONTACTAREA;
            ti.touchInfo.rcContact = {p.x - 2, p.y - 2, p.x + 2, p.y + 2};
        }
        infos.push_back(ti);
    }
    return InjectSyntheticPointerInput(dev, infos.data(), UINT32(infos.size())) != FALSE;
}

}  // namespace td::win
