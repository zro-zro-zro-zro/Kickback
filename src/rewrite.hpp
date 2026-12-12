// Kickback: the report logic, kept free of Windows calls so it can be tested.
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
inline Effect encode_ticks(std::uint8_t amplitude, std::uint8_t hz, int from_zone = 0)
{
    if (amplitude == 0 || hz == 0)
        return Effect{kModeOff};
    Curve z{};
    for (int i = from_zone < 0 ? 0 : (from_zone > 9 ? 9 : from_zone); i < 10; ++i)
        z[i] = amplitude;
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
    int tick_hz = 10;            // knocks per second for an average car (heavier: slower)
    int tick_from = 4;           // recoil/buzz: knocks from this zone (0..9) of the pull on
    int tick_strength = 8;       // 1..8: how hard a kick pushes at the strongest skid or rev
    // tick_feel: recoil (default) = the pad's vibration mode at full strength,
    // a hard knock tick_hz times a second at any trigger position; buzz = the same,
    // softer with lighter skids; kick = resistance pushes sent by the plugin
    // (only felt while the trigger moves).
    bool tick_pulse = false;
    bool tick_recoil = true;
    // In the driver seat with the engine off: true = both triggers free,
    // false = as the game sets them.
    bool engine_off_free = true;
    // The ground changes the knocks: loose or soft ground gives softer, slower
    // knocks than tarmac, as tyres do on it.
    bool surfaces = true;
    // The car's own resistance in the pad's simple mode (0x01), which takes a
    // force of 0..255 rather than 8 steps, so every car can differ: set by
    // personalize() from the car's stats. start = where in the pull it begins
    // (0..255), force = how hard (0..255).
    bool rigid = false;
    int t_start = 0, t_force = 40;
    int b_start = 20, b_force = 90;
};

// What the tyres are on, by how a slide feels on it in a real car.
enum class Surface : std::uint8_t {
    Grip,   // tarmac, concrete, stone, metal, wood: sharp, hard tyre judder
    Loose,  // gravel, dirt tracks, hard mud, packed sand: the car slides, a softer rumble
    Soft,   // loose sand, deep mud, snow: the tyres plough, dull and slow
    Grass,  // grass, moss: slippery and smooth, little judder
    Ice,    // ice: almost none
};

