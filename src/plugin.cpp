// Kickback: a VISE plugin for larp that sets the DualSense's adaptive
// triggers in vehicles: R2 and L2 get a resistance per vehicle type (instead
// of larp's PS5 "notch" on R2: free pull, one bump at 70%), and both triggers
// tick like a gun on full auto when the tyres skid or the engine revs high.
//
// How: larp writes the DualSense's output reports with WriteFile. This plugin
// points larp's WriteFile imports at its own function, which edits the trigger
// effects in those reports while the player drives (checked each script tick
// with natives). It reads the pad's trigger positions on a handle of its own.
// Nothing in the game or in larp's files is changed.

#include <vise.hpp>
#include <vise_game.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <hidsdi.h>
#include <setupapi.h>
#include <tlhelp32.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <string>
#include <string_view>
#include <vector>

#include "rewrite.hpp"

namespace {

constexpr const char* kVersion = "1.8.1";

using WriteFileFn = BOOL(WINAPI*)(HANDLE, LPCVOID, DWORD, LPDWORD, LPOVERLAPPED);

struct Patched {
    void** slot;
    void* original;
};

vise::Host g_host{nullptr};
vise_handle_t g_tick{};

// What the hook and the sender use, under g_lock.
SRWLOCK g_lock = SRWLOCK_INIT;
tf::Config g_cfg{};                  // the settings of the vehicle type being driven
tf::Inputs g_in{};                   // driving, tick level
tf::State g_state{};
HANDLE g_pad = nullptr;              // the DualSense handle larp writes to
std::vector<std::uint8_t> g_last;    // the last report that went to it

std::atomic<std::uint8_t> g_seen_l2{0};   // mode byte of the last L2 effect the pad got
std::atomic<std::uint8_t> g_seen_r2{0};   // mode byte of the last R2 effect the pad got
std::atomic<std::uint8_t> g_throttle{0};  // R2 position from the pad, 0..255
std::atomic<std::uint8_t> g_brake{0};     // L2 position from the pad, in steps of 6
std::atomic<std::uint8_t> g_gas{0};       // R2 position from the pad, in steps of 6
bool g_gas_was_deep = false;              // reader thread only
std::atomic<unsigned> g_logged{~0u};
std::atomic<bool> g_toggle_down{false};
int g_toggle_key = '0';
int g_toggle_key2 = VK_NUMPAD0;

WriteFileFn g_real_write = nullptr;
std::vector<Patched> g_patched;

// Handles already found to be a DualSense (only those are cached, so a handle
// value Windows reuses for the pad after a reconnect is checked again).
SRWLOCK g_known_lock = SRWLOCK_INIT;
std::vector<HANDLE> g_known;

HANDLE g_kick = nullptr;             // set when what the triggers should do changes
HANDLE g_sender = nullptr;
HANDLE g_reader = nullptr;
std::atomic<bool> g_quit{false};

// GTA VI's vehicle classes (GET_VEHICLE_CLASS, 0..29), by their ini section.
// 24..28 have no known name; they use [Kickback].
constexpr int kClasses = 30;
constexpr const wchar_t* kClassNames[kClasses] = {
    L"compact", L"sedan", L"suv", L"coupe", L"muscle", L"sports_classic", L"sports", L"super",
    L"motorcycle", L"offroad", L"industrial", L"utility", L"van", L"bicycle", L"boat",
    L"helicopter", L"plane", L"service", L"emergency", L"military", L"commercial", L"rail",
    L"buggy", L"cart", nullptr, nullptr, nullptr, nullptr, nullptr, L"pickup"};

tf::Config g_class[kClasses];
bool g_on = true;                    // the toggle key's state
std::wstring g_ini;                  // Kickback.ini's path (shipped, replaced on update)
std::wstring g_user_ini;             // Kickback.user.ini's (the player's own changes, read last)

// The car being driven: its model, class and the settings made for it.
struct Car {
    std::uint64_t model = 0;
    int cls = -1;
};
Car g_car{};
tf::Config g_car_cfg{};              // type settings + the car's own feel + its [car:...] section

// [car:<model name>] / [car:0x<model hash>] sections, by model hash.
struct CarSection {
    std::uint64_t model;
    std::wstring section;
    std::wstring file;   // the ini it is in
};
std::vector<CarSection> g_car_sections;

void log(vise_log_level_t level, const char* fmt, ...)
{
    if (!g_host)
        return;
    char buf[320];
    va_list ap;
    va_start(ap, fmt);
    int n = std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0)
        g_host.log(level, std::string_view(buf, static_cast<std::size_t>(n) < sizeof buf ? n : sizeof buf - 1));
}

