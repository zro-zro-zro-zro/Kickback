// Tests the report logic against reports built the way larp builds them
// (playstation.rs rumble_report_with_lightbar).
#include "../src/rewrite.hpp"

#include <cstdio>
#include <vector>

static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

using namespace tf;

// larp's report: flags 0x03, plus 0x04/0x08 for each trigger that carries an effect.
static std::vector<std::uint8_t> larp_report(bool bt, const Effect* right, const Effect* left)
{
    std::vector<std::uint8_t> r(bt ? 78 : 48, 0);
    int c;
    if (bt) { r[0] = 0x31; r[1] = 0; r[2] = 0x10; c = 3; } else { r[0] = 0x02; c = 1; }
    r[c] = 0x03;
    r[c + 2] = 0x40; r[c + 3] = 0x20; // motors
    if (right) { r[c] |= 0x04; std::memcpy(&r[c + 10], right->data(), 11); }
    if (left) { r[c] |= 0x08; std::memcpy(&r[c + 21], left->data(), 11); }
    if (bt) fix_bt_crc(r.data());
    return r;
}

static bool bt_crc_ok(const std::vector<std::uint8_t>& r)
{
    std::vector<std::uint8_t> copy = r;
    fix_bt_crc(copy.data());
    return std::memcmp(copy.data() + 74, r.data() + 74, 4) == 0;
}

static bool same(const std::uint8_t* a, const Effect& e) { return std::memcmp(a, e.data(), 11) == 0; }

