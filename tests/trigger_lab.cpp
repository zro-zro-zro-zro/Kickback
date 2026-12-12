// Trigger lab: plays sample trigger feels on a DualSense (USB or Bluetooth),
// on both triggers, so they can be compared by hand. Close the game first.
// Keys: 1..9 pick a sample, 0 = off, Q = quit (triggers off).
#include "../src/rewrite.hpp"

#include <windows.h>
#include <hidsdi.h>
#include <setupapi.h>
#include <conio.h>

#include <cstdio>
#include <vector>

using namespace tf;

namespace {

HANDLE g_pad = INVALID_HANDLE_VALUE;
USHORT g_len = 0;
USHORT g_in_len = 0;

bool open_pad()
{
    GUID hid;
    HidD_GetHidGuid(&hid);
    HDEVINFO set = SetupDiGetClassDevsW(&hid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE)
        return false;
    SP_DEVICE_INTERFACE_DATA ifd{};
    ifd.cbSize = sizeof ifd;
    for (DWORD i = 0; g_pad == INVALID_HANDLE_VALUE && SetupDiEnumDeviceInterfaces(set, nullptr, &hid, i, &ifd); ++i) {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &ifd, nullptr, 0, &need, nullptr);
        if (!need)
            continue;
        std::vector<std::uint8_t> buf(need);
        auto* d = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
        d->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &ifd, d, need, nullptr, nullptr))
            continue;
        HANDLE h = CreateFileW(d->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            continue;
        HIDD_ATTRIBUTES a{};
        a.Size = sizeof a;
        PHIDP_PREPARSED_DATA pp = nullptr;
        HIDP_CAPS caps{};
        if (HidD_GetAttributes(h, &a) && a.VendorID == 0x054C && (a.ProductID == 0x0CE6 || a.ProductID == 0x0DF2) &&
            HidD_GetPreparsedData(h, &pp)) {
            HidP_GetCaps(pp, &caps);
            HidD_FreePreparsedData(pp);
            if (caps.OutputReportByteLength >= 48) {
                g_pad = h;
                g_len = caps.OutputReportByteLength;
                g_in_len = caps.InputReportByteLength;
                // Over Bluetooth the pad sends short reports until its calibration is
                // read; reading it switches it to the full ones, which carry the triggers.
                std::uint8_t feat[64] = {0x05};
                HidD_GetFeature(h, feat, sizeof feat);
                continue;
            }
        }
        CloseHandle(h);
    }
    SetupDiDestroyDeviceInfoList(set);
    return g_pad != INVALID_HANDLE_VALUE;
}

// Sends one output report that sets both triggers and nothing else.
void send(const Effect& e)
{
    std::vector<std::uint8_t> r(g_len, 0);
    int c;
    if (g_len >= 78) {           // Bluetooth
        r[0] = 0x31;
        r[1] = 0x00;
        r[2] = 0x10;
        c = 3;
    } else {                     // USB
        r[0] = 0x02;
        c = 1;
    }
    r[c] = 0x04 | 0x08;
    std::memcpy(&r[c + 10], e.data(), 11);
    std::memcpy(&r[c + 21], e.data(), 11);
    if (c == 3)
        fix_bt_crc(r.data());
    DWORD n = 0;
    WriteFile(g_pad, r.data(), static_cast<DWORD>(r.size()), &n, nullptr);
}

Effect recoil(int hz, int amp, int from_zone = 0)
{
    Curve z{};
    for (int i = from_zone; i < 10; ++i)
        z[i] = static_cast<std::uint8_t>(amp);
    Effect e = encode_zones(z, kModeVibration);
    e[9] = static_cast<std::uint8_t>(hz);
    return e;
}

// The pad's "machine" mode: two strengths in turn, at a frequency.
Effect machine(int start, int end, int amp_a, int amp_b, int hz, int period)
{
    Effect e{};
    const std::uint16_t zones = static_cast<std::uint16_t>((1u << start) | (1u << end));
    e[0] = 0x27;
    e[1] = zones & 0xFF;
    e[2] = zones >> 8;
    e[3] = static_cast<std::uint8_t>((amp_a & 7) | ((amp_b & 7) << 3));
    e[4] = static_cast<std::uint8_t>(hz);
    e[5] = static_cast<std::uint8_t>(period);
    return e;
}

// The pad's "galloping" mode: two knocks per cycle.
Effect galloping(int start, int end, int first, int second, int hz)
{
    Effect e{};
    const std::uint16_t zones = static_cast<std::uint16_t>((1u << start) | (1u << end));
    e[0] = 0x23;
    e[1] = zones & 0xFF;
    e[2] = zones >> 8;
    e[3] = static_cast<std::uint8_t>((second & 7) | ((first & 7) << 3));
    e[4] = static_cast<std::uint8_t>(hz);
    return e;
}