bool is_dualsense_attr(HANDLE h)
{
    HIDD_ATTRIBUTES a{};
    a.Size = sizeof a;
    return HidD_GetAttributes(h, &a) && a.VendorID == 0x054C &&
           (a.ProductID == 0x0CE6 || a.ProductID == 0x0DF2);
}

bool is_dualsense(HANDLE h)
{
    AcquireSRWLockShared(&g_known_lock);
    for (HANDLE k : g_known) {
        if (k == h) {
            ReleaseSRWLockShared(&g_known_lock);
            return true;
        }
    }
    ReleaseSRWLockShared(&g_known_lock);

    if (!is_dualsense_attr(h))
        return false;
    AcquireSRWLockExclusive(&g_known_lock);
    if (g_known.size() > 16)
        g_known.clear();
    g_known.push_back(h);
    ReleaseSRWLockExclusive(&g_known_lock);
    log(VISE_LOG_INFO, "Kickback: found larp's DualSense output");
    return true;
}

void note_sent(const std::uint8_t* r, std::size_t len)
{
    const int c = tf::common_offset(r, len);
    if (c < 0)
        return;
    if (r[c] & tf::kFlagL2)
        g_seen_l2 = r[c + 21];
    if (r[c] & tf::kFlagR2)
        g_seen_r2 = r[c + 10];
}

BOOL WINAPI hooked_write(HANDLE h, LPCVOID buf, DWORD len, LPDWORD written, LPOVERLAPPED ov)
{
    auto* r = static_cast<std::uint8_t*>(const_cast<void*>(buf));
    if (r && tf::common_offset(r, len) >= 0 && is_dualsense(h)) {
        // larp builds each report in its own buffer and waits for the write
        // to finish before touching it again, so editing it here is safe.
        AcquireSRWLockExclusive(&g_lock);
        g_in.brake_pos = g_brake.load();
        g_in.throttle_pos = g_gas.load();
        tf::rewrite(r, len, g_cfg, g_in, g_state);
        note_sent(r, len);
        g_pad = h;
        g_last.assign(r, r + len);
        ReleaseSRWLockExclusive(&g_lock);
    }
    return g_real_write(h, buf, len, written, ov);
}

// Sends a triggers-only report when what the triggers should do changes, so
// the change does not wait for larp's next report.
DWORD WINAPI sender(void*)
{
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    while (!g_quit.load()) {
        // While ticking with kicks, this thread keeps the beat: a short push,
        // then the normal feel, tick_hz times a second.
        AcquireSRWLockShared(&g_lock);
        const bool kicking = g_cfg.enabled && g_cfg.ticks && g_cfg.tick_pulse && g_in.driving && g_in.tick > 0;
        const bool push = g_in.tick_on;
        const int hz = g_cfg.tick_hz;
        ReleaseSRWLockShared(&g_lock);
        DWORD wait = 250;
        if (kicking) {
            const DWORD period = 1000u / static_cast<DWORD>(hz < 1 ? 1 : hz);
            const DWORD push_ms = period / 2;         // push half of each kick
            wait = push ? push_ms : period - push_ms;
            if (wait < 8) wait = 8;
        }
        const bool kicked = WaitForSingleObject(g_kick, wait) == WAIT_OBJECT_0;
        if (!kicked && !kicking)
            continue;
        std::vector<std::uint8_t> report;
        HANDLE pad = nullptr;
        AcquireSRWLockExclusive(&g_lock);
        if (!kicked && kicking)
            g_in.tick_on = !g_in.tick_on;
        g_in.brake_pos = g_brake.load();
        g_in.throttle_pos = g_gas.load();
        if (g_pad && !g_last.empty()) {
            report = g_last;
            if (tf::triggers_only_report(report.data(), report.size(), g_cfg, g_in, g_state)) {
                pad = g_pad;
                note_sent(report.data(), report.size());
            }
        }
        ReleaseSRWLockExclusive(&g_lock);
        if (!pad || !done)
            continue;
        OVERLAPPED ov{};
        ResetEvent(done);
        ov.hEvent = done;
        DWORD put = 0;
        if (g_real_write(pad, report.data(), static_cast<DWORD>(report.size()), nullptr, &ov) ||
            GetLastError() == ERROR_IO_PENDING) {
            if (!GetOverlappedResultEx(pad, &ov, &put, 100, FALSE)) {
                CancelIoEx(pad, &ov);
                GetOverlappedResult(pad, &ov, &put, TRUE);
            }
        }
    }
    if (done)
        CloseHandle(done);
    return 0;
}

