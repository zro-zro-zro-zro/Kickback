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
        {"old type: light (force 30) from the top", rigid(0, 30), 0},
        {"old type: medium (force 110) from the top", rigid(0, 110), 0},
        {"old type: hardest (force 255) from the top", rigid(0, 255), 0},
        {"old type: hardest, only from halfway", rigid(128, 255), 0},
        {"old section type: a block in the middle of the pull", section(70, 170, 255), 0},
        {"current type: strength 1 (for comparison)", encode_curve(Curve{1,1,1,1,1,1,1,1,1,1}), 0},
        {"current type: strength 8 (for comparison)", encode_curve(Curve{8,8,8,8,8,8,8,8,8,8}), 0},
        {"knocks (should clearly be felt, to check the app works)", recoil(10, 8, 4), 0},
    };

    std::printf("Kickback trigger lab - %s\n\n", g_len >= 78 ? "Bluetooth" : "USB");
    std::printf("Hold or squeeze L2 and R2 while a sample plays.\n\n");
    for (int i = 1; i <= 9; ++i)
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
