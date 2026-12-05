// vinylclean — test of the side dynamics (sidemeter.h): integrated loudness
// (EBU Tech 3341 reference: stereo 1 kHz sine at −23 dBFS = −23 LUFS), DR of a
// sine (0 dB by definition), DR of a dynamic signal, new side after the arm
// is raised. Original work.
#include "sidemeter.h"
#include <cstdio>
#include <vector>
using namespace vc;

static int fails = 0;
static void check(const char* what, double got, double want, double tol) {
    const bool ok = std::fabs(got - want) <= tol;
    std::printf("%-52s %8.2f (expected %.2f ± %.2f)  %s\n", what, got, want, tol, ok ? "OK" : "FAIL");
    fails += !ok;
}
// Feeds `sec` seconds of a generator into the meter, 512-sample periods like the program.
template <class G> static void feed(SideTap& tap, SideMeter& m, double sec, G gen, unsigned rate = 48000) {
    const unsigned P = 512;
    std::vector<float> l(P), r(P);
    static double t = 0;
    for (double done = 0; done < sec; done += double(P) / rate) {
        for (unsigned i = 0; i < P; ++i, t += 1.0 / rate) { gen(t, l[i], r[i]); }
        m.add(tap.sums(l.data(), r.data(), P));
    }
    m.compute();
}
int main() {
    const unsigned rate = 48000;
    {
        SideTap tap; tap.prepare(rate); SideMeter m; m.reset(rate);
        const double a = std::pow(10.0, -23 / 20.0);
        feed(tap, m, 20, [&](double t, float& l, float& r) { l = r = float(a * std::sin(2 * M_PI * 1000 * t)); });
        check("stereo 1 kHz at -23 dBFS: loudness (LUFS)", m.lufs, -23.0, 0.1);
        check("same: DR of a sine (dB)", m.dr, 0.0, 0.1);
        check("same: PLR = peak - loudness (dB)", m.plr, 0.0, 0.1);
        check("same: duration of the side (s)", m.seconds, 20.0, 0.2);
    }
    {
        // Music-like signal: a loud passage (peaks 0.9, RMS ≈ −15 dBFS) and a quiet one.
        SideTap tap; tap.prepare(rate); SideMeter m; m.reset(rate);
        uint32_t s = 1;
        auto noise = [&]() { s = s * 1664525u + 1013904223u; return (s >> 8) / double(1 << 24) * 2 - 1; };
        feed(tap, m, 30, [&](double t, float& l, float& r) {
            const double env = std::fmod(t, 6.0) < 3.0 ? 0.25 : 0.03;
            double v = env * noise() * 1.7;
            if (std::fmod(t, 1.5) < 1.0 / 48000) v = 0.9;     // one strong peak every 1.5 s
            l = r = float(v);
        });
        // Expected DR: loudest 20 % of the 3 s blocks = loud blocks, RMS√2 of
        // uniform noise of amplitude 0.425 = 0.425·√(2/3) → 20·log10(0.9 / 0.347) ≈ 8.3 dB.
        check("dynamic signal: DR (dB)", m.dr, 20 * std::log10(0.9 / (0.425 * std::sqrt(2.0 / 3.0))), 0.3);
        // Arm raised 9 s, then music again: a new side starts.
        const unsigned before = m.sideCount;
        feed(tap, m, 9, [&](double, float& l, float& r) { l = r = 0.f; });
        check("arm raised: duration not counted (s)", m.seconds, 30.0, 0.3);
        feed(tap, m, 5, [&](double t, float& l, float& r) { l = r = float(0.1 * std::sin(2 * M_PI * 440 * t)); });
        check("stylus dropped again: new side", double(m.sideCount - before), 1.0, 0.0);
        // A quiet passage of 3 s inside the side is NOT a new side.
        const unsigned b2 = m.sideCount;
        feed(tap, m, 3, [&](double, float& l, float& r) { l = r = 0.f; });
        feed(tap, m, 2, [&](double t, float& l, float& r) { l = r = float(0.1 * std::sin(2 * M_PI * 440 * t)); });
        check("3 s of silence inside the side: same side", double(m.sideCount - b2), 0.0, 0.0);
        check("... and the silence counts in the duration (s)", m.seconds, 10.0, 0.3);
    }
    {
        // Real conditions: the raised arm still gives HUM (50 Hz at −30 dBFS, built-in
        // preamp with a lot of gain) and a little hiss; the groove gives surface noise.
        SideTap tap; tap.prepare(rate); SideMeter m; m.reset(rate);
        uint32_t s = 7;
        auto noise = [&]() { s = s * 1664525u + 1013904223u; return (s >> 8) / double(1 << 24) * 2 - 1; };
        auto music = [&](double t, float& l, float& r) { l = r = float(0.2 * std::sin(2 * M_PI * 440 * t) + 0.003 * noise()); };
        feed(tap, m, 20, music);
        const unsigned n0 = m.sideCount;
        // Gap between two tracks: only surface noise (−55 dBFS RMS) for 4 s.
        feed(tap, m, 4, [&](double, float& l, float& r) { l = r = float(0.0031 * noise()); });
        feed(tap, m, 5, music);
        check("4 s of surface noise between tracks: same side", double(m.sideCount - n0), 0.0, 0.0);
        // Arm raised: hum at −30 dBFS + hiss at −90 dBFS for 20 s, then the next side.
        feed(tap, m, 20, [&](double t, float& l, float& r) { l = r = float(0.0316 * std::sin(2 * M_PI * 50 * t) + 0.00003 * noise()); });
        check("arm raised with a loud hum: seen as arm raised", m.armUp ? 1.0 : 0.0, 1.0, 0.0);
        feed(tap, m, 6, music);
        check("... then the stylus is dropped: new side", double(m.sideCount - n0), 1.0, 0.0);
        check("... counted as found by itself (anti-distortion told)", double(m.autoSides), 1.0, 0.0);
        check("... duration of the new side (s)", m.seconds, 6.0, 0.3);
    }
    {
        // History: a side of 70 s goes into it (with the recording name), a side of 30 s does not;
        // saved and read back.
        SideTap tap; tap.prepare(rate); SideMeter m; m.reset(rate);
        const double a = std::pow(10.0, -23 / 20.0);
        auto sine = [&](double t, float& l, float& r) { l = r = float(a * std::sin(2 * M_PI * 1000 * t)); };
        feed(tap, m, 5, sine);
        m.setLabel("My record - Side A.flac");
        feed(tap, m, 65, sine);
        m.startSide();
        SideMeter::Summary sm{};
        check("side of 70 s: summary made", m.takeFinished(sm) ? 1.0 : 0.0, 1.0, 0.0);
        check("... its loudness (LUFS)", sm.lufs, -23.0, 0.1);
        check("... its duration (s)", sm.seconds, 70.0, 0.3);
        check("... recording name kept", sm.name == "My record - Side A.flac" ? 1.0 : 0.0, 1.0, 0.0);
        feed(tap, m, 30, sine);
        m.startSide();
        check("side of 30 s: not kept", m.takeFinished(sm) ? 1.0 : 0.0, 0.0, 0.0);
        // Arm raised after 80 s: the summary comes as soon as the arm is seen raised, once.
        feed(tap, m, 80, sine);
        feed(tap, m, 8, [&](double, float& l, float& r) { l = r = 0.f; });
        check("arm raised after 80 s: summary right away", m.takeFinished(sm) ? 1.0 : 0.0, 1.0, 0.0);
        check("... duration (s)", sm.seconds, 80.0, 0.3);
        feed(tap, m, 5, sine);   // stylus dropped again: new side, no second summary
        check("... not a second time at the next side", m.takeFinished(sm) ? 1.0 : 0.0, 0.0, 0.0);
        SideHistory h, h2;
        SideMeter::Summary s1 = {1700000000, 70, 11.5, -16.2, 14.0, -1.0, "A | B"};
        h.add(s1); s1.name = ""; s1.dr = NAN; h.add(s1);
        auto op = [](const std::string& f, const char* mo) { return std::fopen(f.c_str(), mo); };
        const std::string path = "/tmp/vc-test-sides.txt";
        h.save(path, op); h2.load(path, op); std::remove(path.c_str());
        check("history saved and read back: count", double(h2.items.size()), 2.0, 0.0);
        check("... newest first, DR unknown kept unknown", h2.items[0].dr, -1.0, 0.0);
        check("... name with a separator survives", h2.items[1].name == "A   B" ? 1.0 : 0.0, 1.0, 0.0);
        check("... DR", h2.items[1].dr, 11.5, 0.01);
        const std::string js = h2.json([](const std::string& x) { return x; });
        check("... JSON has null for the unknown DR", js.find("\"dr\":null") != std::string::npos ? 1.0 : 0.0, 1.0, 0.0);
    }
    {
        // Automatic recording: a "drop" = groove after ≥ 6 s of arm raised, a "lift" = arm seen raised.
        SideTap tap; tap.prepare(rate); SideMeter m; m.reset(rate);
        auto music = [&](double t, float& l, float& r) { l = r = float(0.2 * std::sin(2 * M_PI * 440 * t)); };
        auto quiet = [&](double, float& l, float& r) { l = r = 0.f; };
        feed(tap, m, 5, music);
        check("music already playing at start: no drop", double(m.drops), 0.0, 0.0);
        feed(tap, m, 8, quiet);
        check("arm raised: one lift", double(m.lifts), 1.0, 0.0);
        feed(tap, m, 3, music);
        check("stylus dropped: one drop", double(m.drops), 1.0, 0.0);
        feed(tap, m, 3, quiet); feed(tap, m, 3, music);
        check("3 s gap between tracks: no lift, no drop", double(m.lifts * 10 + m.drops), 11.0, 0.0);
        SideTap tap2; tap2.prepare(rate); SideMeter m2; m2.reset(rate);
        feed(tap2, m2, 7, quiet); feed(tap2, m2, 2, music);
        check("program started arm raised, then stylus dropped: one drop", double(m2.drops), 1.0, 0.0);
    }
    std::printf(fails ? "\n%d FAILURE(S)\n" : "\nAll side dynamics tests passed.\n", fails);
    return fails ? 1 : 0;
}