// Opens the DualSense for reading (larp keeps its own handle; HID gives every
// reader a copy of each input report).
HANDLE open_pad_for_reading()
{
    GUID hid;
    HidD_GetHidGuid(&hid);
    HDEVINFO set = SetupDiGetClassDevsW(&hid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE)
        return INVALID_HANDLE_VALUE;
    HANDLE found = INVALID_HANDLE_VALUE;
    SP_DEVICE_INTERFACE_DATA ifd{};
    ifd.cbSize = sizeof ifd;
    for (DWORD i = 0; found == INVALID_HANDLE_VALUE && SetupDiEnumDeviceInterfaces(set, nullptr, &hid, i, &ifd); ++i) {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &ifd, nullptr, 0, &need, nullptr);
        if (!need)
            continue;
        std::vector<std::uint8_t> buf(need);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &ifd, detail, need, nullptr, nullptr))
            continue;
        HANDLE h = CreateFileW(detail->DevicePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            continue;
        if (is_dualsense_attr(h))
            found = h;
        else
            CloseHandle(h);
    }
    SetupDiDestroyDeviceInfoList(set);
    return found;
}

// Keeps g_throttle at the pad's R2 position.
DWORD WINAPI reader(void*)
{
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::vector<std::uint8_t> buf(1024);
    while (!g_quit.load() && ev) {
        HANDLE h = open_pad_for_reading();
        if (h == INVALID_HANDLE_VALUE) {
            g_throttle = 0;
            for (int i = 0; i < 20 && !g_quit.load(); ++i)
                Sleep(100);
            continue;
        }
        log(VISE_LOG_INFO, "Kickback: reading the DualSense's triggers");
        while (!g_quit.load()) {
            OVERLAPPED ov{};
            ResetEvent(ev);
            ov.hEvent = ev;
            DWORD got = 0;
            if (!ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), nullptr, &ov) &&
                GetLastError() != ERROR_IO_PENDING)
                break;
            if (!GetOverlappedResultEx(h, &ov, &got, 250, FALSE)) {
                const DWORD err = GetLastError();
                CancelIoEx(h, &ov);
                GetOverlappedResult(h, &ov, &got, TRUE);
                if (err == WAIT_TIMEOUT || err == WAIT_IO_COMPLETION)
                    continue;
                break; // the pad went away
            }
            std::uint8_t l2, r2;
            if (tf::read_triggers(buf.data(), got, l2, r2)) {
                g_throttle = r2;
                // The brake follows the pedal: a new force every 6 steps of L2.
                const std::uint8_t b = static_cast<std::uint8_t>(l2 / 6 * 6);
                if (b != g_brake.load()) {
                    g_brake = b;
                    SetEvent(g_kick);
                }
                const std::uint8_t t = static_cast<std::uint8_t>(r2 / 6 * 6);
                if (t != g_gas.load()) {
                    g_gas = t;
                    if (t >= 198 || g_gas_was_deep) // only the last 20% changes the throttle
                        SetEvent(g_kick);
                    g_gas_was_deep = t >= 198;
                }
            }
        }
        CloseHandle(h);
        g_throttle = 0;
    }
    if (ev)
        CloseHandle(ev);
    return 0;
}

