#include "hw/screen_animation_policy.hpp"
#include "hw/native_clock_handoff.hpp"
#include "hw/matrix_tick.hpp"
#include "hw/matrix_guard.hpp"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <set>

static void print_face_ascii(const char* label, const std::array<openstation::MatrixRgb, 25 * 16>& px) {
    std::printf("=== %s ===\n", label);
    const char* ramp = " .:-=+*#%@";
    for (int y = 0; y < 16; ++y) {
        std::printf("%2d|", y);
        for (int x = 0; x < 25; ++x) {
            const auto& c = px[static_cast<size_t>(y * 25 + x)];
            int lum = (77 * c.r + 150 * c.g + 29 * c.b) >> 8;
            int idx = (lum * 9 + 127) / 255;
            if (idx < 0) idx = 0;
            if (idx > 9) idx = 9;
            std::putchar(ramp[idx]);
        }
        std::printf("|\n");
    }
}

int main() {
    assert(openstation::static_sleep_digits(true, "yandex1"));
    assert(!openstation::static_sleep_digits(false, "yandex1"));
    assert(!openstation::static_sleep_digits(true, "matrix"));
    using namespace openstation;

    assert(show_track_banner(false,"clock",false,false,false));
    assert(!show_track_banner(true,"clock",false,false,false));
    assert(!show_track_banner(false,"off",false,false,false));
    assert(!show_track_banner(false,"clock",true,false,false));
    assert(!show_track_banner(false,"clock",false,true,false));
    assert(!show_track_banner(false,"clock",false,false,true));

    {
        // Front panel sampled at 23:20 on Max. Only the colon may blink.
        const char* rows[] = {
            ".###...###.....###...###.",
            "#...#.#...#...#...#.#...#",
            "....#.....#.......#.#...#",
            "....#.....#.......#.#...#",
            "..##...###......##..#...#",
            ".#........#....#....#...#",
            "#.........#...#.....#...#",
            "#.....#...#...#.....#...#",
            "#####..###....#####..###."
        };
        NativeClockHandoff policy;
        NativeClockHandoff::Frame actual{};
        std::vector<uint8_t> local(actual.size(), 0);
        for (int y=0; y<9; ++y) for (int x=0; x<25; ++x) if (rows[y][x]=='#') {
            const int index = ((y+3)*25+x)*3;
            std::fill_n(local.data()+index,3,145);
            std::fill_n(actual.data()+index,3,255);
        }
        std::fill_n(local.data()+(5*25+12)*3,3,77);
        std::fill_n(local.data()+(9*25+12)*3,3,77);
        assert(NativeClockHandoff::matches(actual,local));
        // The SDK can blink the colon independently. Both phases must
        // be removable without accepting a white notification as a clock.
        assert(MatrixGuard::is_clock(actual.data()));
        auto blink = actual;
        std::fill_n(blink.data()+(5*25+12)*3,3,255);
        std::fill_n(blink.data()+(9*25+12)*3,3,255);
        assert(MatrixGuard::is_clock(blink.data()));
        std::fill_n(blink.data()+(9*25+11)*3,3,255);
        assert(!MatrixGuard::is_clock(blink.data())); // foreign pixel in gutter
        auto notice = actual;
        for (int y=3; y<12; ++y) std::fill_n(notice.data()+y*25*3,5*3,0);
        assert(!MatrixGuard::is_clock(notice.data()));
        // A flat spectrum is restored on the same publication, even when
        // the clock arrived without a colon. An unrelated overlay is left.
        AlarmOutput alarm;
        MatrixGuard guard(alarm);
        std::vector<uint8_t> flat(actual.size(),25);
        auto mapped = actual;
        assert(guard.publish(mapped.data(),flat));
        guard.pause();
        assert(std::equal(mapped.begin(),mapped.end(),flat.begin()));
        mapped = notice;
        assert(guard.publish(mapped.data(),flat));
        guard.stop();
        assert(mapped == notice && guard.repairs() == 1);
        auto same = std::vector<uint8_t>(actual.begin(),actual.end());
        int reads=0;
        auto read = [&](NativeClockHandoff::Frame& out) { ++reads; out=actual; return true; };
        // No handover to our own frame, a transitional image or another scene.
        assert(!policy.defer(true,true,0,local,same,read));
        assert(!policy.defer(true,false,.1,local,local,read));
        assert(policy.defer(true,true,.2,local,local,read));
        assert(policy.defer(true,true,.21,local,local,read) && reads==2);
        assert(!policy.defer(false,true,.22,local,local,read));
        assert(policy.defer(true,true,.6,local,local,read));
        // A minute rollover lets a slightly later native tick arrive. If
        // nothing updates, the stale time must never persist indefinitely.
        assert(policy.defer(true,false,1.0,local,local,read));
        actual[0] = 255;
        assert(policy.defer(true,true,1.3,local,local,read));
        assert(!policy.defer(true,true,2.4,local,local,read));
        assert(!policy.defer(true,true,2.6,local,local,read));
        actual[0] = 0;
        assert(policy.defer(true,true,2.7,local,local,read));
        assert(!policy.defer(true,true,3.0,local,local,[](auto&) { return false; }));
        assert(!policy.defer(true,true,3.5,local,local,read));
        assert(policy.defer(true,true,8.1,local,local,read));
        // After the wheel borrows the panel, a matching factory clock is
        // still the owner, even though no reads took place for 2.2 seconds.
        assert(policy.defer(true,true,10.3,local,same,read));
        actual.fill(0);
        assert(!policy.defer(true,true,12.5,local,same,read));
        std::copy(same.begin(),same.end(),actual.begin());
        assert(!NativeClockHandoff::matches({},local));
        assert(!NativeClockHandoff::matches(actual,{}));

        // A paused or flat spectrum is byte-identical across many ticks.
        // Simulate the shared mapping receiving the factory clock at 1 Hz.
        LocalMatrixCache cache;
        std::vector<uint8_t> spectrum(actual.size(), 0);
        std::fill_n(spectrum.end() - 3 * 25, 3 * 25, 124);
        auto device = actual;
        std::copy(spectrum.begin(), spectrum.end(), device.begin());
        int checks = 0, repairs = 0;
        auto capture = [&](LocalMatrixCache::Frame& sample) {
            ++checks;
            sample = device;
            return true;
        };
        for (int ms = 0; ms < 6000; ms += 20) {
            const bool stolen = ms % 1000 == 420;
            if (stolen) device = actual;
            const bool repair = cache.needs_repair(ms, true, spectrum, capture);
            assert(repair == stolen);
            if (repair) {
                ++repairs;
                std::copy(spectrum.begin(), spectrum.end(), device.begin());
            }
            assert(!cache.needs_repair(ms + 1, true, spectrum, capture));
        }
        assert(checks == 300 && repairs == 6);
        // Off/black is also a real scene. A failed read must never trigger
        // blind writes or tight retries, and unrelated displays are ignored.
        std::vector<uint8_t> dark(device.size(), 0);
        assert(!cache.needs_repair(6000, true, dark, [](auto&) { return false; }));
        assert(!cache.needs_repair(10999, true, dark, capture));
        assert(!cache.needs_repair(11000, true, std::vector<uint8_t>(72,0), capture));
        assert(checks == 300);
        assert(cache.needs_repair(11001, true, dark, capture));
        device.fill(0);
        assert(!cache.needs_repair(11021, true, dark, capture));
        checks = 0;
        for (int ms = 12000; ms < 13000; ++ms)
            assert(!cache.needs_repair(ms, false, dark, capture));
        assert(checks == 10);
        // Switching to a visualizer should not inherit the 100 ms delay.
        device = actual;
        assert(cache.needs_repair(13000, false, dark, capture));
        assert(cache.needs_repair(13020, true, dark, capture));
        assert(checks == 12);
    }

    {
        MatrixTick tick;
        assert(tick.next(0,20000)==20000);
        tick.start(0);
        assert(tick.next(0,20000)==600);
        assert(tick.next(19900,20000)==20000);
        // No other renderer: stop extra wake-ups after bounded acquisition.
        assert(tick.next(1100000,1120000)==1120000);
        tick.observed(1210000);
        assert(tick.next(2000000,2020000)==2020000);
        assert(tick.next(2193000,2213000)==2194000);
        assert(tick.next(2209900,2210300)==2210000);
        tick.observed(2210300);
        assert(tick.next(2210301,2220000)==2220000);
        assert(tick.next(3210000,3220000)==3210100);
        // A missing producer must not leave the short tick active forever.
        assert(tick.next(6200000,6220000)==6220000);
        tick.reset();
        assert(tick.next(1,22000)==22000);
        tick.start(100);
        for (int64_t now = 100; now<14000000;) {
            const int64_t deadline = (now/20000+1)*20000;
            const auto next = tick.next(now,deadline);
            assert(next>now && next<=deadline);
            const auto event = (now/1000000)*1000000+357000;
            if (now<event && next>=event) {
                assert(next-event <= (event < 1000000 ? 600 : 100));
                tick.observed(next);
            }
            now=next;
        }
    }

    {
        AlarmOutput alarms;
        MatrixGuard guard(alarms);
        using Frame = NativeClockHandoff::Frame;
        Frame foreign{};
        const auto white = [&](int x, int y) {
            for (int c=0;c<3;c++) foreign[3*(25*y+x)+c]=255;
        };
        for (int x : {0,4,6,10,14,18,20,24})
            for (int y=4;y<11;y++) white(x,y);
        white(12,5); white(12,9);
        assert(MatrixGuard::is_clock(foreign.data()));
        auto panel = foreign;
        std::vector<uint8_t> spectrum(foreign.size(), 50);
        assert(guard.publish(panel.data(), spectrum));
        guard.pause();
        assert(guard.repairs() == 1 && std::equal(panel.begin(), panel.end(), spectrum.begin()));
        // Factory alarm artwork must not be overwritten. No screen access
        // is possible after pause, stop or a rejected mapping.
        alarms.update(AlarmOutput::Android,true);
        panel = foreign;
        assert(guard.publish(panel.data(), spectrum));
        guard.pause();
        assert(guard.repairs() == 1 && panel == foreign);
        alarms.update(AlarmOutput::Android,false);
        panel[12] = 100;
        assert(!MatrixGuard::is_clock(panel.data()));
        assert(guard.publish(panel.data(), spectrum));
        guard.stop();
        assert(guard.repairs() == 1 && panel[12] == 100);
        assert(!guard.publish(nullptr, spectrum));
        assert(!guard.publish(panel.data(), std::vector<uint8_t>(72,0)));
        panel=foreign;
        assert(guard.publish(panel.data(), spectrum));
        guard.stop();
        assert(guard.repairs() == 2);
    }

    {
        AlarmOutput alarm;
        MatrixGuard guard(alarm);
        NativeClockHandoff::Frame panel{};
        std::vector<uint8_t> dark(panel.size(),0), colour(panel.size(),30);
        assert(guard.publish(panel.data(),dark));
        assert(guard.publish(panel.data(),colour));
        guard.pause();
        assert(guard.repairs()==0);
        // Model a pre-existing off frame while the native alarm still owns
        // the panel. Release the alarm without another call to publish().
        panel.fill(0);
        alarm.update(AlarmOutput::Android,true);
        assert(guard.publish(panel.data(),colour));
        assert(guard.repairs()==0);
        alarm.update(AlarmOutput::Android,false);
        for(int i=0; i<250 && !guard.repairs(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        guard.pause();
        assert(guard.repairs()==1 && std::equal(panel.begin(),panel.end(),colour.begin()));
        panel.fill(0);
        guard.stop();
        assert(panel[0]==0 && guard.repairs()==1);
    }

    {
        using namespace std::chrono_literals;
        using Frame = NativeClockHandoff::Frame;
        AlarmOutput alarm;
        MatrixGuard guard(alarm);
        NativeDisplayHandoff wheel;
        Frame panel{};
        std::vector<uint8_t> spectrum(panel.size(), 90);
        const auto start = NativeDisplayHandoff::Time{} + 1s;
        assert(!wheel.active(start) && !wheel.take_restore(start));
        assert(guard.publish(panel.data(), spectrum));
        wheel.begin(start, guard);
        const auto checks = guard.checks();
        panel.fill(0); // off phase of the factory animation
        std::this_thread::sleep_for(5ms);
        assert(guard.checks() == checks && panel == Frame{});
        assert(wheel.deadline() == start + 2200ms);
        wheel.begin(start + 1800ms, guard);
        assert(wheel.active(start + 2200ms));
        assert(wheel.active(start + 3999ms));
        assert(!wheel.take_restore(start + 3999ms));
        assert(!wheel.active(start + 4000ms));
        assert(wheel.take_restore(start + 4000ms));
        assert(!wheel.take_restore(start + 4001ms));
        // Restore a static visualizer once the lease expires.
        assert(guard.publish(panel.data(), spectrum));
        guard.pause();
        assert(std::equal(panel.begin(), panel.end(), spectrum.begin()));
        wheel.begin(start + 5s, guard);
        wheel.cancel(); // direct remote/voice volume, not an Android echo
        assert(!wheel.active(start + 5100ms));
        assert(wheel.take_restore(start + 5100ms));
        assert(!wheel.take_restore(start + 5200ms));
        // Overlapping Android alarm and wheel must yield until both leave.
        // Local timers never acquire ownership from the renderer.
        alarm.update(AlarmOutput::Local,true);
        assert(!wheel.update_alarm(alarm.android_active(),guard));
        assert(!wheel.active(start + 6s));
        alarm.update(AlarmOutput::Android,true);
        assert(wheel.update_alarm(alarm.android_active(),guard));
        assert(!wheel.update_alarm(true,guard));
        wheel.begin(start + 7s,guard);
        assert(!wheel.take_restore(start + 12s));
        assert(!wheel.volume_active(start + 12s) && wheel.active(start + 12s));
        wheel.cancel();
        assert(wheel.active(start + 12s)); // a remote action does not end an alarm
        alarm.update(AlarmOutput::Android,false);
        assert(wheel.update_alarm(alarm.android_active(),guard));
        assert(wheel.take_restore(start + 13s));
        assert(!wheel.take_restore(start + 13s));
        wheel.begin(start + 14s,guard);
        assert(wheel.update_alarm(true,guard));
        assert(wheel.update_alarm(false,guard));
        assert(!wheel.take_restore(start + 15s));
        assert(wheel.take_restore(start + 16200ms));
        guard.stop();
    }

    // 1. Subpixel marquee positioning & soft edge vignette
    {
        const double center_x = compute_marquee_scroll_x(2.0, 11, 25, 16.0, false);
        assert(std::fabs(center_x - 7.0) < 1e-6);

        const double scroll_start = compute_marquee_scroll_x(0.0, 60, 25, 20.0, true);
        const double scroll_step = compute_marquee_scroll_x(0.025, 60, 25, 20.0, true);
        assert(std::fabs(scroll_start - 25.0) < 1e-6);
        assert(std::fabs(scroll_step - 24.5) < 1e-6);

        assert(screen_edge_fade_factor(-1, 25) == 0.0f);
        assert(screen_edge_fade_factor(0, 25) < 0.6f);
        assert(screen_edge_fade_factor(12, 25) == 1.0f);
        assert(screen_edge_fade_factor(24, 25) < 0.6f);
    }

    // 2. Smooth spectrum envelope
    {
        std::array<float, 24> raw{};
        std::array<float, 24> smoothed{};
        raw.fill(1.5f);
        smooth_spectrum_step(raw, smoothed, 0.03f);
        const float after_attack = smoothed[0];
        assert(after_attack > 0.35f && after_attack <= 1.0f);

        raw.fill(0.0f);
        smooth_spectrum_step(raw, smoothed, 0.03f);
        assert(smoothed[0] < after_attack && smoothed[0] > 0.1f);
    }

    // 3. Organic Vector/Cozmo-style FaceRig expressions, blinks & pixel rendering
    {
        FaceRigState rig;
        double t = 0.0;
        float min_lid = 1.0f;
        float max_gaze = 0.0f;
        FaceFrame blink_frame{};
        FaceFrame idle_frame{};
        for (int i = 0; i < 200; ++i) {
            t += 0.03;
            const FaceFrame f = step_face_rig(rig, 0, t, 0.03f, 0.0f, 20.0f);
            if (f.lid_open < min_lid) {
                min_lid = f.lid_open;
                blink_frame = f;
            }
            if (i == 10) idle_frame = f;
            max_gaze = std::max(max_gaze, std::fabs(f.gaze_x));
            assert(f.left_cx >= 4.0f && f.right_cx <= 21.0f);
            assert(f.eye_rx >= 2.5f && f.eye_ry >= 0.5f);
        }
        assert(min_lid < 0.35f);
        assert(max_gaze > 0.1f);

        // Render and inspect real 25x16 frames
        std::array<MatrixRgb, 25 * 16> px{};
        render_face_matrix(idle_frame, 0.3, 25, 16, px.data());
        print_face_ascii("IdleCalm", px);
        // Eyes stay solidly illuminated at center with NO dark pupil hole (center lum > rim lum)
        const auto& c_eye = px[static_cast<size_t>(7 * 25 + 6)];
        assert(c_eye.r + c_eye.g + c_eye.b > 320);

        // Nose bridge column x=12 stays completely clean when looking near center
        FaceFrame center_f{};
        center_f.mood = FaceMood::IdleCalm;
        render_face_matrix(center_f, 0.0, 25, 16, px.data());
        for (int y = 0; y < 16; ++y) {
            const auto& nb = px[static_cast<size_t>(y * 25 + 12)];
            assert(nb.r == 0 && nb.g == 0 && nb.b == 0);
        }

        // Blink frame compresses vertically into clean horizontal slit around y=7
        render_face_matrix(blink_frame, 1.0, 25, 16, px.data());
        print_face_ascii("Blink", px);
        assert(px[static_cast<size_t>(3 * 25 + 6)].g == 0);
        assert(px[static_cast<size_t>(7 * 25 + 6)].b > 120);

        // Thinking tilts brow asymmetrically & looks upward
        FaceFrame tf{};
        for (int i = 0; i < 30; ++i) {
            t += 0.03;
            tf = step_face_rig(rig, 2, t, 0.03f, 0.0f, 20.0f);
        }
        assert(tf.mood == FaceMood::Thinking);
        assert(std::max(tf.left_upper, tf.right_upper) + tf.upper_cut > 0.3f);
        assert(tf.gaze_y < -0.2f);
        assert(std::fabs(tf.left_upper - tf.right_upper) > 0.2f);
        render_face_matrix(tf, t, 25, 16, px.data());
        print_face_ascii("Thinking", px);

        // Happy frame forms joyful crescent arc (center bottom row of eye darker than corners!)
        FaceFrame hf{};
        hf.mood = FaceMood::IdleHappy;
        hf.lower_smile = 0.68f;
        render_face_matrix(hf, t, 25, 16, px.data());
        print_face_ascii("IdleHappy", px);
        assert(px[static_cast<size_t>(11 * 25 + 6)].g == 0); // carved upward arc at eye bottom center

        // Speaking modulates lower smile & warms colors (expressions morph in over ~0.3 s)
        FaceFrame sf{};
        for (int i = 0; i < 10; ++i) {
            t += 0.03;
            sf = step_face_rig(rig, 3, t, 0.03f, 0.90f, 20.0f);
        }
        assert(sf.mood == FaceMood::Speaking);
        assert(sf.lower_smile > 0.3f);
        assert(sf.voice_level > 0.3f);
        render_face_matrix(sf, t, 25, 16, px.data());
        print_face_ascii("Speaking", px);

        // Dim room (~0.4 lux) stays alert and expressive; pitch-dark room (<0.08 lux) sleeps calmly
        const FaceFrame dim_idle = step_face_rig(rig, 0, t + 50.0, 0.03f, 0.0f, 0.4f);
        assert(dim_idle.mood == FaceMood::IdleCalm || dim_idle.mood == FaceMood::IdleHappy);

        const FaceFrame dark_idle = step_face_rig(rig, 0, t + 50.0, 0.03f, 0.0f, 0.05f);
        assert(dark_idle.mood == FaceMood::IdleSleepy);
        render_face_matrix(dark_idle, t + 50.0, 25, 16, px.data());
        print_face_ascii("IdleSleepy", px);
    }

    // 4. AI Snake reaches food cleanly on 25x16 arena without collisions
    {
        SnakeArenaState snake;
        reset_snake_arena(snake, 25, 16);
        const auto initial_food = snake.food;
        bool ate_food = false;
        for (int step = 0; step < 300; ++step) {
            step_snake_arena(snake, 25, 16, 0.05f);
            assert(snake.body.size() >= 5 && snake.body.size() <= snake.max_len + 1);
            std::set<std::pair<int, int>> uniq;
            for (const auto& p : snake.body) {
                assert(p.x >= 0 && p.x < 25 && p.y >= 0 && p.y < 16);
                assert(uniq.insert({p.x, p.y}).second);
            }
            if (!(snake.food == initial_food)) ate_food = true;
        }
        assert(ate_food);
    }

    std::printf("ANIM_TEST_OK\n");
    // 8. Smoothness helpers for the LED screen (v1.6.69)
    {
        // Whole-pixel centring for static text (odd leftover width no longer lands on x.5).
        assert(std::fabs(compute_marquee_scroll_x(1.0, 12, 25, 16.0, false) - 6.0) < 1e-9);

        // Crisp sub-pixel: exact pixels stay put, early/late fractions snap, the step is monotonic.
        assert(crisp_subpixel_x(5.0) == 5.0);
        assert(crisp_subpixel_x(5.2) == 5.0);
        assert(crisp_subpixel_x(5.85) == 6.0);
        assert(std::fabs(crisp_subpixel_x(5.5) - 5.5) < 1e-9);
        assert(std::fabs(crisp_subpixel_x(-3.2) - (-3.0)) < 1e-9);  // left of the screen as well
        assert(std::fabs(crisp_subpixel_x(-3.85) - (-4.0)) < 1e-9);
        double prev = -100.0;
        for (int i = 0; i <= 1000; ++i) {
            const double v = crisp_subpixel_x(-5.0 + i * 0.013);
            assert(v >= prev - 1e-12);
            prev = v;
        }

        // Perceptual mix: endpoints exact, equal pixels untouched, hand-over has no bright double exposure.
        assert(perceptual_mix(200.0f, 50.0f, 0.0f) == 200.0f);
        assert(std::fabs(perceptual_mix(200.0f, 50.0f, 1.0f) - 50.0f) < 1e-3f);
        assert(std::fabs(perceptual_mix(120.0f, 120.0f, 0.37f) - 120.0f) < 1e-3f);
        const float out_px = perceptual_mix(255.0f, 0.0f, 0.5f);
        const float in_px = perceptual_mix(0.0f, 255.0f, 0.5f);
        assert(out_px < 127.5f && in_px < 127.5f);   // linear would show both at 50% (~73% perceived)
        assert(out_px + in_px > 100.0f);            // ...but the screen does not go dark either

        // Clock flip: rows start top to bottom, every row completes within the total time.
        assert(clock_flip_progress(0.0, 0, 16) == 0.0f);
        assert(clock_flip_progress(0.15, 0, 16) > clock_flip_progress(0.15, 15, 16));
        for (int y = 0; y < 16; ++y) assert(clock_flip_progress(kClockFlipTotalSec + 1e-6, y, 16) == 1.0f);
        assert(clock_flip_progress(-1.0, 3, 16) == 0.0f);

        // Backlight easing: first value snaps, then glides (up faster than down), lands exactly.
        float bl = smooth_backlight_step(-1.0f, 40.0f, 0.02f);
        assert(bl == 40.0f);
        bl = smooth_backlight_step(bl, 120.0f, 0.02f);
        assert(bl > 40.0f && bl < 80.0f);
        for (int i = 0; i < 200; ++i) bl = smooth_backlight_step(bl, 120.0f, 0.02f);
        assert(bl == 120.0f);
        const float down = smooth_backlight_step(120.0f, 20.0f, 0.02f);
        const float up = smooth_backlight_step(20.0f, 120.0f, 0.02f);
        assert((120.0f - down) < (up - 20.0f));

        // Blink lid: starts and ends open, closes in the first 40%, continuous.
        assert(std::fabs(face_blink_lid(0.0f) - 1.0f) < 1e-6f);
        assert(face_blink_lid(0.40f) < 0.07f);
        assert(face_blink_lid(1.0f) > 0.999f);
        for (int i = 1; i <= 100; ++i) {
            assert(std::fabs(face_blink_lid(i / 100.0f) - face_blink_lid((i - 1) / 100.0f)) < 0.08f);
        }

        // Expression morph: calm -> listening glides over several frames instead of snapping.
        FaceRigState rig;
        FaceFrame f{};
        double t = 0.0;
        for (int i = 0; i < 60; ++i, t += 0.02) f = step_face_rig(rig, 0, t, 0.02f, 0.0f, 20.0f);
        const float calm_core_r = f.core[0];
        assert(f.has_colors);
        f = step_face_rig(rig, 2, t, 0.02f, 0.0f, 20.0f);  // thinking: purple rim, top lid cut
        const float first_rim_r = f.rim[0];
        assert(f.mood == FaceMood::Thinking);
        assert(first_rim_r < 60.0f);  // still close to the calm cyan rim after one frame (target 115)
        for (int i = 0; i < 60; ++i) { t += 0.02; f = step_face_rig(rig, 2, t, 0.02f, 0.0f, 20.0f); }
        assert(f.rim[0] > 105.0f);  // ...and reaches the thinking palette after ~1 s
        assert(std::fabs(calm_core_r - 95.0f) < 1.0f);

        // Rendering a hand-built frame (no smoothed colours) still uses the mood palette.
        std::array<MatrixRgb, 25 * 16> px{};
        FaceFrame hf{};
        hf.mood = FaceMood::IdleHappy;
        render_face_matrix(hf, 0.0, 25, 16, px.data());
        bool any_mint = false;
        for (const auto& c : px) any_mint = any_mint || (c.g > 200 && c.r < 140 && c.b < 250 && c.b > 150);
        assert(any_mint);
    }

    // 9. Sleep mode front LED clock policy (clock stays visible softly dimmed unless mode == "off" or disabled)
    {
        assert(sleep_shows_clock(true, true, "clock"));
        assert(sleep_shows_clock(true, true, "face"));
        assert(!sleep_shows_clock(true, true, "off"));
        assert(!sleep_shows_clock(true, false, "clock"));
        assert(!sleep_shows_clock(false, true, "clock"));

        // Manual 100% (bl=255, max=255) is gently capped at <= 32% (81) during sleep
        const int cap_manual = effective_sleep_clock_backlight(255, 255, false);
        assert(cap_manual >= 12 && cap_manual <= 81);
        // Zero manual brightness without auto-brightness still honors dark room off
        assert(effective_sleep_clock_backlight(0, 255, false) == 0);
        // Low adaptive lux stays readable above floor (>= 5%)
        const int floor_auto = effective_sleep_clock_backlight(2, 255, true);
        assert(floor_auto >= 12);
    }

    // 10. Front LED timer countdown formatting
    {
        int d[4] = {};
        bool hrs = true;
        format_timer_countdown_digits(305, d, hrs);
        assert(!hrs && d[0] == 0 && d[1] == 5 && d[2] == 0 && d[3] == 5);
        format_timer_countdown_digits(3665, d, hrs);
        assert(hrs && d[0] == 0 && d[1] == 1 && d[2] == 0 && d[3] == 1);
        format_timer_countdown_digits(-10, d, hrs);
        assert(!hrs && d[0] == 0 && d[1] == 0 && d[2] == 0 && d[3] == 0);
    }

    return 0;
}