// The game's material names as hashes (Jenkins one-at-a-time, case-insensitive).
constexpr std::uint32_t joaat(const char* s)
{
    std::uint32_t h = 0;
    for (; *s; ++s) {
        char c = *s;
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
        h += static_cast<std::uint8_t>(c);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

// The surface of a ground material; anything not listed counts as grip.
inline Surface surface_of(std::uint32_t material)
{
    struct M {
        std::uint32_t hash;
        Surface s;
    };
    static constexpr M kList[] = {
        {joaat("GRAVEL_SMALL"), Surface::Loose}, {joaat("GRAVEL_LARGE"), Surface::Loose},
        {joaat("GRAVEL_DEEP"), Surface::Loose}, {joaat("GRAVEL_TRAIN_TRACK"), Surface::Loose},
        {joaat("DIRT_TRACK"), Surface::Loose}, {joaat("MUD_HARD"), Surface::Loose},
        {joaat("SAND_COMPACT"), Surface::Loose}, {joaat("SAND_TRACK"), Surface::Loose},
        {joaat("CLAY_HARD"), Surface::Loose}, {joaat("ROCK_MOSSY"), Surface::Loose},
        {joaat("SAND_LOOSE"), Surface::Soft}, {joaat("SAND_WET"), Surface::Soft},
        {joaat("SAND_DRY_DEEP"), Surface::Soft}, {joaat("SAND_WET_DEEP"), Surface::Soft},
        {joaat("SAND_UNDERWATER"), Surface::Soft}, {joaat("MUD_SOFT"), Surface::Soft},
        {joaat("MUD_DEEP"), Surface::Soft}, {joaat("MUD_POTHOLE"), Surface::Soft},
        {joaat("MUD_UNDERWATER"), Surface::Soft}, {joaat("CLAY_SOFT"), Surface::Soft},
        {joaat("MARSH"), Surface::Soft}, {joaat("MARSH_DEEP"), Surface::Soft},
        {joaat("SOIL"), Surface::Soft}, {joaat("SNOW_LOOSE"), Surface::Soft},
        {joaat("SNOW_COMPACT"), Surface::Soft}, {joaat("SNOW_DEEP"), Surface::Soft},
        {joaat("SNOW_TARMAC"), Surface::Soft}, {joaat("LEAVES"), Surface::Soft},
        {joaat("GRASS"), Surface::Grass}, {joaat("GRASS_SHORT"), Surface::Grass},
        {joaat("GRASS_LONG"), Surface::Grass}, {joaat("HAY"), Surface::Grass},
        {joaat("MOSS"), Surface::Grass},
        {joaat("ICE"), Surface::Ice}, {joaat("ICE_TARMAC"), Surface::Ice},
    };
    for (const M& m : kList)
        if (m.hash == material)
            return m.s;
    return Surface::Grip;
}

inline const char* surface_name(Surface s)
{
    switch (s) {
    case Surface::Loose: return "loose";
    case Surface::Soft: return "soft";
    case Surface::Grass: return "grass";
    case Surface::Ice: return "ice";
    default: return "grip";
    }
}

// What the game is doing, from the script tick.
struct Inputs {
    bool driving = false;        // in the driver seat with the engine running
    std::uint8_t tick = 0;       // 0 = no ticks, 1..8 how hard to tick
    bool parked = false;         // in the driver seat with the engine off
    bool tick_on = true;         // kicks: in the push half of a kick
    Surface surface = Surface::Grip;  // the ground under the car
    std::uint8_t brake_pos = 0;  // how far L2 is pressed, 0..255 (read from the pad)
    std::uint8_t throttle_pos = 0; // how far R2 is pressed, 0..255 (read from the pad)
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

// The pad's simple resistance: from `start` (0..255 of the pull) at `force` (0..255).
inline Effect encode_rigid(int start, int force)
{
    Effect e{};
    if (force <= 0)
        return Effect{kModeOff};
    e[0] = 0x01;
    e[1] = static_cast<std::uint8_t>(start < 0 ? 0 : (start > 255 ? 255 : start));
    e[2] = static_cast<std::uint8_t>(force > 255 ? 255 : force);
    return e;
}

inline int scaled(int force, int percent) { return (force * percent + 50) / 100; }

// The throttle: the car's force over the first 80% of the pull; over the last
// 20% it drops to a quarter (by 90%), so holding it floored on a long drive is
// comfortable (a real accelerator also takes less force to hold than to push).
inline Effect real_throttle(const Config& cfg, const Inputs& in)
{
    const int full = scaled(cfg.t_force, cfg.strength);
    const float p = static_cast<float>(in.throttle_pos) / 255.0f;
    float share = 1.0f;
    if (p > 0.8f)
        share = p >= 0.9f ? 0.25f : 1.0f - 0.75f * (p - 0.8f) / 0.1f; // 100% at 80% down, 25% from 90%
    int f = static_cast<int>(static_cast<float>(full) * share + 0.5f);
    if (f < 1) f = 1;
    return encode_rigid(cfg.t_start, f);
}

// A real brake pedal, by how far it is pressed: a short free travel against a
// light return spring, then the force rises slowly while the pads close up and
// climbs ever faster once they clamp, reaching the car's full brake force at
// the end of the pull. The pad's simple mode holds one force, so this is sent
// again as the trigger moves.
inline Effect real_brake(const Config& cfg, const Inputs& in)
{
    const int full = scaled(cfg.b_force, cfg.brake_strength);
    const float p = static_cast<float>(in.brake_pos) / 255.0f;
    const float bite = static_cast<float>(cfg.b_start) / 255.0f;  // the end of the free travel
    float share;
    if (p <= bite) {
        share = 0.06f;                                    // return spring only
    } else {
        const float u = (p - bite) / (1.0f - bite);       // 0 at the bite point, 1 at the floor
        share = 0.12f + 0.88f * u * u * (0.55f + 0.45f * u); // slow, then steep
    }
    int f = static_cast<int>(static_cast<float>(full) * share + 0.5f);
    if (f < 1) f = 1;
    return encode_rigid(0, f);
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
            int hz = cfg.tick_hz;
            if (cfg.tick_recoil) {
                // The harder the slide, the harder and a little faster the knocks:
                // half strength on a light skid, all of it on a full drift.
                // a light skid ~40% of the car's strength and 80% of its rate, a full drift all of both
                const float d = static_cast<float>(in.tick) / 8.0f;
                amp = static_cast<int>(static_cast<float>(cfg.tick_strength) * (0.25f + 0.75f * d) + 0.5f);
                hz = static_cast<int>(static_cast<float>(cfg.tick_hz) * (0.7f + 0.3f * d) + 0.5f);
                if (cfg.surfaces) {
                    // strength, knocks per second: off tarmac a slide judders less
                    static constexpr int kSoften[5][2] = {{0, 0}, {-2, -3}, {-3, -4}, {-3, -2}, {-5, -5}};
                    const int i = static_cast<int>(in.surface);
                    amp += kSoften[i][0];
                    hz += kSoften[i][1];
                }
                if (hz < 2) hz = 2;
            }
            if (amp < 1) amp = 1;
            if (amp > 8) amp = 8;
            const Effect t = encode_ticks(static_cast<std::uint8_t>(amp), static_cast<std::uint8_t>(hz), cfg.tick_from);
            p.r2_set = p.l2_set = true;
            p.r2 = p.l2 = t;
            if (cfg.rigid && cfg.brake_custom && in.brake_pos > 140) {
                // Braking hard while the tyres slide: ABS. The pedal pulses
                // quickly against the foot (about 15 times a second) all along the pull.
                int a = amp + 1;
                if (a > 8) a = 8;
                p.l2 = encode_ticks(static_cast<std::uint8_t>(a), 15, 0);
            }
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
    if (cfg.rigid) {
        p.r2_set = true;
        p.r2 = real_throttle(cfg, in);
        if (cfg.brake_custom) {
            p.l2_set = true;
            p.l2 = real_brake(cfg, in);
        }
        return p;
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
// shaped by what the game knows about it: its weight, top speed, tyre grip and length.

struct CarStats {
    std::uint64_t model = 0;     // 64-bit model hash
    float mass = 0;              // kg, 0 = unknown
    float top_speed = 0;         // m/s, 0 = unknown
    float traction = 0;          // the game's tyre grip, 0 = unknown
    float length = 0;            // m, 0 = unknown
};

// Moves a curve `by` zones later (+) or earlier (-), any fraction of a zone,
// and multiplies its resistance by `gain`: a car's own stats move and scale its
// type's curve smoothly, so cars only a little apart come out a little apart.
inline Curve reshape(const Curve& c, float by, float gain)
{
    Curve out{};
    float carry = 0.0f;    // rounding left over, passed to the next zone, so a
                           // tenth of a level still shows somewhere in the pull
    std::uint8_t tail = 0; // the strongest zone pushed past the end stays as the finish
    for (int i = 0; i < 10; ++i)
        if (static_cast<float>(i) > 9.0f - by && c[i] > tail)
            tail = c[i];
    for (int i = 0; i < 10; ++i) {
        const float x = static_cast<float>(i) - by;
        float v;
        if (x <= 0.0f) {
            v = x < -0.999f ? 0.0f : static_cast<float>(c[0]) * (1.0f + x);
        } else if (x >= 9.0f) {
            v = c[9];
        } else {
            const int a = static_cast<int>(x);
            const float f = x - static_cast<float>(a);
            v = static_cast<float>(c[a]) * (1.0f - f) + static_cast<float>(c[a + 1]) * f;
        }
        if (i == 9 && v < tail)
            v = tail;
        v *= gain;
        int q = 0;
        if (v > 0.0f) {
            const float want = v + carry;
            q = static_cast<int>(want + 0.5f);
            if (q < 1) q = 1;          // a trace of resistance stays a trace
            if (q > 8) q = 8;
            carry = want - static_cast<float>(q);
        }
        out[i] = static_cast<std::uint8_t>(q > 8 ? 8 : q);
    }
    return out;
}

inline float clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }

// log2 without <cmath>, good to a few percent: enough for weights.
inline float log2_rough(float v)
{
    if (!(v > 0.0f)) return 0.0f;
    float d = 0.0f;
    while (v >= 2.0f) { v *= 0.5f; d += 1.0f; }
    while (v < 1.0f) { v *= 2.0f; d -= 1.0f; }
    const float x = v - 1.0f;
    return d + x * (1.4427f + x * (-0.7213f + x * 0.2787f)); // log2(1 + x) on [0, 1), within ~0.01
}

inline int round_int(float v) { return static_cast<int>(v < 0 ? v - 0.5f : v + 0.5f); }

// Every number here comes from the car's stats, nothing random: two cars with
// the same stats feel the same, and any difference in weight, speed, grip or
// size moves the feel by as much.
inline Config personalize(Config c, const CarStats& s)
{
    // 0 = light (900 kg: small cars, bikes) .. 1 = heavy (2600 kg: big vans, trucks), log scale,
    // spread over the weights road cars really have, so 1300 kg (~0.35) and 1700 kg (~0.6)
    // are clearly apart.
    const float heavy = s.mass > 1.0f ? clamp01(log2_rough(s.mass / 900.0f) / 1.53f) : 0.45f;
    // 0 = slow (~90 km/h) .. 1 = very fast (~270 km/h).
    const float fast = s.top_speed > 1.0f ? clamp01((s.top_speed - 25.0f) / 50.0f) : 0.5f;
    // 0 = little grip .. 1 = a lot (the game's tyre traction).
    const float grip = s.traction > 0.05f ? clamp01((s.traction - 1.0f) / 2.0f) : 0.5f;
    // 0 = short (3.5 m) .. 1 = long (8 m).
    const float big = s.length > 0.5f ? clamp01((s.length - 3.5f) / 4.5f) : 0.35f;

    // The type's curves give only the shape; how hard they get is the car's own:
    // the strongest zone ends up at `peak` (1..8), times the ini's strength.
    auto top = [](const Curve& k) { int m = 0; for (auto v : k) if (v > m) m = v; return m < 1 ? 1 : m; };

    // Throttle: a heavier, bigger car pushes back harder; a faster car has a
    // long pedal that builds late. Light car ~3, heavy van ~8.
    const float t_peak = 1.8f + 6.0f * heavy + 1.0f * big - 0.6f * fast;
    const float t_by = 1.6f * (fast - 0.5f) + 0.8f * (heavy - 0.5f);
    c.curve = reshape(c.curve, t_by, t_peak / static_cast<float>(top(c.curve)));

    // Brake: weight needs more force and bites later; grippy tyres and fast
    // cars (bigger brakes) bite earlier and firmer. Light car ~4, heavy ~8.
    const float b_peak = 2.6f + 4.5f * heavy + 1.0f * grip + 0.8f * fast;
    const float b_by = 1.5f * (heavy - 0.5f) - 1.0f * (grip - 0.5f) - 0.8f * (fast - 0.5f);
    c.brake_curve = reshape(c.brake_curve, b_by, b_peak / static_cast<float>(top(c.brake_curve)));

    // The pad's simple mode, which the controller follows (force 0..255): every
    // kilogram, km/h and centimetre moves it. A small car ~3, normal cars
    // ~10..50, a big van ~200.
    c.rigid = true;
    // Force by ratios: how hard a pedal feels goes by how many times harder it
    // is, so each stat multiplies it. Normal cars ~10..50, vans and trucks 150+.
    auto times2 = [](float x) { // 2^x without <cmath>
        float r = 1.0f;
        while (x >= 1.0f) { r *= 2.0f; x -= 1.0f; }
        while (x < 0.0f) { r *= 0.5f; x += 1.0f; }
        return r * (1.0f + x * (0.6931f + x * (0.2402f + x * 0.0666f)));
    };
    // The same weight scale, but not stopping at 2600 kg (a 4500 kg bus ~1.5, a
    // 9000 kg truck ~2.2), so the big ones differ too.
    const float mass_x = s.mass > 1.0f ? log2_rough((s.mass < 900.0f ? 900.0f : s.mass) / 900.0f) / 1.53f : 0.45f;
    // The force each car ends up with, tuned by hand on reference vehicles:
    // a car's raw value (from its stats above) is placed between the two
    // nearest reference points, on a ratio scale, so every car still gets its
    // own force. The raw values are those of a 950 kg small car, a 1490 kg pickup,
    // a 1875 kg sedan, a 2325 kg van and a 4535 kg bus.
    struct P { float raw, force; };
    auto place = [&times2](float f, const P* p, int n) {
        if (f <= p[0].raw) return p[0].force * f / p[0].raw;
        for (int i = 1; i < n; ++i)
            if (f < p[i].raw) {
                const float t = log2_rough(f / p[i - 1].raw) / log2_rough(p[i].raw / p[i - 1].raw);
                return p[i - 1].force * times2(t * log2_rough(p[i].force / p[i - 1].force));
            }
        return p[n - 1].force;
    };
    // Throttle: small car 12, pickup 68, big sedan 80, van 85, bus and truck 91.
    static constexpr P kThrottle[] = {{5.76f, 12}, {27.77f, 68}, {58.6f, 80}, {165.5f, 85}, {2984, 91}};
    // Brake: small car 18, then the same as the throttle up to the van; buses
    // and trucks lighter (75).
    static constexpr P kBrake[] = {{8.28f, 18}, {38.0f, 68}, {85.13f, 80}, {150.75f, 85}, {1132, 75}};
    c.t_force = round_int(place(times2(2.4f + 5.2f * mass_x + 1.2f * (big - 0.35f) - 2.0f * (fast - 0.5f)), kThrottle, 5));
    c.t_start = round_int(10.0f + 50.0f * fast - 15.0f * heavy);                 // fast cars: free travel first
    c.b_force = round_int(place(times2(3.4f + 4.9f * mass_x + 1.0f * (grip - 0.5f) + 1.0f * (fast - 0.5f)), kBrake, 5));
    c.b_start = round_int(15.0f + 40.0f * heavy - 20.0f * grip - 10.0f * fast); // the bite point
    auto cl = [](int& v, int lo, int hi) { v = v < lo ? lo : (v > hi ? hi : v); };
    cl(c.t_force, 1, 255); cl(c.t_start, 0, 200); cl(c.b_force, 1, 255); cl(c.b_start, 0, 200);

    // Knocks on a full drift: heavier cars knock slower and harder; grippy
    // tyres let go with a sharper, quicker judder. From the ini's 10 a second
    // and strength 8: light car ~14/s x4, heavy ~6/s x8.
    c.tick_hz = round_int(static_cast<float>(c.tick_hz) * (1.45f - 0.85f * heavy + 0.2f * (grip - 0.5f)));
    if (c.tick_hz < 4) c.tick_hz = 4;
    if (c.tick_hz > 20) c.tick_hz = 20;
    c.tick_strength = round_int(static_cast<float>(c.tick_strength) * (0.5f + 0.5f * heavy + 0.1f * (grip - 0.5f)));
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