// Points every WriteFile import of `module` at hooked_write.
int patch_module(HMODULE module, void* target_a, void* target_b)
{
    auto* base = reinterpret_cast<std::uint8_t*>(module);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return 0;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress)
        return 0;
    int count = 0;
    for (auto* d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); d->Name; ++d) {
        auto** slot = reinterpret_cast<void**>(base + d->FirstThunk);
        for (; *slot; ++slot) {
            if (*slot != target_a && *slot != target_b)
                continue;
            DWORD old;
            if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old))
                continue;
            g_patched.push_back({slot, *slot});
            *slot = reinterpret_cast<void*>(&hooked_write);
            VirtualProtect(slot, sizeof(void*), old, &old);
            ++count;
        }
    }
    return count;
}

void unpatch()
{
    for (auto& p : g_patched) {
        DWORD old;
        if (VirtualProtect(p.slot, sizeof(void*), PAGE_READWRITE, &old)) {
            *p.slot = p.original;
            VirtualProtect(p.slot, sizeof(void*), old, &old);
        }
    }
    g_patched.clear();
}

// Patches larp.exe and the DLLs that sit in its folder (not system DLLs,
// not this plugin).
int install_hook()
{
    void* a = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "WriteFile"));
    HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
    void* b = kb ? reinterpret_cast<void*>(GetProcAddress(kb, "WriteFile")) : nullptr;
    if (!a)
        return 0;
    g_real_write = reinterpret_cast<WriteFileFn>(b ? b : a);

    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir(exe, n);
    dir = dir.substr(0, dir.find_last_of(L"\\/") + 1);

    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&install_hook), &self);

    int total = patch_module(GetModuleHandleW(nullptr), a, b);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap != INVALID_HANDLE_VALUE) {
        MODULEENTRY32W me{};
        me.dwSize = sizeof me;
        for (BOOL ok = Module32FirstW(snap, &me); ok; ok = Module32NextW(snap, &me)) {
            std::wstring path(me.szExePath);
            if (me.hModule == self || me.hModule == GetModuleHandleW(nullptr))
                continue;
            if (_wcsnicmp(path.c_str(), dir.c_str(), dir.size()) == 0)
                total += patch_module(me.hModule, a, b);
        }
        CloseHandle(snap);
    }
    return total;
}

bool read_curve(const wchar_t* s, tf::Curve& out)
{
    tf::Curve z{};
    int i = 0;
    for (const wchar_t* p = s; *p && i < 10;) {
        wchar_t* end;
        long v = wcstol(p, &end, 10);
        if (end == p) { ++p; continue; }
        z[i++] = static_cast<std::uint8_t>(v < 0 ? 0 : (v > 8 ? 8 : v));
        p = end;
    }
    if (i != 10)
        return false;
    out = z;
    return true;
}