int main()
{
    // The material hash: Jenkins one-at-a-time, as the game hashes names ("adder" is 0xB779A091).
    CHECK(joaat("adder") == 0xB779A091u && joaat("ADDER") == 0xB779A091u);
    CHECK(surface_of(joaat("GRAVEL_SMALL")) == Surface::Loose && surface_of(joaat("GRASS")) == Surface::Grass && surface_of(12345u) == Surface::Grip);
    const std::uint8_t digits[] = {'1','2','3','4','5','6','7','8','9'};
    CHECK(~crc32(digits, 9) == 0xCBF43926u);

    const Effect brake = encode_curve({0, 0, 0, 2, 3, 5, 5, 3, 2, 2});
    // larp's own test: the heavy brake curve encodes to 0x21 with zones 3..9 active.
    CHECK(brake[0] == 0x21 && brake[1] == 0xF8 && brake[2] == 0x03);
    const Effect notch{0x25, 0x80, 0x01, 0x07};
    const Effect off{0x05};

    // Ticks: vibration over all zones, frequency at byte 9 (larp's layout).
    {
        Effect t = encode_ticks(6, 11);
        CHECK(t[0] == 0x26 && t[1] == 0xFF && t[2] == 0x03 && t[9] == 11);
        std::uint32_t packed; std::memcpy(&packed, &t[3], 4);
        CHECK(((packed >> 0) & 7) == 5 && ((packed >> 27) & 7) == 5);
        CHECK(encode_ticks(0, 11)[0] == 0x05);
    }

    for (bool bt : {false, true}) {
        const int c = bt ? 3 : 1;
        Config cfg;
        State st;
        Inputs foot{}, drive{true, 0}, skid{true, 8};

        // Driver seat, engine off: both triggers forced free, whatever larp sends.
        {
            State ps;
            Inputs parked{};
            parked.parked = true;
            auto q = larp_report(bt, &brake, &brake);
            CHECK(rewrite(q.data(), q.size(), cfg, parked, ps));
            CHECK((q[c] & 0x0C) == 0x0C && q[c + 10] == 0x05 && q[c + 21] == 0x05);
            if (bt) CHECK(bt_crc_ok(q));
            // Engine starts: our effects replace the free triggers.
            q = larp_report(bt, nullptr, nullptr);
            CHECK(rewrite(q.data(), q.size(), cfg, drive, ps));
            CHECK(q[c + 10] == 0x21);
            // Engine off again, then out of the car: larp's own come back.
            q = larp_report(bt, nullptr, nullptr);
            CHECK(rewrite(q.data(), q.size(), cfg, parked, ps));
            CHECK(q[c + 10] == 0x05 && q[c + 21] == 0x05);
            q = larp_report(bt, nullptr, nullptr);
            CHECK(rewrite(q.data(), q.size(), cfg, foot, ps));
            CHECK(same(&q[c + 10], brake) && same(&q[c + 21], brake));
            // engine_off=game: left to larp.
            Config g = cfg;
            g.engine_off_free = false;
            State gs;
            q = larp_report(bt, &brake, &brake);
            auto b0 = q;
            CHECK(!rewrite(q.data(), q.size(), g, parked, gs));
            CHECK(q == b0);
        }

        // On foot: untouched.
        auto r = larp_report(bt, &notch, nullptr);
        auto before = r;
        CHECK(!rewrite(r.data(), r.size(), cfg, foot, st));
        CHECK(r == before);

        // Driving, default config: R2 takes the game's brake, L2 stays larp's.
        r = larp_report(bt, &notch, &brake);
        CHECK(rewrite(r.data(), r.size(), cfg, drive, st));
        CHECK(same(&r[c + 10], brake) && same(&r[c + 21], brake));
        CHECK(r[c + 2] == 0x40 && r[c + 3] == 0x20);
        if (bt) CHECK(bt_crc_ok(r));

        // Custom brake curve: L2 gets it, different from R2.
        cfg.brake_custom = true;
        cfg.brake_curve = {0, 2, 4, 6, 7, 7, 6, 5, 4, 4};
        r = larp_report(bt, nullptr, nullptr);
        CHECK(rewrite(r.data(), r.size(), cfg, drive, st));
        CHECK(r[c] & 0x08);
        CHECK(same(&r[c + 21], encode_curve(cfg.brake_curve)));
        CHECK(!(r[c] & 0x04)); // R2 unchanged (still the game's L2 copy): not resent
        if (bt) CHECK(bt_crc_ok(r));

        // Nothing changed: nothing resent, report untouched.
        r = larp_report(bt, nullptr, nullptr);
        before = r;
        CHECK(!rewrite(r.data(), r.size(), cfg, drive, st));
        CHECK(r == before);

        // Skid, kicks: the push is firm over the whole pull on both triggers...
        cfg.tick_pulse = true;
        r = larp_report(bt, nullptr, nullptr);
        CHECK(rewrite(r.data(), r.size(), cfg, skid, st));
        CHECK(r[c + 10] == 0x21 && r[c + 11] == 0xFF && r[c + 12] == 0x03);
        CHECK(r[c + 21] == 0x21 && r[c + 22] == 0xFF && r[c + 23] == 0x03);
        if (bt) CHECK(bt_crc_ok(r));
        // ...and between kicks, the car's normal feel comes back.
        Inputs between = skid;
        between.tick_on = false;
        r = larp_report(bt, nullptr, nullptr);
        CHECK(rewrite(r.data(), r.size(), cfg, between, st));
        CHECK(same(&r[c + 10], brake) && same(&r[c + 21], encode_curve(cfg.brake_curve)));

        // Skid, recoil (the default): knocks from halfway down, half as hard and a
        // little slower on a light skid...
        cfg.tick_pulse = false;
        Inputs light = skid;
        light.tick = 2;
        r = larp_report(bt, nullptr, nullptr);
        CHECK(rewrite(r.data(), r.size(), cfg, light, st));
        CHECK(same(&r[c + 10], encode_ticks(4, 8, 4)) && same(&r[c + 21], encode_ticks(4, 8, 4)));
        if (bt) CHECK(bt_crc_ok(r));
        // ...full strength and a little faster on a full drift.
        Inputs full = skid;
        full.tick = 8;
        r = larp_report(bt, nullptr, nullptr);
        CHECK(rewrite(r.data(), r.size(), cfg, full, st));
        CHECK(same(&r[c + 10], encode_ticks(8, 10, 4)) && same(&r[c + 21], encode_ticks(8, 10, 4)));
        // On gravel the same drift knocks softer and slower; on ice barely.
        full.surface = Surface::Loose;
        r = larp_report(bt, nullptr, nullptr);
        CHECK(rewrite(r.data(), r.size(), cfg, full, st));
        CHECK(same(&r[c + 10], encode_ticks(6, 7, 4)));
        full.surface = Surface::Ice;
        r = larp_report(bt, nullptr, nullptr);
        CHECK(rewrite(r.data(), r.size(), cfg, full, st));
        CHECK(same(&r[c + 10], encode_ticks(3, 5, 4)));
        // surfaces=0: the ground doesn't matter.
        cfg.surfaces = false;
        r = larp_report(bt, nullptr, nullptr);
        CHECK(rewrite(r.data(), r.size(), cfg, full, st));
        CHECK(same(&r[c + 10], encode_ticks(8, 10, 4)));
        cfg.surfaces = true;
        full.surface = Surface::Grip;
        // Buzz: softer on the light skid, at tick_hz.
        cfg.tick_recoil = false;
        r = larp_report(bt, nullptr, nullptr);
        CHECK(rewrite(r.data(), r.size(), cfg, light, st));
        CHECK(same(&r[c + 10], encode_ticks(2, 10, 4)));
        cfg.tick_recoil = true;
        cfg.tick_pulse = true;

        // Ticks off for this type: no ticks even when skidding.
        cfg.ticks = false;
        r = larp_report(bt, nullptr, nullptr);
        CHECK(rewrite(r.data(), r.size(), cfg, skid, st));
        CHECK(r[c + 10] == 0x21 && r[c + 21] == 0x21);
        cfg.ticks = true;

        // Brake curve off again while driving: L2 handed back to larp's (the game's brake).
        cfg.brake_custom = false;
        r = larp_report(bt, nullptr, nullptr);
        CHECK(rewrite(r.data(), r.size(), cfg, drive, st));
        CHECK((r[c] & 0x08) && same(&r[c + 21], brake));
        r = larp_report(bt, nullptr, nullptr);
        rewrite(r.data(), r.size(), cfg, drive, st);
        CHECK(!(r[c] & 0x08)); // and then left alone

        // larp's notch drops while driving: R2 stays ours.
        r = larp_report(bt, &off, nullptr);
        CHECK(rewrite(r.data(), r.size(), cfg, drive, st));
        CHECK(same(&r[c + 10], brake));

        // Leave the car: R2 back to larp's last (off), L2 untouched.
        r = larp_report(bt, nullptr, nullptr);
        CHECK(rewrite(r.data(), r.size(), cfg, foot, st));
        CHECK((r[c] & 0x04) && r[c + 10] == 0x05 && !(r[c] & 0x08));
        if (bt) CHECK(bt_crc_ok(r));
        r = larp_report(bt, nullptr, nullptr);
        before = r;
        CHECK(!rewrite(r.data(), r.size(), cfg, foot, st));
        CHECK(r == before);

        // Strength 50%: halves zone strengths.
        cfg.strength = 50;
        r = larp_report(bt, nullptr, &brake);
        CHECK(rewrite(r.data(), r.size(), cfg, drive, st));
        CHECK(r[c + 10] == 0x21 && !same(&r[c + 10], brake));
        cfg.strength = 100;

        // style=curve ignores L2.
        cfg.copy_brake = false;
        cfg.curve = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
        r = larp_report(bt, nullptr, &brake);
        CHECK(rewrite(r.data(), r.size(), cfg, drive, st));
        CHECK(r[c + 10] == 0x21 && r[c + 11] == 0xFF && r[c + 12] == 0x03);

        // Disabled: handed back once, then nothing.
        cfg.enabled = false;
        r = larp_report(bt, nullptr, nullptr);
        CHECK(rewrite(r.data(), r.size(), cfg, drive, st));
        r = larp_report(bt, nullptr, nullptr);
        CHECK(!rewrite(r.data(), r.size(), cfg, drive, st));
        cfg.enabled = true;

        // Triggers-only report: header kept, motors cleared, both ticks in.
        r = larp_report(bt, &notch, &brake);
        CHECK(triggers_only_report(r.data(), r.size(), cfg, skid, st));
        CHECK(r[c] == (0x04 | 0x08) && r[c + 2] == 0 && r[c + 3] == 0);
        CHECK(r[c + 10] == 0x21 && r[c + 11] == 0xFF && r[c + 21] == 0x21 && r[c + 22] == 0xFF);
        if (bt) CHECK(bt_crc_ok(r));
        // ...and with nothing to change, nothing to send.
        State fresh;
        r = larp_report(bt, nullptr, nullptr);
        CHECK(!triggers_only_report(r.data(), r.size(), cfg, foot, fresh));
    }

    // Big Bluetooth report.
    {
        Config cfg; State st;
        std::vector<std::uint8_t> r(547, 0);
        r[0] = 0x31; r[2] = 0x10; r[3] = 0x03;
        fix_bt_crc(r.data());
        CHECK(rewrite(r.data(), r.size(), cfg, Inputs{true, 0}, st));
        CHECK(bt_crc_ok(r));
    }

    // Not DualSense output reports.
    {
        Config cfg; State st;
        std::vector<std::uint8_t> ds4(32, 0); ds4[0] = 0x05;
        CHECK(!rewrite(ds4.data(), ds4.size(), cfg, Inputs{true, 0}, st));
        std::vector<std::uint8_t> text(48, 'a');
        CHECK(!rewrite(text.data(), text.size(), cfg, Inputs{true, 0}, st));
    }

    // Trigger positions from input reports.
    {
        std::uint8_t l2 = 0, r2 = 0;
        std::vector<std::uint8_t> usb(64, 0); usb[0] = 0x01; usb[5] = 10; usb[6] = 250;
        CHECK(read_triggers(usb.data(), usb.size(), l2, r2) && l2 == 10 && r2 == 250);
        std::vector<std::uint8_t> bt(78, 0); bt[0] = 0x31; bt[6] = 20; bt[7] = 200;
        CHECK(read_triggers(bt.data(), bt.size(), l2, r2) && l2 == 20 && r2 == 200);
        std::vector<std::uint8_t> shortbt(10, 0); shortbt[0] = 0x01; shortbt[8] = 30; shortbt[9] = 100;
        CHECK(read_triggers(shortbt.data(), shortbt.size(), l2, r2) && l2 == 30 && r2 == 100);
    }

    // When to tick.
    {
        CHECK(tick_level({0, 20, 0.5f, false}) == 0);     // straight at speed
        CHECK(tick_level({1, 20, 1.0f, false}) == 0);     // full throttle at speed
        CHECK(tick_level({3, 20, 0.5f, false}) == 0);     // < 15 degrees
        CHECK(tick_level({6, 15, 0.5f, false}) >= 3);     // ~22 degrees: skid
        CHECK(tick_level({15, 10, 0.5f, false}) == 8);    // big slide
        CHECK(tick_level({0, 0, 1.0f, false}) == 8);      // revving in place, floored
        CHECK(tick_level({0, 1, 0.9f, false}) >= 4);      // launch
        CHECK(tick_level({0, 0, 0.5f, false}) == 0);      // half throttle standing
        CHECK(tick_level({0, 5, 0.2f, true}) == 8);       // the game says burnout
        CHECK(tick_level({2, 2, 0.0f, false}) == 0);      // too slow to count as a skid
    }

    // Every car its own feel.
    {
        Config base;
        base.copy_brake = false;
        base.curve = {0, 1, 1, 2, 2, 3, 3, 4, 4, 5};
        base.brake_custom = true;
        base.brake_curve = {0, 1, 3, 5, 6, 6, 5, 4, 3, 3};

        // Moving by part of a zone and scaling keep the finish.
        Curve s = reshape(base.curve, 1.0f, 1.0f);
        CHECK(s[0] == 0 && s[1] == 0 && s[2] == 1 && s[9] == 5);
        s = reshape(base.curve, 0.0f, 1.0f);
        CHECK(s == base.curve);
        s = reshape(base.curve, 0.0f, 1.6f);
        CHECK(s[9] == 8 && s[1] == 2);

        // Same stats, same feel, every time, whatever the model.
        CarStats a{0x1111, 1400, 60, 2.0f, 4.6f};
        Config x = personalize(base, a), y = personalize(base, CarStats{0x9999, 1400, 60, 2.0f, 4.6f});
        CHECK(x.curve == y.curve && x.brake_curve == y.brake_curve && x.tick_hz == y.tick_hz &&
              x.tick_strength == y.tick_strength);

        // Every stat moves the feel: 20 cars a little apart in weight, speed,
        // grip and length come out (nearly) all different.
        int differ = 0;
        Curve prev_t{}, prev_b{};
        for (int k = 0; k < 20; ++k) {
            Config p = personalize(base, CarStats{0, 1000.0f + 90.0f * k, 40.0f + 1.5f * k,
                                                  1.5f + 0.06f * k, 4.0f + 0.1f * k});
            if (k > 0 && (p.curve != prev_t || p.brake_curve != prev_b))
                ++differ;
            prev_t = p.curve;
            prev_b = p.brake_curve;
            CHECK(p.tick_hz >= 4 && p.tick_hz <= 20 && p.tick_strength >= 1 && p.tick_strength <= 8);
            for (int z = 0; z < 10; ++z)
                CHECK(p.curve[z] <= 8 && p.brake_curve[z] <= 8);
        }
        CHECK(differ >= 15);

        // Heavier: stiffer throttle and brake, slower, harder knocks.
        Config light = personalize(base, CarStats{0x2222, 300, 50});
        Config heavy = personalize(base, CarStats{0x2222, 6000, 50});
        int lt = 0, ht = 0, lb = 0, hb = 0;
        for (int z = 0; z < 10; ++z) {
            lt += light.curve[z]; ht += heavy.curve[z];
            lb += light.brake_curve[z]; hb += heavy.brake_curve[z];
        }
        CHECK(ht > lt && hb > lb);
        CHECK(heavy.tick_hz < light.tick_hz);
        CHECK(heavy.tick_strength > light.tick_strength);

        // Unknown stats still give a valid config.
        Config u = personalize(base, CarStats{0, 0, 0});
        CHECK(u.strength >= 10 && u.tick_hz >= 4);
    }


    // A real brake: light in the free travel, then rising ever faster to the
    // car's full force at the floor; ABS pulses when braking hard in a slide.
    {
        Config b;
        b.rigid = true;
        b.brake_custom = true;
        b.b_force = 80;
        b.b_start = 30;
        Inputs in;
        in.driving = true;
        State st;
        int last = 0, step_lo = 0, step_hi = 0;
        for (int pos = 0; pos <= 255; pos += 15) {
            in.brake_pos = static_cast<std::uint8_t>(pos);
            const Plan p = plan(b, in, st);
            CHECK(p.l2_set && p.l2[0] == 0x01);
            const int f = p.l2[2];
            CHECK(f >= last);
            if (pos == 105) step_lo = f - last;
            if (pos == 240) step_hi = f - last;
            last = f;
        }
        CHECK(last >= 75 && last <= 80);   // full force at the floor
        CHECK(step_hi > step_lo);          // steeper near the end
        in.brake_pos = 0;
        CHECK(plan(b, in, st).l2[2] <= 6); // only the return spring at rest
        in.brake_pos = 200;
        in.tick = 8;
        CHECK(plan(b, in, st).l2[0] == kModeVibration && plan(b, in, st).l2[9] == 15);
    }


    // The throttle eases over its last 20%: full force until 80% down, a quarter from 90%.
    {
        Config t;
        t.rigid = true;
        t.t_force = 91;
        Inputs in;
        in.driving = true;
        State st;
        in.throttle_pos = 150;
        CHECK(plan(t, in, st).r2[2] == 91);
        in.throttle_pos = 204;
        CHECK(plan(t, in, st).r2[2] == 91);
        in.throttle_pos = 255;
        const int floor = plan(t, in, st).r2[2];
        CHECK(floor >= 22 && floor <= 24);
    }

    std::printf(failures ? "%d failure(s)\n" : "all tests passed\n", failures);
    return failures ? 1 : 0;
}