// The pad's "weapon" mode: one hard break, like a gun's trigger.
Effect weapon(int start, int end, int strength)
{
    Effect e{};
    const std::uint16_t zones = static_cast<std::uint16_t>((1u << start) | (1u << end));
    e[0] = 0x25;
    e[1] = zones & 0xFF;
    e[2] = zones >> 8;
    e[3] = static_cast<std::uint8_t>(strength - 1);
    return e;
}

// The pad's older, simpler modes: 0x01 resistance from `start` (0..255 of the pull)
// with `force` 0..255; 0x02 resistance between `start` and `end`.
Effect rigid(int start, int force) { Effect e{}; e[0] = 0x01; e[1] = static_cast<std::uint8_t>(start); e[2] = static_cast<std::uint8_t>(force); return e; }
Effect section(int start, int end, int force) { Effect e{}; e[0] = 0x02; e[1] = static_cast<std::uint8_t>(start); e[2] = static_cast<std::uint8_t>(end); e[3] = static_cast<std::uint8_t>(force); return e; }

Effect solid(int strength)
{
    Curve z{};
    z.fill(static_cast<std::uint8_t>(strength));
    return encode_zones(z, kModeFeedback);
}

struct Sample {
    const char* name;
    Effect effect;
    int kick_hz;   // >0: the program pushes and lets go itself, this many times a second
    int brake_full = 0, brake_bite = 0; // >0: a live real brake on L2 with this full force
    int gas_full = 0, gas_start = 0;    // >0: a live throttle on R2 with this force
};

} // namespace

int main()
{
    if (!open_pad()) {
        std::printf("No DualSense found. Plug it in (or pair it) and start this again.\n");
        std::printf("Press any key to close.\n");
        _getch();
        return 1;
    }
    const Sample samples[10] = {
        {"off", Effect{kModeOff}, 0},
        {"heavy truck throttle BEFORE: 91 all the way", rigid(0, 91), 0},
        {"heavy truck throttle NOW: 91, dropping to 23 over the last 20%", Effect{kModeOff}, 0, 0, 0, 91, 0},
        {"bus throttle NOW: 91, dropping to 23 over the last 20%", Effect{kModeOff}, 0, 0, 0, 91, 9},
        {"van throttle NOW: 85, dropping to 21 over the last 20%", Effect{kModeOff}, 0, 0, 0, 85, 20},
    };

    std::printf("Kickback trigger lab - %s\n\n", g_len >= 78 ? "Bluetooth" : "USB");
    std::printf("Hold or squeeze L2 and R2 while a sample plays.\n\n");
    for (int i = 1; i <= 9; ++i)
        if (samples[i].name)
            std::printf("  %d  %s\n", i, samples[i].name);
    std::printf("  0  off\n  Q  quit\n\n");

    int cur = 0;
    bool push = false;
    send(samples[0].effect);
    for (;;) {
        if (_kbhit()) {
            const int k = _getch();
            if (k == 'q' || k == 'Q' || k == 27)
                break;
            if (k >= '0' && k <= '9') {
                cur = k - '0';
                push = false;
                send(samples[cur].effect);
                std::printf("now: %d  %s\n", cur, samples[cur].name);
            }
        }
        const Sample& s = samples[cur];
        if (s.brake_full > 0 || s.gas_full > 0) {
            // Live: read L2 and set the force for where it is, as Kickback does.
            std::vector<std::uint8_t> in(g_in_len ? g_in_len : 78);
            DWORD got = 0;
            std::uint8_t l2 = 0, r2 = 0;
            const bool read = ReadFile(g_pad, in.data(), static_cast<DWORD>(in.size()), &got, nullptr) != 0;
            if (read && !read_triggers(in.data(), got, l2, r2)) {
                static DWORD warned = 0;
                if (GetTickCount() - warned > 1000) {
                    warned = GetTickCount();
                    std::printf("\rcan't read the triggers (report 0x%02X, %lu bytes)        ", in[0], got);
                }
                continue;
            }
            if (read) {
                static int last = -1;
                Config c;
                c.rigid = true;
                c.brake_custom = true;
                c.b_force = s.brake_full;
                c.b_start = s.brake_bite;
                c.t_force = s.gas_full;
                c.t_start = s.gas_start;
                Inputs i;
                i.brake_pos = static_cast<std::uint8_t>(l2 / 6 * 6);
                i.throttle_pos = static_cast<std::uint8_t>(r2 / 6 * 6);
                const Effect e = s.gas_full > 0 ? real_throttle(c, i) : real_brake(c, i);
                if (e[2] != last) {
                    last = e[2];
                    send(e);
                }
                std::printf("\r%s %3d%%   force %3d      ", s.gas_full > 0 ? "R2" : "L2",
                            (s.gas_full > 0 ? r2 : l2) * 100 / 255, e[2]);
            }
            continue;
        }
        if (s.kick_hz > 0) {
            push = !push;
            send(push ? s.effect : Effect{kModeOff});
            Sleep(static_cast<DWORD>(500 / s.kick_hz));
        } else {
            Sleep(20);
        }
    }
    send(Effect{kModeOff});
    CloseHandle(g_pad);
    return 0;
}