int clamp(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

void read_section(const std::wstring& ini, const wchar_t* sec, tf::Config& c)
{
    wchar_t s[128];
    const wchar_t* f = ini.c_str();
    auto has = [&](const wchar_t* key) { return GetPrivateProfileStringW(sec, key, L"", s, 128, f) > 0; };
    if (has(L"enabled"))
        c.enabled = _wtoi(s) != 0;
    if (has(L"style"))
        c.copy_brake = _wcsicmp(s, L"curve") != 0;
    if (has(L"strength"))
        c.strength = clamp(_wtoi(s), 10, 200);
    if (has(L"curve"))
        read_curve(s, c.curve);
    if (has(L"brake_style"))
        c.brake_custom = _wcsicmp(s, L"game") != 0;
    if (has(L"brake_strength"))
        c.brake_strength = clamp(_wtoi(s), 10, 200);
    if (has(L"brake_curve"))
        read_curve(s, c.brake_curve);
    if (has(L"ticks"))
        c.ticks = _wtoi(s) != 0;
    if (has(L"tick_hz"))
        c.tick_hz = clamp(_wtoi(s), 1, 40);
    if (has(L"tick_strength"))
        c.tick_strength = clamp(_wtoi(s), 1, 8);
    if (has(L"tick_from"))
        c.tick_from = clamp(_wtoi(s), 0, 9);
    if (has(L"surfaces"))
        c.surfaces = _wtoi(s) != 0;
    if (has(L"tick_feel")) {
        c.tick_pulse = _wcsicmp(s, L"kick") == 0;
        c.tick_recoil = _wcsicmp(s, L"recoil") == 0;
    }
    if (has(L"engine_off"))
        c.engine_off_free = _wcsicmp(s, L"game") != 0;
}

// Builds the settings for a car: its type's, shaped by its weight, top speed
// and model, then its own [car:...] section if the ini has one.
tf::Config make_car_config(int cls, const tf::CarStats& stats, bool& custom)
{
    tf::Config c = (cls >= 0 && cls < kClasses) ? g_class[cls] : tf::Config{};
    c = tf::personalize(c, stats);
    custom = false;
    for (const auto& s : g_car_sections) {
        if (s.model == stats.model) {
            read_section(s.file, s.section.c_str(), c);
            custom = true;
        }
    }
    return c;
}

// Sets what the hook uses: the current car's settings, or nothing on foot.
void apply_car()
{
    AcquireSRWLockExclusive(&g_lock);
    if (g_car.cls >= 0) {
        g_cfg = g_car_cfg;
        g_cfg.enabled = g_on && g_car_cfg.enabled;
    } else {
        g_cfg.enabled = false;
    }
    ReleaseSRWLockExclusive(&g_lock);
}

// Finds the [car:...] sections: a model name (as the game spells the model,
// e.g. car:tempesta) or its hash as vise.log shows it (car:0x1234ABCD...).
void load_car_sections_of(const std::wstring& file)
{
    std::vector<wchar_t> names(64 * 1024);
    DWORD n = GetPrivateProfileSectionNamesW(names.data(), static_cast<DWORD>(names.size()), file.c_str());
    for (const wchar_t* p = names.data(); p < names.data() + n && *p; p += wcslen(p) + 1) {
        if (_wcsnicmp(p, L"car:", 4) != 0)
            continue;
        const wchar_t* id = p + 4;
        std::uint64_t model = 0;
        if (id[0] == L'0' && (id[1] == L'x' || id[1] == L'X')) {
            model = wcstoull(id + 2, nullptr, 16);
        } else {
            std::string narrow;
            for (const wchar_t* q = id; *q; ++q)
                narrow.push_back(static_cast<char>(*q < 128 ? *q : '?'));
            model = vise::game::model_hash64(narrow);
        }
        if (model)
            g_car_sections.push_back({model, p, file});
    }
}

void load_car_sections()
{
    g_car_sections.clear();
    load_car_sections_of(g_ini);
    load_car_sections_of(g_user_ini);   // after: its sections apply last
}

// Kickback.ini next to this plugin.
void load_config()
{
    wchar_t path[MAX_PATH];
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&load_config), &self);
    DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
    std::wstring ini(path, n);
    ini = ini.substr(0, ini.find_last_of(L"\\/") + 1) + L"Kickback.ini";
    g_ini = ini;
    g_user_ini = ini.substr(0, ini.size() - 4) + L".user.ini";
    load_car_sections();

    // [Kickback] is the default; each vehicle type's section changes only
    // the keys it lists.
    tf::Config base{};
    // Kickback.user.ini is read after Kickback.ini, section by section, so the
    // player's own keys win and updates can replace Kickback.ini.
    read_section(ini, L"Kickback", base);
    read_section(g_user_ini, L"Kickback", base);
    for (int i = 0; i < kClasses; ++i) {
        g_class[i] = base;
        if (kClassNames[i]) {
            read_section(ini, kClassNames[i], g_class[i]);
            read_section(g_user_ini, kClassNames[i], g_class[i]);
        }
    }
    g_on = base.enabled;
    g_cfg = base;
    g_cfg.enabled = false; // nothing until a driven vehicle's class is known

    wchar_t s[128];
    GetPrivateProfileStringW(L"Kickback", L"toggle_key", L"0", s, 128, ini.c_str());
    wchar_t mine[128];
    if (GetPrivateProfileStringW(L"Kickback", L"toggle_key", L"", mine, 128, g_user_ini.c_str()) > 0)
        wcscpy(s, mine);
    g_toggle_key = 0;
    g_toggle_key2 = 0;
    if (s[0] >= L'0' && s[0] <= L'9' && !s[1]) {
        // A digit: the number row key and the same number on the numpad.
        g_toggle_key = s[0];
        g_toggle_key2 = VK_NUMPAD0 + (s[0] - L'0');
    } else if (((s[0] >= L'A' && s[0] <= L'Z') || (s[0] >= L'a' && s[0] <= L'z')) && !s[1]) {
        g_toggle_key = towupper(s[0]);
    } else if ((s[0] == L'F' || s[0] == L'f') && s[1]) {
        int f = _wtoi(s + 1);
        g_toggle_key = (f >= 1 && f <= 24) ? VK_F1 + f - 1 : 0;
    } // "off" or anything else: no key
}

