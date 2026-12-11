// ThrottleFeel: the report logic, kept free of Windows calls so it can be tested.
//
// larp writes DualSense output reports itself (USB 0x02, Bluetooth 0x31 with a
// CRC). Byte `common` is valid_flag0: 0x04 means the R2 effect in the report is
// valid, 0x08 the L2 effect. R2 sits at common+10..+21, L2 at common+21..+32.
// larp only sets a trigger's flag when that trigger changed.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace tf {

using Effect = std::array<std::uint8_t, 11>;
using Curve = std::array<std::uint8_t, 10>;

constexpr std::uint8_t kFlagR2 = 0x04;
constexpr std::uint8_t kFlagL2 = 0x08;
constexpr std::uint8_t kModeOff = 0x05;
constexpr std::uint8_t kModeFeedback = 0x21;
constexpr std::uint8_t kModeVibration = 0x26;

inline std::uint32_t crc32(const std::uint8_t* data, std::size_t len, std::uint32_t crc = ~0u)
{
    for (std::size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc;
}

// Bluetooth reports end their first 74 bytes with a CRC over 0xA2 + those bytes.
inline void fix_bt_crc(std::uint8_t* r)
{
    const std::uint8_t seed = 0xA2;
    std::uint32_t crc = crc32(&seed, 1);
    crc = ~crc32(r, 74, crc);
    std::memcpy(r + 74, &crc, 4);
}

// Where valid_flag0 starts, or -1 when this is not a DualSense output report.
inline int common_offset(const std::uint8_t* r, std::size_t len)
{
    if (len >= 48 && len <= 64 && r[0] == 0x02)
        return 1;
    if (len >= 78 && r[0] == 0x31)
        return 3;
    return -1;
}

// Zones 0..9 (0 = none, 1..8) as the pad's per-zone effect in `mode`.
inline Effect encode_zones(const Curve& zones, std::uint8_t mode)
{
    Effect out{};
    std::uint16_t active = 0;
    std::uint32_t force = 0;
    for (int i = 0; i < 10; ++i) {
        std::uint8_t s = zones[i] > 8 ? 8 : zones[i];
        if (s > 0) {
            active |= static_cast<std::uint16_t>(1u << i);
            force |= static_cast<std::uint32_t>((s - 1) & 7) << (3 * i);
        }
    }
    if (active == 0) {
        out[0] = kModeOff;
        return out;
    }
    out[0] = mode;
    std::memcpy(&out[1], &active, 2);
    std::memcpy(&out[3], &force, 4);
    return out;
}

// A 10-zone resistance curve as the pad's feedback effect.
inline Effect encode_curve(const Curve& zones)
{
    return encode_zones(zones, kModeFeedback);
}

// Pulses over the whole pull at `hz`, `amplitude` 1..8: the trigger kicks back
// like a gun firing on full auto.
inline Effect encode_ticks(std::uint8_t amplitude, std::uint8_t hz)
{
    if (amplitude == 0 || hz == 0)
        return Effect{kModeOff};
    Curve z{};
    z.fill(amplitude);
    Effect e = encode_zones(z, kModeVibration);
    e[9] = hz;
    return e;
}

// Scales every zone of a feedback effect by percent (keeps active zones >= 1).
inline Effect scale_feedback(Effect e, int percent)
{
    if (e[0] != kModeFeedback || percent == 100)
        return e;
    std::uint16_t active;
    std::uint32_t packed;
    std::memcpy(&active, &e[1], 2);
    std::memcpy(&packed, &e[3], 4);
    std::uint32_t out = 0;
    for (int z = 0; z < 10; ++z) {
        if (!(active & (1u << z)))
            continue;
        int s = static_cast<int>((packed >> (3 * z)) & 7) + 1;
        s = (s * percent + 50) / 100;
        if (s < 1) s = 1;
        if (s > 8) s = 8;
        out |= static_cast<std::uint32_t>((s - 1) & 7) << (3 * z);
    }
    std::memcpy(&e[3], &out, 4);
    return e;
}

struct Config {
    bool enabled = true;
    // R2 (throttle)
    bool copy_brake = true;      // style=brake: R2 takes the game's live L2 effect
    int strength = 100;          // percent applied to the R2 effect
    // style=curve, and the fallback when L2 has no feedback effect:
    // the title's own heavy brake curve.
    Curve curve{0, 0, 0, 2, 3, 5, 5, 3, 2, 2};
    // L2 (brake)
    bool brake_custom = false;   // brake_style=curve: L2 uses brake_curve
    int brake_strength = 100;
    Curve brake_curve{0, 0, 0, 2, 3, 5, 5, 3, 2, 2};
    // Ticks on both triggers when the tyres skid or the engine revs high
    bool ticks = true;
    int tick_hz = 11;            // about an assault rifle's rate of fire
    int tick_strength = 8;       // 1..8: how hard a kick pushes at the strongest skid or rev
    // true = kicks: the trigger pushes back hard tick_hz times a second
    // (sent by the plugin), false = the pad's own vibration mode (can whine)
    bool tick_pulse = true;
    // In the driver seat with the engine off: true = both triggers free,
    // false = as the game sets them.
    bool engine_off_free = true;
};

// What the game is doing, from the script tick.
struct Inputs {
    bool driving = false;        // in the driver seat with the engine running
    std::uint8_t tick = 0;       // 0 = no ticks, 1..8 how hard to tick
    bool parked = false;         // in the driver seat with the engine off
    bool tick_on = true;         // kicks: in the push half of a kick
};

// Per trigger: what larp last wanted, whether the pad holds ours, and what
// the pad holds (so an effect is only sent when it changes).
struct Slot {
    Effect larp{};               // 0 = larp never said
    bool overriding = false;
    Effect pad{};                // 0 = not known
};

struct State {
    Slot r2, l2;
};

// The R2 and L2 effects to put on the pad; `set` false = larp's own.
struct Plan {
    bool r2_set = false, l2_set = false;
    Effect r2{}, l2{};
};

inline bool is_resistance(const Effect& e)
{
    return e[0] == kModeFeedback;
}

inline Effect throttle_effect(const Config& cfg, const State& st)
{
    Effect e = (cfg.copy_brake && is_resistance(st.l2.larp)) ? st.l2.larp : encode_curve(cfg.curve);
    return scale_feedback(e, cfg.strength);
}

inline Plan plan(const Config& cfg, const Inputs& in, const State& st)
{
    Plan p;
    if (cfg.enabled && in.parked && !in.driving && cfg.engine_off_free) {
        // Engine off: no resistance at all, whatever the game sets.
        p.r2_set = p.l2_set = true;
        p.r2 = p.l2 = Effect{kModeOff};
        return p;
    }
    if (!cfg.enabled || !in.driving)
        return p;
    if (cfg.ticks && in.tick > 0) {
        int amp = (cfg.tick_strength * in.tick + 4) / 8;
        if (amp < 1) amp = 1;
        if (amp > 8) amp = 8;
        if (!cfg.tick_pulse) {
            const Effect t = encode_ticks(static_cast<std::uint8_t>(amp),
                                          static_cast<std::uint8_t>(cfg.tick_hz));
            p.r2_set = p.l2_set = true;
            p.r2 = p.l2 = t;
            return p;
        }
        if (in.tick_on) {
            // The push of a kick: hard over the whole pull. Resistance needs
            // far more than vibration to be felt, so a kick starts near
            // tick_strength and only the lightest skids go a little softer.
            int push = cfg.tick_strength - (8 - in.tick) / 3;   // tick 8: full, tick 2: -2
            if (push < 1) push = 1;
            if (push > 8) push = 8;
            Curve z{};
            z.fill(static_cast<std::uint8_t>(push));
            p.r2_set = p.l2_set = true;
            p.r2 = p.l2 = encode_curve(z);
            return p;
        }
        // Between kicks: the car's normal feel.
    }
    p.r2_set = true;
    p.r2 = throttle_effect(cfg, st);
    if (cfg.brake_custom) {
        p.l2_set = true;
        p.l2 = scale_feedback(encode_curve(cfg.brake_curve), cfg.brake_strength);
    }
    return p;
}

// Puts one trigger's planned effect (or larp's, to hand it back) in the report.
// Only sends an effect the pad doesn't already hold: resending the same one
// makes the trigger motor re-engage, which can be heard.
inline bool place(std::uint8_t* r, int c, std::uint8_t flag, int at, bool set, const Effect& want, Slot& s)
{
    const bool larp_sends = (r[c] & flag) != 0;
    if (larp_sends)
        std::memcpy(s.pad.data(), r + c + at, 11);
    Effect e;
    if (set) {
        e = want;
        s.overriding = true;
    } else if (s.overriding) {
        e = s.larp[0] != 0 ? s.larp : Effect{kModeOff};
        s.overriding = false;
    } else {
        return false;
    }
    if (s.pad == e)
        return false;            // larp's bytes (if any) already say the same
    r[c] |= flag;
    std::memcpy(r + c + at, e.data(), 11);
    s.pad = e;
    return true;
}

inline bool apply(std::uint8_t* r, std::size_t len, const Plan& p, State& st)
{
    const int c = common_offset(r, len);
    if (c < 0)
        return false;
    bool changed = place(r, c, kFlagR2, 10, p.r2_set, p.r2, st.r2);
    changed |= place(r, c, kFlagL2, 21, p.l2_set, p.l2, st.l2);
    if (changed && c == 3)
        fix_bt_crc(r);
    return changed;
}

// Rewrites one report larp sends, in place. Returns true when it changed it.
inline bool rewrite(std::uint8_t* r, std::size_t len, const Config& cfg, const Inputs& in, State& st)
{
    const int c = common_offset(r, len);
    if (c < 0)
        return false;
    if (r[c] & kFlagL2)
        std::memcpy(st.l2.larp.data(), r + c + 21, 11);
    if (r[c] & kFlagR2)
        std::memcpy(st.r2.larp.data(), r + c + 10, 11);
    return apply(r, len, plan(cfg, in, st), st);
}

// Clears a copy of a report larp sent down to its header (motors, haptics and
// light bar untouched), then puts in what the plan says. For changes between
// larp's own reports. False when there is nothing to send.
inline bool triggers_only_report(std::uint8_t* r, std::size_t len, const Config& cfg, const Inputs& in,
                                 State& st)
{
    const int c = common_offset(r, len);
    if (c < 0)
        return false;
    std::memset(r + c, 0, (c == 3 ? 74 : len) - c);
    if (c == 3) {
        r[1] = 0x00;
        r[2] = 0x10;
    }
    return apply(r, len, plan(cfg, in, st), st);
}

// The triggers' positions (0..255) from a DualSense input report, or false.
inline bool read_triggers(const std::uint8_t* r, std::size_t len, std::uint8_t& l2, std::uint8_t& r2)
{
    if (r[0] == 0x01 && len >= 32) {       // USB
        l2 = r[5];
        r2 = r[6];
        return true;
    }
    if (r[0] == 0x31 && len >= 32) {       // Bluetooth, full report
        l2 = r[6];
        r2 = r[7];
        return true;
    }
    if (r[0] == 0x01 && len >= 10) {       // Bluetooth, short report
        l2 = r[8];
        r2 = r[9];
        return true;
    }
    return false;
}

// ---- Every car its own feel ----
//
// The vehicle type's settings are the starting point. Each car then gets
// shaped by what the game knows about it: its weight, its top speed, and a
// small twist of its own derived from its model (the same every time).

struct CarStats {
    std::uint64_t model = 0;     // 64-bit model hash
    float mass = 0;              // kg, 0 = unknown
    float top_speed = 0;         // m/s, 0 = unknown
};

// Moves a curve's resistance `by` zones later (+) or earlier (-), keeping
// the strongest end zone so a curve never loses its finish.
inline Curve shift_curve(const Curve& c, int by)
{
    if (by == 0)
        return c;
    Curve out{};
    for (int i = 0; i < 10; ++i) {
        int from = i - by;
        if (from < 0)
            out[i] = 0;
        else if (from > 9)
            out[i] = c[9];
        else
            out[i] = c[from];
    }
    if (by > 0) {
        std::uint8_t end = 0;
        for (int i = 10 - by; i < 10; ++i)
            if (c[i] > end) end = c[i];
        if (out[9] < end) out[9] = end;
    }
    return out;
}

// Adds `d` to zone `z` when that zone has resistance (stays 1..8).
inline void nudge(Curve& c, int z, int d)
{
    if (c[z] == 0)
        return;
    int v = c[z] + d;
    c[z] = static_cast<std::uint8_t>(v < 1 ? 1 : (v > 8 ? 8 : v));
}

// A well-mixed 64-bit value from the model hash (splitmix64).
inline std::uint64_t mix(std::uint64_t x)
{
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

inline float clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }

inline Config personalize(Config c, const CarStats& s)
{
    // 0 = light (a bike, ~250 kg) .. 1 = heavy (a truck, ~5000 kg); cars ~0.3..0.6.
    float heavy = 0.45f;
    if (s.mass > 1.0f) {
        // log scale without <cmath>: count doublings from 250 kg.
        float m = s.mass / 250.0f, d = 0;
        while (m >= 2.0f) { m *= 0.5f; d += 1.0f; }
        d += m - 1.0f;                       // rough fractional doubling
        heavy = clamp01(d / 4.3f);           // 250 kg -> 0, ~5000 kg -> 1
    }
    // 0 = slow (~25 m/s) .. 1 = very fast (~75 m/s).
    const float fast = s.top_speed > 1.0f ? clamp01((s.top_speed - 25.0f) / 50.0f) : 0.5f;

    const std::uint64_t r = mix(s.model);
    auto pick = [&](int shift, int n) { return static_cast<int>((r >> shift) % static_cast<std::uint64_t>(n)); };

    // Throttle: heavier cars push back harder; faster cars build later.
    c.strength = c.strength * (85 + static_cast<int>(heavy * 35.0f)) / 100;
    int t_shift = (fast > 0.7f ? 1 : 0) - (fast < 0.2f ? 1 : 0) + (pick(0, 3) - 1);
    if (t_shift > 1) t_shift = 1;
    if (t_shift < -1) t_shift = -1;
    c.curve = shift_curve(c.curve, t_shift);
    nudge(c.curve, 3 + pick(4, 5), pick(8, 2) ? 1 : -1);
    nudge(c.curve, 5 + pick(12, 5), pick(16, 2) ? 1 : -1);

    // Brake: heavier cars bite later and harder; faster cars bite earlier.
    c.brake_strength = c.brake_strength * (90 + static_cast<int>(heavy * 30.0f)) / 100;
    int b_shift = (heavy > 0.7f ? 1 : 0) - (fast > 0.65f ? 1 : 0) + (pick(20, 4) == 0 ? 1 : 0);
    if (b_shift > 1) b_shift = 1;
    if (b_shift < -1) b_shift = -1;
    c.brake_curve = shift_curve(c.brake_curve, b_shift);
    nudge(c.brake_curve, 2 + pick(24, 6), pick(28, 2) ? 1 : -1);

    // Ticks: heavier cars kick slower and harder, like a heavier rifle; each
    // model fires at its own rate.
    c.tick_hz += pick(32, 5) - 2 - static_cast<int>(heavy * 3.0f);
    if (c.tick_hz < 5) c.tick_hz = 5;
    if (c.tick_hz > 20) c.tick_hz = 20;
    c.tick_strength += (heavy > 0.65f ? 1 : 0) - (heavy < 0.15f ? 1 : 0);
    if (c.tick_strength < 1) c.tick_strength = 1;
    if (c.tick_strength > 8) c.tick_strength = 8;
    return c;
}

// How hard to tick (0..8) from the car's motion and the throttle.
// side/forward: m/s across and along the car; throttle 0..1.
struct TickInputs {
    float side = 0, forward = 0, throttle = 0;
    bool burnout = false;
};

inline std::uint8_t tick_level(const TickInputs& t)
{
    float level = 0;
    const float aside = t.side < 0 ? -t.side : t.side;
    const float afwd = t.forward < 0 ? -t.forward : t.forward;
    const float speed2 = aside * aside + afwd * afwd;
    // Skid: sliding sideways at more than 2.5 m/s and a real angle.
    if (speed2 > 16.0f && aside > 2.5f && aside > 0.27f * afwd) {   // ~15 degrees
        float k = aside / (afwd + aside);                           // 0.21 at 15 deg, 0.5 at 45
        level = 3.0f + 5.0f * (k - 0.21f) / 0.29f;                  // 3 at 15 deg, 8 at 45+
    }
    // Revs: throttle near the floor while barely moving (revving, launch).
    if (t.throttle > 0.85f && afwd < 2.5f) {
        float r = 4.0f + (t.throttle - 0.85f) / 0.15f * 4.0f;       // 4..8
        if (r > level) level = r;
    }
    if (t.burnout && level < 8.0f)
        level = 8.0f;
    if (level > 8.0f) level = 8.0f;
    return static_cast<std::uint8_t>(level + 0.5f);
}

} // namespace tf