// The ground under the car, read a few times a second (script thread only).
tf::Surface g_surface = tf::Surface::Grip;

void read_ground(const vise::game::NativeInvoker& inv, vise::Vec3 at)
{
    static ULONGLONG last = 0;
    static int flags_pick = -1;         // which include flags find ground; -1 = not known yet
    static std::uint32_t seen[48] = {}; // materials already logged
    static int seen_n = 0;
    const ULONGLONG now = GetTickCount64();
    if (now - last < 150 || !vise::game::is_finite(at))
        return;
    last = now;
    static constexpr std::uint32_t kInclude[2] = {0u, 0xFFFFFF7Fu};
    vise::Vec3 probe = at;
    probe.z += 0.5f;
    for (int k = flags_pick < 0 ? 0 : flags_pick; k < 2; ++k) {
        float z = 0.0f;
        std::uint32_t material = 0, out_flags = 0;
        const auto ok = inv.try_call<bool>(vise::natives::MISC::_GET_GROUND_Z_AND_MATERIAL_FOR_3D_COORD, probe,
                                           kInclude[k], 0u, &z, &material, &out_flags);
        if (ok.has_value() && *ok && material != 0) {
            if (flags_pick != k) {
                flags_pick = k;
                log(VISE_LOG_INFO, "Kickback: ground materials found (include flags 0x%08X)", kInclude[k]);
            }
            g_surface = tf::surface_of(material);
            bool known = false;
            for (int i = 0; i < seen_n; ++i)
                known = known || seen[i] == material;
            if (!known && seen_n < 48) {
                seen[seen_n++] = material;
                log(VISE_LOG_INFO, "Kickback: ground material 0x%08X = %s", material, tf::surface_name(g_surface));
            }
            return;
        }
        if (flags_pick >= 0)
            break; // the known flags found nothing here (water, air): keep the last surface
    }
}

void VISE_CALL on_tick(void*, double)
{
    try {
        const vise::game::NativeInvoker inv(g_host);
        if (!inv.ready())
            return;

        if (g_toggle_key) {
            const bool down = (GetAsyncKeyState(g_toggle_key) & 0x8000) != 0 ||
                              (g_toggle_key2 && (GetAsyncKeyState(g_toggle_key2) & 0x8000) != 0);
            if (down && !g_toggle_down.exchange(true)) {
                g_on = !g_on;
                apply_car();
                log(VISE_LOG_INFO, "Kickback: %s", g_on ? "on" : "off (larp's own triggers)");
                SetEvent(g_kick);
            } else if (!down) {
                g_toggle_down = false;
            }
        }

        const auto player = vise::game::Player::local(inv);
        const auto ped = player.ped_handle();
        bool in_vehicle = false;
        bool seated = false;
        bool engine = false;
        int cls = -1;
        std::uint64_t model = 0;
        vise::NativeHandle veh_handle{};
        tf::TickInputs ti{};
        if (ped.valid()) {
            const auto veh = player.current_vehicle();
            in_vehicle = veh.valid() && veh.exists();
            if (in_vehicle) {
                // The real driver-seat native (the SDK's ped_in_seat reads the
                // last ped in the seat). Handles of the same ped need not match
                // bit for bit, so "is the driver a player" decides it.
                const auto driver = inv.call<vise::NativeHandle>(vise::natives::VEHICLE::GET_PED_IN_VEHICLE_SEAT,
                                                                 veh.handle(), -1);
                seated = driver.valid() &&
                         (driver == ped || inv.call<bool>(vise::natives::PED::IS_PED_A_PLAYER, driver));
                engine = inv.call<bool>(vise::natives::VEHICLE::GET_IS_VEHICLE_ENGINE_RUNNING, veh.handle());
                if (seated) {
                    cls = inv.call<int32_t>(vise::natives::VEHICLE::GET_VEHICLE_CLASS, veh.handle());
                    model = veh.model_hash();
                    veh_handle = veh.handle();
                    // Motion relative to the car: x across, y along.
                    const vise::Vec3 v = veh.speed_vector(true);
                    if (vise::game::is_finite(v)) {
                        ti.side = v.x;
                        ti.forward = v.y;
                    }
                    ti.burnout = inv.call<bool>(vise::natives::VEHICLE::IS_VEHICLE_IN_BURNOUT, veh.handle());
                    ti.throttle = static_cast<float>(g_throttle.load()) / 255.0f;
                    if (engine)
                        read_ground(inv, veh.coords());
                }
            }
        }

        // A different car: its own settings go to the hook before the triggers change.
        bool kick = false;
        if (cls != g_car.cls || model != g_car.model) {
            g_car.cls = cls;
            g_car.model = model;
            if (cls >= 0) {
                tf::CarStats stats{};
                stats.model = model;
                stats.mass = inv.call<float>(vise::natives::ENTITY::_GET_ENTITY_MASS, veh_handle);
                stats.top_speed = inv.call<float>(vise::natives::VEHICLE::GET_VEHICLE_ESTIMATED_MAX_SPEED, veh_handle);
                if (!(stats.mass > 0 && stats.mass < 1e6f)) stats.mass = 0;
                if (!(stats.top_speed > 0 && stats.top_speed < 500)) stats.top_speed = 0;
                const auto trac = inv.try_call<float>(vise::natives::VEHICLE::_GET_VEHICLE_WHEEL_TRACTION, veh_handle);
                if (trac.has_value() && *trac > 0.05f && *trac < 20.0f) stats.traction = *trac;
                {
                    float lo[4] = {}, hi[4] = {}; // the game writes padded vectors
                    if (inv.invoke_void(vise::natives::MISC::GET_MODEL_DIMENSIONS, model,
                                           reinterpret_cast<std::uint64_t>(lo), reinterpret_cast<std::uint64_t>(hi))) {
                        const float len = hi[1] - lo[1];
                        if (len > 0.5f && len < 40.0f) stats.length = len;
                    }
                }
                bool custom = false;
                g_car_cfg = make_car_config(cls, stats, custom);
                const wchar_t* wname = cls < kClasses ? kClassNames[cls] : nullptr;
                log(VISE_LOG_INFO,
                    "Kickback: car 0x%016llX (%ls, %.0f kg, top %.0f km/h, grip %.2f, %.1f m)%s | throttle force %d from %d (%d%%), "
                    "brake force %d from %d (%d%%), ticks %d Hz x%d",
                    static_cast<unsigned long long>(model), wname ? wname : L"other",
                    static_cast<double>(stats.mass), static_cast<double>(stats.top_speed * 3.6f),
                    static_cast<double>(stats.traction), static_cast<double>(stats.length),
                    custom ? " [car section]" : "", g_car_cfg.t_force, g_car_cfg.t_start, g_car_cfg.strength,
                    g_car_cfg.b_force, g_car_cfg.b_start, g_car_cfg.brake_strength, g_car_cfg.tick_hz, g_car_cfg.tick_strength);
            }
            apply_car();
            kick = cls >= 0;
        }
        // Only with the engine running: with it off, the triggers stay as larp sets them.
        tf::Inputs in{};
        in.driving = seated && engine;
        // Ticks hold for a moment once they start, and their strength moves
        // in steps of two, so they don't flicker on and off with every frame.
        static ULONGLONG last_seen = 0;
        static std::uint8_t held = 0;
        std::uint8_t level = in.driving ? tf::tick_level(ti) : 0;
        const ULONGLONG now = GetTickCount64();
        if (level > 0) {
            last_seen = now;
            level = static_cast<std::uint8_t>((level + 1) & ~1u);   // 2, 4, 6, 8
            if (level > 8) level = 8;
            held = level;
        } else if (in.driving && held > 0 && now - last_seen < 300) {
            level = held;
        } else {
            held = 0;
        }
        in.tick = level;
        in.parked = seated && !engine;
        in.surface = g_surface;
        in.brake_pos = g_brake.load();
        in.throttle_pos = g_gas.load();
        AcquireSRWLockExclusive(&g_lock);
        if (g_in.driving != in.driving || g_in.tick != in.tick || g_in.parked != in.parked ||
            g_in.surface != in.surface) {
            const bool starting = g_in.tick == 0 && in.tick > 0;
            in.tick_on = starting ? true : g_in.tick_on;
            g_in = in;
            kick = true;
        }
        ReleaseSRWLockExclusive(&g_lock);
        if (kick)
            SetEvent(g_kick);

        // What the pad gets, logged when it changes (for checking in vise.log).
        const unsigned state = (seated ? 1u : 0u) | (engine ? 2u : 0u) | (g_on ? 4u : 0u) |
                               (in_vehicle ? 8u : 0u) | (in.tick ? 16u : 0u) |
                               (static_cast<unsigned>(cls + 1) << 24) |
                               (static_cast<unsigned>(g_seen_l2.load()) << 8) |
                               (static_cast<unsigned>(g_seen_r2.load()) << 16);
        if (g_logged.exchange(state) != state) {
            const wchar_t* wname = (cls >= 0 && cls < kClasses) ? kClassNames[cls] : nullptr;
            char name[32] = "-";
            if (cls >= 0)
                std::snprintf(name, sizeof name, "%ls (%d)", wname ? wname : L"class", cls);
            log(VISE_LOG_INFO,
                "Kickback: vehicle=%d driver seat=%d engine=%d type=%s mod=%s ticks=%d | "
                "L2 effect 0x%02X, R2 effect 0x%02X",
                in_vehicle, seated, engine, name, g_on ? "on" : "off", in.tick, (state >> 8) & 0xFF,
                (state >> 16) & 0xFF);
        }
    } catch (...) {
    }
}

void stop_threads()
{
    g_quit = true;
    for (HANDLE* t : {&g_sender, &g_reader}) {
        if (*t) {
            WaitForSingleObject(*t, 2000);
            CloseHandle(*t);
            *t = nullptr;
        }
    }
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    try {
        const vise::Host api(host);
        if (const auto status = api.check(); status != VISE_OK)
            return status;
        if (g_host)
            return VISE_ERR_ALREADY_REGISTERED;
        if (!api.has_capability("script_tick"))
            return VISE_ERR_NOT_SUPPORTED;
        if (const auto status = vise::fill_info(info, "Kickback", kVersion, "zro"); status != VISE_OK)
            return status;

        g_host = api;
        load_config();

        const int hooks = install_hook();
        if (hooks == 0) {
            log(VISE_LOG_WARN, "Kickback: larp's WriteFile import not found, nothing to do (not running under larp?)");
            g_host = vise::Host{nullptr};
            return VISE_ERR_NOT_SUPPORTED;
        }

        g_quit = false;
        g_kick = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        g_sender = CreateThread(nullptr, 0, &sender, nullptr, 0, nullptr);
        g_reader = CreateThread(nullptr, 0, &reader, nullptr, 0, nullptr);

        vise_handle_t handle{};
        if (const auto status = api.register_tick(&on_tick, nullptr, &handle); status != VISE_OK) {
            stop_threads();
            unpatch();
            g_host = vise::Host{nullptr};
            return status;
        }
        g_tick = handle;
        log(VISE_LOG_INFO, "Kickback %s: hooked %d WriteFile import(s); toggle key %s", kVersion, hooks,
            g_toggle_key ? "on" : "off");
        return VISE_OK;
    } catch (...) {
        g_host = vise::Host{nullptr};
        return VISE_ERR_INTERNAL;
    }
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    try {
        if (!g_host || g_host.get() != host)
            return;
        if (vise_handle_valid(g_tick))
            g_host.unregister_tick(g_tick);
        stop_threads();
        if (g_kick)
            CloseHandle(g_kick);
        unpatch();
        g_host = vise::Host{nullptr};
    } catch (...) {
    }
}
