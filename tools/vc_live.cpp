// vinylclean — vc-live: REAL-TIME cleaning while listening.
// Sound card input → declick → decrackle → output (direct ALSA),
// with a control page (phone or touchscreen) served by the Pi.
//
// "Audiophile" choices:
//  - hw: device (no hidden ALSA conversion) and the card's best native
//    format: outside the repaired clicks, the signal comes out
//    bit-identical;
//  - no resampling: the card runs at the requested rate;
//  - audio thread at real-time priority (SCHED_FIFO) and locked memory;
//  - ALSA period = internal rhythm of the declicker: even load, no peaks.
//
// Threads: audio (real time); main (keyboard, status, reconfiguration,
// saving); web (low priority). The audio thread only reads atomics:
// no lock, no allocation, no I/O other than ALSA.
#include "presets.h"
#include "web_server.h"
#include "index_html.h"
#include <fcntl.h>
#include <alsa/asoundlib.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <vector>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

using namespace vc;

static std::atomic<bool> gRun{true};
static void onSignal(int) { gRun = false; }
// Automatic recording: the last 5 s are held in memory; when the arm is raised
// (6 s without groove), they are dropped: about 1 s of silence stays at the end.
static constexpr double kAutoHoldS = 5.0;
static constexpr double kAutoMinS = 15.0;   // shorter automatic recordings are not sides: thrown away

static const unsigned kRates[] = {44100, 48000, 88200, 96000, 176400, 192000};

#include "loudness.h"
#include "levels.h"
#include "sidemeter.h"
#include "autosens.h"
#include "syscheck.h"
#include "updater.h"
#include "drift.h"
#include "riaa.h"
#ifdef VC_RECORD
#include "recorder.h"
#include "usbkey.h"
#endif

// ---- Shared parameters (web / keyboard → audio), lock-free ----
struct Shared {
    std::atomic<float> declick{6.f};
    std::atomic<float> crackle{4.f};
    std::atomic<int>   protect{1};
    std::atomic<int>   mode{2};
    std::atomic<float> maxClick{2.5f};
    std::atomic<bool>  multiband{true};
    std::atomic<bool>  stereo{true};
    std::atomic<bool>  riaa{false};          // built-in phono preamp (turntable connected directly)
    std::atomic<float> phonoGain{1.f};       // linear gain after the RIAA
    std::atomic<bool>  rumble{true};         // rumble filter
    std::atomic<unsigned> satPhono{0};       // the phono gain makes the signal clip (after RIAA)
    // Playback anti-distortion (turntable and cartridge)
    std::atomic<bool>  adOn{false}, adAutoPos{true};
    std::atomic<float> adArmLen{222.f}, adNull1{60.325f}, adNull2{117.42f}, adStylusUm{7.6f};
    std::atomic<float> adPosMm{100.f}, adSideMin{20.f}, adInt{1.f};
    std::atomic<int>   adAlign{2}, adStylus{2}, adDisc{0};
    std::atomic<unsigned> adNewSide{0};      // "start of side" button
    std::atomic<float> adRadius{0.f}, adTrack{0.f}, adGroove{0.f}, adSide{-1.f};
    std::atomic<bool>  adReady{false};
    // Measurements (audio → display)
    std::atomic<unsigned long long> repaired{0}, crackles{0}, found{0};
    std::atomic<unsigned> xruns{0};
    std::atomic<float> load{0.f}, loadMax{0.f};
    std::atomic<float> peakIn[2], peakOut[2];
    std::atomic<unsigned> satCount{0};      // input samples at 0 dBFS (clipping)
    std::atomic<bool> rtOk{false};
    std::atomic<bool> failed{false};
    std::atomic<unsigned long long> blocks{0};   // periods processed (watchdog: the sound card is stuck)
    SideRing side;                 // dynamics of the side, ORIGINAL sound (after the phono preamp)
    LevelRing lv;                  // balance / stereo / noise sums (after the phono preamp)
    std::atomic<bool> recClean{false};   // the recording in progress takes the cleaned sound
#ifdef VC_RECORD
    Recorder* rec = nullptr;      // RAW turntable sound → file (before any processing)
#endif
    Shared() { for (int c = 0; c < 2; ++c) { peakIn[c] = 0.f; peakOut[c] = 0.f; } }
};

// A sound card asked by the control page: only real cards ("hw:1,0", "plughw:…",
// "default"). Other ALSA names can write files: they stay reserved to the command line.
static bool pageDevice(const std::string& d) {
    if (d.empty() || d == "default") return true;
    const size_t n = d.compare(0, 3, "hw:") == 0 ? 3 : d.compare(0, 7, "plughw:") == 0 ? 7 : 0;
    return n && d.size() > n && d.size() < 64 &&
           d.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_=,", n) == std::string::npos;
}

// ---- Persistent settings ----
struct Settings {
    float declick = declickIntensityForSens(kDefaultDeclickSens);
    float decrackle = decrackleIntensityForSens(kDefaultDecrackleSens);
    float maxClick = kDefaultMaxClickMs;
    int protect = kDefaultProtect, mode = 2;
    bool sensAuto = false;         // "Auto" sensitivity: the program applies the setting suited to the record
    bool multiband = kDefaultMultiband;
    bool stereo = kDefaultStereo;
    bool riaa = false;
    float phonoGainDb = 12.f;
    bool rumble = true;
    bool recClean = false;         // recording: false = raw turntable sound, true = cleaned sound
    int recFmt = 0;                // recording file: 0 FLAC, 1 WAV
    int recTo = 0;                 // where to record: 0 SD card (~/recordings), 1 USB key
    bool recAuto = false;          // automatic recording: one file per side (stylus dropped → arm raised)
    std::string recBase;           // name typed in the page (base of the automatic names)
    int recBits = 0;               // 0 = maximum (FLAC 24 bits, WAV 32-bit float), or 16 / 24 / 32
    std::string layout;            // order of the cards of the page ("id,id|id,id"), empty = default
    // Anti-distortion
    bool adOn = false, adAutoPos = true;
    float armLen = 222.f, null1 = 60.325f, null2 = 117.42f, stylusUm = 7.6f;
    float posMm = 100.f, sideMin = 20.f, adInt = 1.f;
    int align = 2, stylus = 2, disc = 0;
    std::string inDev, outDev;     // "" = chosen automatically (see autoDevices)
    unsigned rate = 48000;
    int periods = 3;
};

// Common sensitivity (single slider): -1 if declick and decrackle differ ("custom").
static int commonSens(const Settings& s) {
    const int a = declickSensForIntensity(s.declick), b = decrackleSensForIntensity(s.decrackle);
    return (a >= 0 && a == b) ? a : -1;
}
static std::string settingsToJson(const Settings& s) {
    char b[4096];
    std::snprintf(b, sizeof b,
                  "{\"scale\":3,\"ad\":%d,\"armLen\":%g,\"align\":%d,\"null1\":%g,\"null2\":%g,\"stylus\":%d,\"stylusUm\":%g,\"disc\":%d,\"autoPos\":%d,\"posMm\":%g,\"sideMin\":%g,\"adInt\":%g,"
                  "\"sens\":%d,\"sensDeclick\":%d,\"sensDecrackle\":%d,\"declick\":%g,\"decrackle\":%g,\"protect\":%d,\"maxclick\":%g,\"multiband\":%d,\"stereo\":%d,\"riaa\":%d,\"phonoGain\":%g,\"rumble\":%d,\"recClean\":%d,\"recFmt\":%d,\"recBits\":%d,\"recAuto\":%d,\"recBase\":\"%s\",\"layout\":\"%s\",\"mode\":%d,\"sensAuto\":%d,\"recTo\":%d,"
                  "\"in\":\"%s\",\"out\":\"%s\",\"rate\":%u,\"periods\":%d}",
                  s.adOn ? 1 : 0, s.armLen, s.align, s.null1, s.null2, s.stylus, s.stylusUm, s.disc, s.adAutoPos ? 1 : 0, s.posMm, s.sideMin, s.adInt,
                  commonSens(s), declickSensForIntensity(s.declick), decrackleSensForIntensity(s.decrackle), s.declick, s.decrackle, s.protect, s.maxClick, s.multiband ? 1 : 0, s.stereo ? 1 : 0, s.riaa ? 1 : 0, s.phonoGainDb, s.rumble ? 1 : 0, s.recClean ? 1 : 0, s.recFmt, s.recBits, s.recAuto ? 1 : 0, jsonEscape(s.recBase).c_str(), jsonEscape(s.layout).c_str(), s.mode, s.sensAuto ? 1 : 0, s.recTo,
                  jsonEscape(s.inDev).c_str(), jsonEscape(s.outDev).c_str(), s.rate, s.periods);
    return b;
}
static void settingsFromJson(const JsonFlat& j, Settings& s) {
    // A sensitivity chosen by hand ends the Auto mode; "sensAuto" (read after) turns it on.
    if (j.has("sens") || j.has("sensDeclick") || j.has("sensDecrackle") || j.has("declick") || j.has("decrackle")) s.sensAuto = false;
    if (j.has("sens")) { const int v = int(j.num("sens")); s.declick = declickIntensityForSens(v); s.decrackle = decrackleIntensityForSens(v); }
    if (j.has("sensDeclick")) s.declick = declickIntensityForSens(int(j.num("sensDeclick")));
    if (j.has("sensDecrackle")) s.decrackle = decrackleIntensityForSens(int(j.num("sensDecrackle")));
    if (j.has("declick")) s.declick = float(std::fmin(10, std::fmax(0, j.num("declick"))));
    if (j.has("decrackle")) s.decrackle = float(std::fmin(10, std::fmax(0, j.num("decrackle"))));
    if (j.has("protect")) s.protect = int(std::fmin(2, std::fmax(0, j.num("protect"))));
    if (j.has("maxclick")) s.maxClick = float(std::fmin(5, std::fmax(0.5, j.num("maxclick"))));
    if (j.has("multiband")) s.multiband = j.num("multiband") != 0;
    if (j.has("stereo")) s.stereo = j.num("stereo") != 0;
    if (j.has("riaa")) s.riaa = j.num("riaa") != 0;
    if (j.has("phonoGain")) s.phonoGainDb = float(std::fmin(40, std::fmax(0, j.num("phonoGain"))));
    if (j.has("rumble")) s.rumble = j.num("rumble") != 0;
    if (j.has("recClean")) s.recClean = j.num("recClean") != 0;
    if (j.has("recFmt")) s.recFmt = j.num("recFmt") != 0 ? 1 : 0;
    if (j.has("recTo")) s.recTo = j.num("recTo") != 0 ? 1 : 0;
    if (j.has("recBits")) { const int b = int(j.num("recBits")); s.recBits = (b == 16 || b == 24 || b == 32) ? b : 0; }
    if (j.has("layout")) s.layout = j.str("layout").substr(0, 400);
    if (j.has("recAuto")) s.recAuto = j.num("recAuto") != 0;
    if (j.has("sensAuto")) s.sensAuto = j.num("sensAuto") != 0;
    if (j.has("recBase")) { std::string b = j.str("recBase").substr(0, 400); s.recBase = b; }
    auto clampf = [](double v, double lo, double hi) { return float(std::fmin(hi, std::fmax(lo, v))); };
    if (j.has("ad")) s.adOn = j.num("ad") != 0;
    if (j.has("armLen")) s.armLen = clampf(j.num("armLen"), 150, 400);
    if (j.has("align")) s.align = int(clampf(j.num("align"), 0, 3));
    if (j.has("null1")) s.null1 = clampf(j.num("null1"), 50, 140);
    if (j.has("null2")) s.null2 = clampf(j.num("null2"), 50, 146);
    if (j.has("stylus")) s.stylus = int(clampf(j.num("stylus"), 0, 5));
    if (j.has("stylusUm")) s.stylusUm = clampf(j.num("stylusUm"), 1, 25);
    if (j.has("disc")) s.disc = int(clampf(j.num("disc"), 0, 2));
    if (j.has("autoPos")) s.adAutoPos = j.num("autoPos") != 0;
    if (j.has("posMm")) s.posMm = clampf(j.num("posMm"), 50, 150);
    if (j.has("sideMin")) s.sideMin = clampf(j.num("sideMin"), 2, 40);
    if (j.has("adInt")) s.adInt = clampf(j.num("adInt"), 0, 1.5);
    if (j.has("mode")) s.mode = int(std::fmin(2, std::fmax(0, j.num("mode"))));
    if (j.has("in")) s.inDev = j.str("in");
    if (j.has("out")) s.outDev = j.str("out");
    if (j.has("rate")) s.rate = unsigned(std::fmin(192000, std::fmax(8000, j.num("rate"))));
    if (j.has("periods")) s.periods = int(std::fmin(8, std::fmax(2, j.num("periods"))));
}
// ---- Conversion between the card format and ±1 floats ----
struct Format { snd_pcm_format_t f; int bytes; const char* name; };
static const Format kFormats[] = {
    {SND_PCM_FORMAT_S32_LE, 4, "32 bits"},
    {SND_PCM_FORMAT_S24_3LE, 3, "24 bits"},
    {SND_PCM_FORMAT_S24_LE, 4, "24 bits (in 32)"},
    {SND_PCM_FORMAT_S16_LE, 2, "16 bits"},
};

static inline float toFloat(const uint8_t* p, snd_pcm_format_t f) {
    switch (f) {
        case SND_PCM_FORMAT_S32_LE: { int32_t v; std::memcpy(&v, p, 4); return v * (1.f / 2147483648.f); }
        case SND_PCM_FORMAT_S24_3LE: { int32_t v = int32_t((uint32_t(p[0]) << 8) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 24)) >> 8; return v * (1.f / 8388608.f); }
        case SND_PCM_FORMAT_S24_LE: { int32_t v; std::memcpy(&v, p, 4); v = int32_t(uint32_t(v) << 8) >> 8; return v * (1.f / 8388608.f); }
        default: { int16_t v; std::memcpy(&v, p, 2); return v * (1.f / 32768.f); }
    }
}
static inline void fromFloat(float x, uint8_t* p, snd_pcm_format_t f) {
    // Multiplications by powers of 2: exact. An unmodified sample therefore
    // gets back exactly its original value.
    if (!(x == x)) x = 0.f;  // NaN → silence
    switch (f) {
        case SND_PCM_FORMAT_S32_LE: {
            int32_t v = (x >= 1.f) ? INT32_MAX : (x <= -1.f) ? INT32_MIN : int32_t(std::lrintf(x * 2147483648.f));
            std::memcpy(p, &v, 4); break;
        }
        case SND_PCM_FORMAT_S24_3LE: case SND_PCM_FORMAT_S24_LE: {
            float y = std::fmin(std::fmax(x * 8388608.f, -8388608.f), 8388607.f);
            int32_t v = int32_t(std::lrintf(y));
            if (f == SND_PCM_FORMAT_S24_LE) std::memcpy(p, &v, 4);
            else { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); p[2] = uint8_t(v >> 16); }
            break;
        }
        default: {
            float y = std::fmin(std::fmax(x * 32768.f, -32768.f), 32767.f);
            int16_t v = int16_t(std::lrintf(y));
            std::memcpy(p, &v, 2);
        }
    }
}

// ---- ALSA configuration ----
static bool setupPcm(snd_pcm_t* h, const Format& fm, unsigned rate, int ch, snd_pcm_uframes_t& period,
                     snd_pcm_uframes_t& buffer, int nperiods, bool playback) {
    snd_pcm_hw_params_t* hw;
    snd_pcm_hw_params_alloca(&hw);
    if (snd_pcm_hw_params_any(h, hw) < 0) return false;
    snd_pcm_hw_params_set_rate_resample(h, hw, 0);
    if (snd_pcm_hw_params_set_access(h, hw, SND_PCM_ACCESS_RW_INTERLEAVED) < 0) return false;
    if (snd_pcm_hw_params_set_format(h, hw, fm.f) < 0) return false;
    if (snd_pcm_hw_params_set_channels(h, hw, ch) < 0) return false;
    if (snd_pcm_hw_params_set_rate(h, hw, rate, 0) < 0) return false;
    snd_pcm_uframes_t p = period;
    int dir = 0;
    if (snd_pcm_hw_params_set_period_size_near(h, hw, &p, &dir) < 0) return false;
    snd_pcm_uframes_t b = p * nperiods;
    if (snd_pcm_hw_params_set_buffer_size_near(h, hw, &b) < 0) return false;
    if (snd_pcm_hw_params(h, hw) < 0) return false;
    snd_pcm_hw_params_get_period_size(hw, &period, &dir);
    snd_pcm_hw_params_get_buffer_size(hw, &buffer);
    snd_pcm_sw_params_t* sw;
    snd_pcm_sw_params_alloca(&sw);
    snd_pcm_sw_params_current(h, sw);
    snd_pcm_sw_params_set_avail_min(h, sw, period);
    snd_pcm_sw_params_set_start_threshold(h, sw, playback ? buffer * 2 : 1);  // manual start
    return snd_pcm_sw_params(h, sw) >= 0;
}

// Capabilities of a device: rates and best format. If `h` is already open
// (device in use), it is queried.
struct Caps { std::vector<unsigned> rates; std::string bestFormat; bool ok = false; };
static Caps probeHandle(snd_pcm_t* h, int ch) {
    Caps c;
    snd_pcm_hw_params_t* hw;
    snd_pcm_hw_params_alloca(&hw);
    if (snd_pcm_hw_params_any(h, hw) < 0) return c;
    snd_pcm_hw_params_set_rate_resample(h, hw, 0);
    if (snd_pcm_hw_params_test_channels(h, hw, ch) < 0) return c;
    for (unsigned r : kRates) if (snd_pcm_hw_params_test_rate(h, hw, r, 0) == 0) c.rates.push_back(r);
    for (const auto& f : kFormats) if (snd_pcm_hw_params_test_format(h, hw, f.f) == 0) { c.bestFormat = f.name; break; }
    c.ok = !c.rates.empty();
    return c;
}
static Caps probeDevice(const std::string& dev, snd_pcm_stream_t st, int ch) {
    snd_pcm_t* h = nullptr;
    if (snd_pcm_open(&h, dev.c_str(), st, SND_PCM_NONBLOCK) < 0) return Caps{};
    Caps c = probeHandle(h, ch);
    snd_pcm_close(h);
    return c;
}
// ---- Audio engine ----
struct Engine {
    Settings cfg;
    int channels = 2;
    int periodReq = 0;
    int threads = 2;               // 2: second channel on another core (same result)
    ChannelWorker worker;
    Shared* sh = nullptr;
    snd_pcm_t* cap = nullptr;
    snd_pcm_t* play = nullptr;
    Format fmt{};
    snd_pcm_uframes_t period = 0, buffer = 0;
    bool linked = false;
    bool drift = false;            // two different cards: clock drift correction on the output
    DriftResampler drs;
    DriftControl dctl;
    std::atomic<float> driftPpm{0.f};
    unsigned seenSide = 0;   // last press seen on "start of side"
    Chain dec;
    Caps capsIn, capsOut;
    SideTap sideTap;
    PhonoStage phono[2];
    std::thread th;
    std::atomic<bool> stopReq{false};

    void close() {
        if (cap) { snd_pcm_drop(cap); snd_pcm_close(cap); cap = nullptr; }
        if (play) { snd_pcm_drop(play); snd_pcm_close(play); play = nullptr; }
        linked = false;
    }

    bool open(std::string& err) {
        if (!dec.prepare(cfg.rate, channels)) { err = "invalid sample rate or channel count"; return false; }
        // One core per channel (the Pi has 4): halves the time of each period.
        dec.setWorker(nullptr);
        if (threads >= 2 && channels == 2 && std::thread::hardware_concurrency() >= 2 && (worker.running() || worker.start(75)))
            dec.setWorker(&worker);
        for (auto& ph : phono) { ph.prepare(cfg.rate); ph.setMixNow(sh->riaa.load(), sh->phonoGain.load()); }
        seenSide = sh->adNewSide.load();
        period = periodReq > 0 ? periodReq : dec.hopSize();
        int e;
        if ((e = snd_pcm_open(&cap, cfg.inDev.c_str(), SND_PCM_STREAM_CAPTURE, 0)) < 0) {
            err = "input " + cfg.inDev + ": " + snd_strerror(e);
            if (e == -EBUSY) err += " (already in use: is another audio program or the service still running?)";
            cap = nullptr; return false;
        }
        if ((e = snd_pcm_open(&play, cfg.outDev.c_str(), SND_PCM_STREAM_PLAYBACK, 0)) < 0) {
            err = "output " + cfg.outDev + ": " + snd_strerror(e);
            play = nullptr; close(); return false;
        }
        capsIn = probeHandle(cap, channels);
        capsOut = probeHandle(play, channels);
        bool ok = false;
        // Two different cards: their clocks drift; the output gets 2 more periods of
        // room so that the correction can let its filling move a little.
        drift = cfg.inDev != cfg.outDev;
        for (const auto& f : kFormats) {
            snd_pcm_uframes_t pc = period, bc = 0, pp = period, bp = 0;
            if (setupPcm(cap, f, cfg.rate, channels, pc, bc, cfg.periods, false) &&
                setupPcm(play, f, cfg.rate, channels, pp, bp, cfg.periods + (drift ? 2 : 0), true) && pc == pp) {
                fmt = f; period = pc; buffer = bp; ok = true;
                break;
            }
        }
        if (!ok) {
            err = "the card refuses " + std::to_string(cfg.rate) + " Hz / " + std::to_string(channels) + " channels";
            close(); return false;
        }
        sideTap.prepare(cfg.rate);
        linked = false;  // no input/output link: explicit start of both (see startStreams)
        return true;
    }

    bool startStreams() {
        snd_pcm_drop(play);
        snd_pcm_drop(cap);
        snd_pcm_prepare(play);
        snd_pcm_prepare(cap);
        std::vector<uint8_t> silence(size_t(period) * channels * fmt.bytes, 0);
        const int pre = std::max(1, int(buffer / period) - (drift ? 2 : 1));
        for (int i = 0; i < pre; ++i)
            if (snd_pcm_writei(play, silence.data(), period) < 0) return false;
        if (drift) { drs.prepare(channels, int(period)); dctl.reset(double(pre) * period, cfg.rate); }
        // Start the output then the input. Even if both streams are linked
        // (same card), we check that the OUTPUT really runs: with some USB
        // cards, the link starts the input without the output.
        if (snd_pcm_state(play) != SND_PCM_STATE_RUNNING && snd_pcm_start(play) < 0) return false;
        if (snd_pcm_state(cap) != SND_PCM_STATE_RUNNING && snd_pcm_start(cap) < 0) return false;
        if (snd_pcm_state(play) != SND_PCM_STATE_RUNNING) return false;
        return true;
    }

    void run() {
        // Very small numbers (digital silence in the filters: RIAA, measurements…) are
        // treated as zero for the whole thread: no slow computations when nothing plays.
        vc::DenormalGuard noDenormals;
        sched_param sp{};
        sp.sched_priority = 75;
        sh->rtOk = (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) == 0);

        const int nch = channels;
        const size_t P = period;
        // Buffers allocated BEFORE the audio loop.
        std::vector<uint8_t> inRaw(P * nch * fmt.bytes), outRaw(2 * P * nch * fmt.bytes);
        std::vector<float> planDrift(2 * P * nch);   // output of the drift correction (two cards)
        std::vector<float*> dp(nch);
        for (int c = 0; c < nch; ++c) dp[c] = &planDrift[c * 2 * P];
        std::vector<float> planIn(P * nch), planOut(P * nch), planRest(P * nch);
        std::vector<const float*> ip(nch);
        std::vector<float*> op(nch);
        std::vector<float*> rp(nch);
        for (int c = 0; c < nch; ++c) { ip[c] = &planIn[c * P]; op[c] = &planOut[c * P]; rp[c] = &planRest[c * P]; }
        const double periodSec = double(P) / cfg.rate;
        float loadAvg = 0.f;
        int warm = 50;  // the first periods (start-up) do not count in the maximum

        if (!startStreams()) { sh->failed = true; return; }
        while (gRun && !stopReq.load(std::memory_order_relaxed)) {
            size_t got = 0;
            bool xrun = false;
            while (got < P && gRun) {
                snd_pcm_sframes_t r = snd_pcm_readi(cap, inRaw.data() + got * nch * fmt.bytes, P - got);
                if (r < 0) { xrun = true; break; }
                got += size_t(r);
            }
            if (!gRun || stopReq.load(std::memory_order_relaxed)) break;   // stop asked: no restart
            if (xrun) { sh->xruns++; if (!startStreams()) { sh->failed = true; return; } continue; }

            float pin[2] = {0.f, 0.f}, pout[2] = {0.f, 0.f};
            for (size_t i = 0; i < P; ++i)
                for (int c = 0; c < nch; ++c) {
                    const float v = toFloat(&inRaw[(i * nch + c) * fmt.bytes], fmt.f);
                    planIn[c * P + i] = v;
                    if (c < 2) pin[c] = std::fmax(pin[c], std::fabs(v));
                }

            // Built-in phono preamp: RIAA + rumble filter + gain (fades, no jumps).
            {
                const bool on = sh->riaa.load(std::memory_order_relaxed);
                const double g = sh->phonoGain.load(std::memory_order_relaxed);
                const bool rb = sh->rumble.load(std::memory_order_relaxed);
                if (on || !phono[0].settled(false)) {
                    bool over = false;
                    for (int c = 0; c < nch && c < 2; ++c) {
                        float* x = &planIn[c * P];
                        for (size_t i = 0; i < P; ++i) { x[i] = phono[c].tick(x[i], on, g, rb); over = over || std::fabs(x[i]) >= 0.999f; }
                    }
                    if (over) sh->satPhono.fetch_add(1, std::memory_order_relaxed);
                } else {
                    // Off: the filters keep following the signal (re-enable without a jump).
                    for (int c = 0; c < nch && c < 2; ++c) { float* x = &planIn[c * P]; for (size_t i = 0; i < P; ++i) phono[c].tick(x[i], false, g, rb); }
                }
            }
            // Balance / stereo / noise of the turntable signal (after the phono preamp).
            sh->lv.push(levelSums(ip[0], ip[nch >= 2 ? 1 : 0], P));
            sh->side.push(sideTap.sums(ip[0], ip[nch >= 2 ? 1 : 0], P));   // dynamics of the side (original)
            sh->blocks.fetch_add(1, std::memory_order_relaxed);
            const bool recClean = sh->recClean.load(std::memory_order_relaxed);
#ifdef VC_RECORD
            if (sh->rec && !recClean) sh->rec->push(ip.data(), nch, P);   // raw sound: lock-free copy, never blocking (after the RIAA)
#endif
            ChainParams prm;
            prm.declick.intensity = sh->declick.load(std::memory_order_relaxed);
            prm.declick.maxClickMs = sh->maxClick.load(std::memory_order_relaxed);
            prm.declick.protect = sh->protect.load(std::memory_order_relaxed);
            prm.decrackle.intensity = sh->crackle.load(std::memory_order_relaxed);
            prm.decrackle.protect = prm.declick.protect;
            prm.declick.multiband = prm.decrackle.multiband = sh->multiband.load(std::memory_order_relaxed);
            prm.declick.stereo = prm.decrackle.stereo = sh->stereo.load(std::memory_order_relaxed);
            prm.mode = modeFromInt(sh->mode.load(std::memory_order_relaxed));
            {
                auto& d = prm.dist;
                const auto r = std::memory_order_relaxed;
                d.enabled = sh->adOn.load(r);
                d.arm.effLenMm = sh->adArmLen.load(r);
                d.arm.align = static_cast<Alignment>(sh->adAlign.load(r));
                d.arm.null1 = sh->adNull1.load(r); d.arm.null2 = sh->adNull2.load(r);
                d.stylus = static_cast<StylusType>(sh->adStylus.load(r));
                d.stylusUm = sh->adStylusUm.load(r);
                d.disc.fmt = static_cast<DiscFormat>(sh->adDisc.load(r));
                d.autoPos = sh->adAutoPos.load(r);
                d.posMm = sh->adPosMm.load(r); d.sideMin = sh->adSideMin.load(r); d.intensity = sh->adInt.load(r);
            }
            dec.setParams(prm);
            {
                const unsigned ns = sh->adNewSide.load(std::memory_order_relaxed);
                if (ns != seenSide) { seenSide = ns; dec.distStartSide(); }
            }

            const auto t0 = std::chrono::steady_clock::now();
            dec.process(ip.data(), op.data(), int(P), recClean ? rp.data() : nullptr);
#ifdef VC_RECORD
            if (sh->rec && recClean) sh->rec->push(rp.data(), nch, P);   // cleaned sound (whatever the listening mode)
#endif
            const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            {
                const AntiDistState ds = dec.distState();
                const auto r = std::memory_order_relaxed;
                sh->adRadius.store(float(ds.radiusMm), r); sh->adTrack.store(float(ds.trackDeg), r);
                sh->adGroove.store(float(ds.grooveCms), r); sh->adSide.store(float(ds.sideSec), r);
                sh->adReady.store(ds.levelReady, r);
            }

            // Two cards: the output follows its own clock (adaptive resampling, a few ppm).
            size_t nOut = P;
            const float* src = planOut.data();
            size_t srcStride = P;
            if (drift) {
                nOut = size_t(drs.process(op.data(), int(P), dp.data(), int(2 * P), dctl.step()));
                src = planDrift.data(); srcStride = 2 * P;
            }
            for (size_t i = 0; i < nOut; ++i)
                for (int c = 0; c < nch; ++c) {
                    const float v = src[c * srcStride + i];
                    if (c < 2) pout[c] = std::fmax(pout[c], std::fabs(v));
                    fromFloat(v, &outRaw[(i * nch + c) * fmt.bytes], fmt.f);
                }

            size_t put = 0;
            while (put < nOut && gRun) {
                snd_pcm_sframes_t w = snd_pcm_writei(play, outRaw.data() + put * nch * fmt.bytes, nOut - put);
                if (w < 0) { xrun = true; break; }
                put += size_t(w);
            }
            if (drift && !xrun) {
                snd_pcm_sframes_t d = 0;
                if (snd_pcm_delay(play, &d) == 0) { dctl.update(double(d), periodSec); driftPpm.store(float(dctl.ppm()), std::memory_order_relaxed); }
            }
            if (xrun && !stopReq.load(std::memory_order_relaxed)) { sh->xruns++; if (!startStreams()) { sh->failed = true; return; } }

            const float ld = float(100.0 * dt / periodSec);
            loadAvg = 0.98f * loadAvg + 0.02f * ld;
            sh->load.store(loadAvg, std::memory_order_relaxed);
            if (warm > 0) { --warm; loadAvg = ld; }
            else if (ld > sh->loadMax.load(std::memory_order_relaxed)) sh->loadMax.store(ld, std::memory_order_relaxed);
            sh->repaired.store(dec.declickStats().repaired, std::memory_order_relaxed);
            sh->crackles.store(dec.decrackleStats().repaired, std::memory_order_relaxed);
            sh->found.store(dec.declickStats().found, std::memory_order_relaxed);
            for (int c = 0; c < 2; ++c) {
                const int cc = std::min(c, nch - 1);
                sh->peakIn[c].store(std::fmax(pin[cc], sh->peakIn[c].load(std::memory_order_relaxed)), std::memory_order_relaxed);
                sh->peakOut[c].store(std::fmax(pout[cc], sh->peakOut[c].load(std::memory_order_relaxed)), std::memory_order_relaxed);
            }
            if (std::fmax(pin[0], pin[1]) >= 0.999f) sh->satCount.fetch_add(1, std::memory_order_relaxed);
        }
    }

    void startThread() { stopReq = false; sh->failed = false; th = std::thread([this] { run(); }); }
    void stopThread() { stopReq = true; if (th.joinable()) th.join(); }
};

// ---- Sound card chosen automatically ----
// Works on any Raspberry Pi without settings: card 0 is the headphone output on a
// Pi 4 / 5 (no input), HDMI cards have no input either. The first card with an input
// AND an output is taken (a USB card first); otherwise the first input and the first
// output. Used at the first start, and when the card saved is not there any more
// (another USB port, other card number after a reboot).
static bool autoDevices(std::string& in, std::string& out, int ch) {
    std::vector<std::string> both, ins, outs;
    int card = -1;
    while (snd_card_next(&card) == 0 && card >= 0) {
        const std::string dev = "hw:" + std::to_string(card) + ",0";
        const bool ci = probeDevice(dev, SND_PCM_STREAM_CAPTURE, ch).ok, co = probeDevice(dev, SND_PCM_STREAM_PLAYBACK, ch).ok;
        struct stat stv;
        const bool usbCard = ::stat(("/proc/asound/card" + std::to_string(card) + "/usbid").c_str(), &stv) == 0;
        if (ci && co) { if (usbCard) both.insert(both.begin(), dev); else both.push_back(dev); }
        if (ci) ins.push_back(dev);
        if (co) outs.push_back(dev);
    }
    if (!both.empty()) { in = out = both.front(); return true; }
    if (!ins.empty() && !outs.empty()) { in = ins.front(); out = outs.front(); return true; }
    return false;
}
// The card saved can still be opened (input and output)?
static bool devicesPresent(const std::string& in, const std::string& out, int ch) {
    if (in.empty() || out.empty()) return false;
    return probeDevice(in, SND_PCM_STREAM_CAPTURE, ch).ok && probeDevice(out, SND_PCM_STREAM_PLAYBACK, ch).ok;
}

// ---- List of sound cards ----
static std::string cardsJson(const Engine& eng, bool engineOpen) {
    std::ostringstream o;
    o << "{\"type\":\"cards\",\"cards\":[";
    int card = -1;
    bool first = true;
    while (snd_card_next(&card) == 0 && card >= 0) {
        char* name = nullptr; char* id = nullptr;
        snd_card_get_name(card, &name);
        snd_ctl_t* ctl = nullptr;
        std::string cid;
        char hwn[16]; std::snprintf(hwn, sizeof hwn, "hw:%d", card);
        if (snd_ctl_open(&ctl, hwn, 0) == 0) {
            snd_ctl_card_info_t* info; snd_ctl_card_info_alloca(&info);
            if (snd_ctl_card_info(ctl, info) == 0) cid = snd_ctl_card_info_get_id(info);
            snd_ctl_close(ctl);
        }
        (void)id;
        const std::string dev = "hw:" + std::to_string(card) + ",0";
        Caps ci, co;
        const bool inUseIn = engineOpen && (eng.cfg.inDev == dev), inUseOut = engineOpen && (eng.cfg.outDev == dev);
        ci = inUseIn ? eng.capsIn : probeDevice(dev, SND_PCM_STREAM_CAPTURE, eng.channels);
        co = inUseOut ? eng.capsOut : probeDevice(dev, SND_PCM_STREAM_PLAYBACK, eng.channels);
        if (!ci.ok && !co.ok) { if (name) free(name); continue; }
        if (!first) o << ",";
        first = false;
        o << "{\"dev\":\"" << dev << "\",\"name\":\"" << jsonEscape(name ? name : cid) << "\",\"in\":[";
        for (size_t i = 0; i < ci.rates.size(); ++i) o << (i ? "," : "") << ci.rates[i];
        o << "],\"out\":[";
        for (size_t i = 0; i < co.rates.size(); ++i) o << (i ? "," : "") << co.rates[i];
        o << "],\"format\":\"" << jsonEscape(ci.ok ? ci.bestFormat : co.bestFormat) << "\"}";
        if (name) free(name);
    }
    o << "]}";
    return o.str();
}

static void usage() {
    std::printf(
        "vc-live — real-time declick + decrackle, with a control page\n\n"
        "Usage: vc-live [options]\n"
        "  -d, --device DEV    sound card for input AND output (default: chosen automatically,\n"
        "                      a USB card with an input and an output first)\n"
        "  --in DEV / --out DEV  input and output on different cards\n"
        "  -r, --rate HZ       44100, 48000 (default), 88200, 96000 (176400, 192000 if the card and the Pi keep up)\n"
        "  --sens N            sensitivity 0..5, declick and decrackle together (default 3, 0 = off)\n"
        "  --declick-sens N    sensitivity of the declicker only 0..5\n"
        "  --decrackle-sens N  sensitivity of the decrackler only 0..5\n"
        "  --declick X / --decrackle X   (advanced) internal intensities 0..10\n"
        "  --protect N         music protection: 0 none, 1 normal, 2 maximum\n"
        "  --mode M            repair (default) | removed | bypass\n"
        "  --maxclick MS       maximum click length (0.5 to 5 ms)\n"
        "  --multiband on|off  fine repair: only the part where the click dominates is replaced (default on)\n"
        "  --stereo on|off     both channels help each other (default on)\n"
        "  --riaa on|off       built-in phono preamp: turntable connected WITHOUT a preamp (default off)\n"
        "  --phono-gain DB     gain after the RIAA, 0 to 40 dB (default 12)\n"
        "  --rumble on|off     15 Hz rumble filter with the RIAA (default on)\n"
        "  --antidist on|off   playback anti-distortion (default off)\n"
        "  --arm-length MM     effective tonearm length (pivot → stylus), default 222\n"
        "  --align A           baerwald | lofgren | stevenson (default)   --nulls R1,R2  custom null points (mm)\n"
        "  --stylus T          conical | elliptical (0.3×0.7) | fine-elliptical (0.2×0.7) | shibata | microline | radius in µm\n"
        "  --disc F            33 | 45 | maxi   --side-min MIN  length of a side (default 20)\n"
        "  --radius MM         fixed stylus position (otherwise: estimated from the stylus drop)\n"
        "  --dist-int X        correction intensity 0..1.5 (default 1)\n"
        "  --http PORT         port of the control page (default 8080, 0 = no page)\n"
        "  --web FILE          HTML page read from disk on every load\n"
        "                      (default /usr/local/share/vinylclean/index.html if present)\n"
        "  --settings FILE     saved settings (default ~/.config/vinylclean/settings.json)\n"
        "  --no-save           do not save the settings\n"
        "  --rec-dir FOLDER    recordings folder (default ~/recordings)\n"
        "  --period N / --periods N   ALSA period size and count (default auto / 3)\n"
        "  --threads 1         everything on one core (default 2: one core per channel, same sound)\n"
        "  --quiet             no status display\n\n"
        "Keys while listening: + / -  sensitivity (both)   c / v  decrackle sensitivity\n"
        "  1 Bypass (original)  2 Removed (what is removed)  3 Repair (cleaned)\n"
        "  p protection (none / normal / maximum)   [ / ]  max click   m fine repair   s stereo   r RIAA\n"
        "  d anti-distortion   n start of side (stylus dropped)   q quit\n");
}

static std::string defaultSettingsPath() {
    const char* h = std::getenv("HOME");
    return std::string(h ? h : "/tmp") + "/.config/vinylclean/settings.json";
}
// Recordings folder: ~/recordings. Installations made before 1.2 used another
// folder name ("enregistrements"): it is kept if it exists and ~/recordings does not.
static std::string defaultRecDir() {
    const char* h = std::getenv("HOME");
    const std::string home = h ? h : ".", now = home + "/recordings", before = home + "/enregistrements";
    struct stat sb {};
    return (::stat(now.c_str(), &sb) != 0 && ::stat(before.c_str(), &sb) == 0) ? before : now;
}
static void mkdirs(const std::string& path) {
    for (size_t i = 1; i < path.size(); ++i)
        if (path[i] == '/') mkdir(path.substr(0, i).c_str(), 0755);
}

// Settings written so that they survive a power cut: a new file, forced onto the
// card, then put in place of the old one in a single step.
static void writeSettings(const std::string& path, const std::string& js) {
    mkdirs(path);
    const std::string tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "w");
    if (!f) return;
    bool ok = std::fprintf(f, "%s\n", js.c_str()) > 0 && std::fflush(f) == 0 && ::fsync(::fileno(f)) == 0;
    ok = std::fclose(f) == 0 && ok;
    if (!ok || std::rename(tmp.c_str(), path.c_str()) != 0) return;
    const int dir = ::open(path.substr(0, path.rfind('/') + 1).c_str(), O_RDONLY | O_DIRECTORY);
    if (dir >= 0) { ::fsync(dir); ::close(dir); }
}

int main(int argc, char** argv) {
    Shared sh;
    Settings st;
    std::string settingsPath = defaultSettingsPath();
    std::string webFile = "/usr/local/share/vinylclean/index.html";
    int httpPort = 8080, period = 0, threads = 2;
    std::string recDir = defaultRecDir();
    bool quiet = false, save = true, devForced = false;

    // 1) Settings file (if it exists), 2) command-line options.
    for (int i = 1; i + 1 < argc; ++i) if (!std::strcmp(argv[i], "--settings")) settingsPath = argv[i + 1];
    {
        std::ifstream f(settingsPath);
        if (f) {
            std::stringstream ss; ss << f.rdbuf(); JsonFlat j;
            if (j.parse(ss.str())) {
                settingsFromJson(j, st);
                // File from 0.5: its intensities followed the old scale.
                // Start again from the default sensitivities (card, rate and
                // protection are kept).
                if (!j.has("scale")) {
                    st.declick = declickIntensityForSens(kDefaultDeclickSens);
                    st.decrackle = decrackleIntensityForSens(kDefaultDecrackleSens);
                }
                // Before 1.1 (separate sliders), the default was declick 3 / decrackle 2:
                // it is brought back to the single slider (3 / 3). A deliberate setting is kept.
                else if (j.num("scale") < 3 && declickSensForIntensity(st.declick) == 3 && decrackleSensForIntensity(st.decrackle) == 2)
                    st.decrackle = decrackleIntensityForSens(3);
            }
        }
    }
    st.recAuto = false;   // never restored: after a start, recording is by hand until asked
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { if (i + 1 >= argc) { usage(); std::exit(1); } return argv[++i]; };
        if (a == "-d" || a == "--device") { st.inDev = st.outDev = next(); devForced = true; }
        else if (a == "--in") { st.inDev = next(); devForced = true; }
        else if (a == "--out") { st.outDev = next(); devForced = true; }
        else if (a == "-r" || a == "--rate") st.rate = unsigned(std::atoi(next().c_str()));
        else if (a == "--sens") { const int v = std::atoi(next().c_str()); st.declick = declickIntensityForSens(v); st.decrackle = decrackleIntensityForSens(v); }
        else if (a == "--declick-sens") st.declick = declickIntensityForSens(std::atoi(next().c_str()));
        else if (a == "--decrackle-sens") st.decrackle = decrackleIntensityForSens(std::atoi(next().c_str()));
        else if (a == "--declick") st.declick = std::strtof(next().c_str(), nullptr);
        else if (a == "--decrackle") st.decrackle = std::strtof(next().c_str(), nullptr);
        else if (a == "--protect") st.protect = std::atoi(next().c_str());
        else if (a == "--maxclick") st.maxClick = std::strtof(next().c_str(), nullptr);
        else if (a == "--multiband") st.multiband = (next() != "off");
        else if (a == "--stereo") st.stereo = (next() != "off");
        else if (a == "--riaa") st.riaa = (next() != "off");
        else if (a == "--phono-gain") st.phonoGainDb = float(std::fmin(40.0, std::fmax(0.0, std::atof(next().c_str()))));
        else if (a == "--rumble") st.rumble = (next() != "off");
        else if (a == "--antidist") st.adOn = (next() != "off");
        else if (a == "--arm-length") st.armLen = float(std::fmin(400.0, std::fmax(150.0, std::atof(next().c_str()))));
        else if (a == "--align") { Alignment al; const std::string v = next(); if (!alignFromName(v, al)) { std::printf("unknown alignment: %s\n", v.c_str()); return 1; } st.align = int(al); }
        else if (a == "--nulls") { const std::string v = next(); float a1 = 0, a2 = 0; if (std::sscanf(v.c_str(), "%f,%f", &a1, &a2) != 2) { std::printf("--nulls expects r1,r2 in mm\n"); return 1; } st.align = int(Alignment::Custom); st.null1 = a1; st.null2 = a2; }
        else if (a == "--stylus") { StylusType t; double um = st.stylusUm; const std::string v = next(); if (!stylusFromName(v, t, um)) { std::printf("unknown stylus: %s\n", v.c_str()); return 1; } st.stylus = int(t); st.stylusUm = float(um); }
        else if (a == "--disc") { DiscFormat d; const std::string v = next(); if (!discFromName(v, d)) { std::printf("unknown format: %s\n", v.c_str()); return 1; } st.disc = int(d); }
        else if (a == "--side-min") st.sideMin = float(std::fmin(40.0, std::fmax(2.0, std::atof(next().c_str()))));
        else if (a == "--radius") { st.adAutoPos = false; st.posMm = float(std::fmin(150.0, std::fmax(50.0, std::atof(next().c_str())))); }
        else if (a == "--dist-int") st.adInt = float(std::fmin(1.5, std::fmax(0.0, std::atof(next().c_str()))));
        else if (a == "--mode") st.mode = int(modeFromName(next().c_str()));
        else if (a == "--http") httpPort = std::atoi(next().c_str());
        else if (a == "--web") webFile = next();
        else if (a == "--settings") next();
        else if (a == "--no-save") save = false;
        else if (a == "--rec-dir") recDir = next();
        else if (a == "--period") period = std::atoi(next().c_str());
        else if (a == "--threads") threads = std::atoi(next().c_str());
        else if (a == "--periods") st.periods = std::max(2, std::atoi(next().c_str()));
        else if (a == "--quiet") quiet = true;
        else if (a == "-h" || a == "--help") { usage(); return 0; }
        else { std::printf("unknown option: %s\n\n", a.c_str()); usage(); return 1; }
    }
    st.declick = std::fmin(10.f, std::fmax(0.f, st.declick));
    st.decrackle = std::fmin(10.f, std::fmax(0.f, st.decrackle));
    st.protect = std::min(2, std::max(0, st.protect));
    st.maxClick = std::fmin(5.f, std::fmax(0.5f, st.maxClick));

    auto pushToShared = [&](const Settings& s) {
        sh.declick = s.declick; sh.crackle = s.decrackle; sh.protect = s.protect;
        sh.maxClick = s.maxClick; sh.mode = s.mode; sh.multiband = s.multiband; sh.stereo = s.stereo;
        sh.riaa = s.riaa; sh.phonoGain = float(std::pow(10.0, s.phonoGainDb / 20.0)); sh.rumble = s.rumble;
        sh.adArmLen = s.armLen; sh.adAlign = s.align; sh.adNull1 = s.null1; sh.adNull2 = s.null2;
        sh.adStylus = s.stylus; sh.adStylusUm = s.stylusUm; sh.adDisc = s.disc; sh.adAutoPos = s.adAutoPos;
        sh.adPosMm = s.posMm; sh.adSideMin = s.sideMin; sh.adInt = s.adInt; sh.adOn = s.adOn;
    };
    pushToShared(st);

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    std::signal(SIGPIPE, SIG_IGN);
    if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0 && !quiet)
        std::printf("Note: memory not locked (memlock rights) — usually harmless.\n");

    // State shared with the web thread (lock: never in the audio thread).
    std::mutex stMutex;
    Settings pending;
    std::atomic<bool> checkReq{false};   // "Check" button
    std::string powerReq;                // "reboot" / "poweroff" (under stMutex)
    std::atomic<bool> updCheckReq{false}, updStartReq{false};   // "Update" buttons
    std::atomic<bool> reconfig{false}, dirty{false}, wantCards{false}, changed{false}, sideNew{false}, floorNew{false}, wantSides{true}, sidesClear{false};
    // History of the sides, next to the settings file.
    const std::string sidesPath = settingsPath.substr(0, settingsPath.rfind('/') + 1) + "sides.txt";
    auto openHist = [](const std::string& f, const char* m) { return std::fopen(f.c_str(), m); };
    SideHistory sideHist;
    unsigned seenAutoSides = 0, seenDrops = 0, seenLifts = 0;
    bool autoRec = false;           // the recording in progress was started by itself
    sideHist.load(sidesPath, openHist);
    std::string lastError;
    Engine eng;
    eng.sh = &sh;
    eng.periodReq = period;
    eng.threads = threads;
    std::atomic<bool> engineOpen{false};

    // ---- Recording ----
#ifdef VC_RECORD
    Recorder rec;
    sh.rec = &rec;
    ::mkdir(recDir.c_str(), 0755);
    UsbKey usb;                                     // USB key (copies, recording onto it)
    // Tests only (another tree / helper; sudo still allows the installed helper only).
    if (const char* e = std::getenv("VC_USB_SYS")) usb.sysBlock = e;
    if (const char* e = std::getenv("VC_USB_MOUNTS")) usb.procMounts = e;
    if (const char* e = std::getenv("VC_USB_HELPER")) usb.helper = e;
    std::string curDir = recDir;                    // folder of the current (or last) recording
#endif
    // 1 start, 2 stop, 3 delete ("usb:" + name on the key), 4 automatic start, 5 automatic stop,
    // 6 copy to the key, 7 copy all to the key, 8 cancel the copies, 9 eject the key, 10 try the key again.
    struct RecCmd { int kind; std::string arg; };
    std::vector<RecCmd> recCmds;                    // queue: web thread → main thread (stMutex)
    std::string recMsg;                             // last message (error, automatic stop…)
    std::string recName;                            // displayed name of the current file
    std::atomic<bool> wantRecs{true};

    // ---- Web page ----
    WebServer web;
    auto stateJson = [&]() {
        std::lock_guard<std::mutex> lk(stMutex);
        std::string s = settingsToJson(st);
        s.insert(1, "\"type\":\"settings\",");
        return s;
    };
    WebServer::Callbacks cb;
    cb.onConnect = [&]() { wantCards = true; wantRecs = true; wantSides = true; return stateJson(); };
#ifdef VC_RECORD
    cb.downloadPath = [&](const std::string& name) -> std::string {
        std::string full;
        if (name.compare(0, 4, "usb:") == 0) {   // a recording on the USB key
            const std::string d = usb.readyDir();
            return !d.empty() && validRecFile(d, name.substr(4), &full) ? full : std::string();
        }
        return validRecFile(recDir, name, &full) ? full : std::string();
    };
#endif
    cb.onMessage = [&](const std::string& m) -> std::string {
        JsonFlat j;
        if (!j.parse(m)) return "";
        const std::string cmd = j.str("cmd");
        if (cmd == "set") {
            std::lock_guard<std::mutex> lk(stMutex);
            Settings s = st;
            settingsFromJson(j, s);
            if (s.inDev != st.inDev && !pageDevice(s.inDev)) s.inDev = st.inDev;
            if (s.outDev != st.outDev && !pageDevice(s.outDev)) s.outDev = st.outDev;
            // Another phono preamp setting = another signal: the dynamics of the side
            // start again (blocks measured before and after would be mixed).
            if (s.riaa != st.riaa || s.phonoGainDb != st.phonoGainDb || s.inDev != st.inDev) sideNew = floorNew = true;
            const bool audioChange = s.inDev != st.inDev || s.outDev != st.outDev || s.rate != st.rate || s.periods != st.periods;
            if (audioChange) { pending = s; reconfig = true; s.inDev = st.inDev; s.outDev = st.outDev; s.rate = st.rate; s.periods = st.periods; }
            st = s;
            pushToShared(st);
            dirty = true;
            changed = true;   // the main thread will send the state back to ALL screens
        } else if (cmd == "cards") {
            wantCards = true;
        } else if (cmd == "sides") {
            wantSides = true;
        } else if (cmd == "sides_clear") {
            sidesClear = true;
        } else if (cmd == "audio_restart") {   // "Restart the sound" button: card closed and opened again
            std::lock_guard<std::mutex> lk(stMutex);
            pending = st; reconfig = true;
        } else if (cmd == "check") {
            checkReq = true;
        } else if (cmd == "update_check") {
            updCheckReq = true;
        } else if (cmd == "update_start") {
            updStartReq = true;
        } else if (cmd == "power") {           // "Restart the Pi" / "Shut down the Pi"
            const std::string what = j.str("what");
            if (what == "reboot" || what == "poweroff") { std::lock_guard<std::mutex> lk(stMutex); powerReq = what; }
        } else if (cmd == "side_new") {
            sideNew = true;              // "New side": the dynamics of the side start again
        } else if (cmd == "ad_side") {
            sh.adNewSide.fetch_add(1);   // "stylus dropped at the start of the side"
            sideNew = true;
        } else if (cmd == "rec_start" || cmd == "rec_stop" || cmd == "rec_delete") {
            std::lock_guard<std::mutex> lk(stMutex);
            // In automatic mode, "Record" records the side in progress the same way: automatic
            // name ("<base> A"…) and saved when the arm is raised.
            recCmds.push_back({cmd == "rec_start" ? (st.recAuto ? 4 : 1) : cmd == "rec_stop" ? 2 : 3, j.str(cmd == "rec_delete" ? "file" : "name")});
        } else if (cmd == "usb_copy" || cmd == "usb_copy_all" || cmd == "usb_cancel" || cmd == "usb_eject" || cmd == "usb_retry") {
            std::lock_guard<std::mutex> lk(stMutex);
            const int k = cmd == "usb_copy" ? 6 : cmd == "usb_copy_all" ? 7 : cmd == "usb_cancel" ? 8 : cmd == "usb_eject" ? 9 : 10;
            recCmds.push_back({k, j.str("file")});
        }
        return "";
    };
    if (httpPort > 0) {
        std::string err;
        if (!web.start(httpPort, webFile, kIndexHtml, cb, err)) std::printf("Control page unavailable: %s\n", err.c_str());
        else if (!quiet) std::printf("Control page: http://%s.local:%d  (or http://<Pi address>:%d)\n",
                                     [] { static char h[64]; gethostname(h, sizeof h); return h; }(), httpPort, httpPort);
    }

    // ---- Keyboard ----
    termios oldt{};
    const bool tty = isatty(0) && !quiet;
    if (tty) {
        tcgetattr(0, &oldt);
        termios t = oldt;
        t.c_lflag &= ~(ICANON | ECHO);
        tcsetattr(0, TCSANOW, &t);
    }

    auto openEngine = [&](const Settings& want) -> bool {
        eng.cfg = want;
        std::string err;
        if (!eng.open(err)) {
            std::lock_guard<std::mutex> lk(stMutex);
            lastError = err;
            return false;
        }
        { std::lock_guard<std::mutex> lk(stMutex); lastError.clear(); }
        sh.xruns = 0; sh.loadMax = 0.f;
        eng.startThread();
        engineOpen = true;
        if (!quiet) {
            const double ioMs = 1000.0 * eng.buffer / want.rate, dspMs = 1000.0 * eng.dec.latency() / want.rate;
            std::printf("\nvc-live: input %s, output %s, %u Hz, %d channels, %s; latency ≈ %.0f ms\n",
                        want.inDev.c_str(), want.outDev.c_str(), want.rate, eng.channels, eng.fmt.name, dspMs + ioMs);
        }
        return true;
    };

    SideMeter side;
    AutoSens autoSens;
    side.reset(st.rate);
    LevelStats levels;
    levels.reset(st.rate);
    auto lastLoud = std::chrono::steady_clock::now();
    Settings good = st;  // last audio configuration that worked
    unsigned autoRestarts = 0;                  // sound card stuck → restarted (watchdog)
    // Just after start-up, some USB cards run but stay silent until they are opened
    // again: the card is reopened twice, 10 s and 30 s after it was first opened.
    int bootReopens = 0;
    std::chrono::steady_clock::time_point bootOpened{};
    std::thread checkTh;
    std::atomic<bool> checkRunning{false}, checkDone{false};
    std::string checkResult;
    // "Update" (scripts/vc-update). The folder of its status and log.
    const std::string updDir = "/run/vinylclean-update";
    std::string updSeen = updateProgress(updDir).status;         // an end already there at start is not ours
    UpdateProgress upd;
    std::string latest, updResult;       // latest published version (updResult: under stMutex)
    std::thread updTh;
    std::atomic<bool> updChecking{false}, updChecked{false};
    // Card chosen automatically: first start, or the card saved is not there any more.
    auto chooseCard = [&]() -> bool {
        if (devForced) return false;
        std::string i, o;
        { std::lock_guard<std::mutex> lk(stMutex); if (devicesPresent(st.inDev, st.outDev, 2)) return false; }
        if (!autoDevices(i, o, 2)) return false;
        std::lock_guard<std::mutex> lk(stMutex);
        if (i == st.inDev && o == st.outDev) return false;
        if (!quiet) std::printf("\nSound card chosen automatically: %s / %s\n", i.c_str(), o.c_str());
        st.inDev = i; st.outDev = o; dirty = true;
        return true;
    };
    chooseCard();
    if (!openEngine(st)) {
        std::printf("Error: %s\n", lastError.c_str());
        if (httpPort <= 0) return 1;
        std::printf("The control page stays available to choose another card.\n");
    } else good = st;

    if (tty) std::printf("Keys: 1/2/3 listening, +/- sensitivity, c/v decrackle only, p protection, [ ] max click, m fine repair, s stereo, r RIAA, q quit\n");

    auto lastPrint = std::chrono::steady_clock::now();
    auto lastBcast = lastPrint, lastSave = lastPrint, lastRetry = lastPrint;
    bool rtReported = false;
    while (gRun) {
        // Keyboard (or simply a 50 ms wait).
        pollfd pfd{0, POLLIN, 0};
        if (tty && poll(&pfd, 1, 50) > 0) {
            char c = 0;
            if (read(0, &c, 1) == 1) {
                std::lock_guard<std::mutex> lk(stMutex);
                Settings s = st;
                // Next / previous sensitivity (from a "custom" value, the closest one).
                auto step = [](float v, int dir, float (*f)(int)) {
                    int cur = 0;
                    for (int k = 0; k <= kMaxSens; ++k) if (f(k) <= v + 1e-3f) cur = k;
                    if (dir < 0 && f(cur) < v - 1e-3f) ++cur;
                    return f(std::clamp(cur + dir, 0, kMaxSens));
                };
                if (c && std::strchr("+=-_cCvV", c)) s.sensAuto = false;   // a sensitivity chosen by hand ends the Auto mode
                switch (c) {
                    case '+': case '=': s.declick = step(s.declick, +1, declickIntensityForSens); s.decrackle = step(s.decrackle, +1, decrackleIntensityForSens); break;
                    case '-': case '_': s.declick = step(s.declick, -1, declickIntensityForSens); s.decrackle = step(s.decrackle, -1, decrackleIntensityForSens); break;
                    case 'c': case 'C': s.decrackle = step(s.decrackle, +1, decrackleIntensityForSens); break;
                    case 'v': case 'V': s.decrackle = step(s.decrackle, -1, decrackleIntensityForSens); break;
                    case 'p': case 'P': s.protect = (s.protect + 1) % 3; break;
                    case '[': s.maxClick = std::fmax(0.5f, s.maxClick - 0.5f); break;
                    case ']': s.maxClick = std::fmin(5.f, s.maxClick + 0.5f); break;
                    case 'm': case 'M': s.multiband = !s.multiband; break;
                    case 's': case 'S': s.stereo = !s.stereo; break;
                    case 'r': case 'R': s.riaa = !s.riaa; break;
                    case 'd': case 'D': s.adOn = !s.adOn; break;
                    case 'n': case 'N': sh.adNewSide.fetch_add(1); break;
                    case '1': s.mode = 0; break;
                    case '2': s.mode = 1; break;
                    case '3': s.mode = 2; break;
                    case 'q': case 'Q': gRun = false; break;
                    default: break;
                }
                st = s;
                pushToShared(st);
                dirty = true;
                changed = true;
                lastPrint -= std::chrono::seconds(5);
            }
        } else if (!tty) {
            usleep(50000);
        }
        const auto now = std::chrono::steady_clock::now();

#ifdef VC_RECORD
        // Recording: page commands, automatic stops.
        // recMsg is sent to the page as "code|detail|duration|lost": the page shows it
        // in its own language (see web/index.html, recMessage()).
        auto recStop = [&](const std::string& code) {
            if (!rec.recording()) return;
            const std::string e = rec.error();
            // Automatic stop (arm raised): the silence held back in memory is dropped,
            // about 1 s of it stays at the end of the file.
            const bool drop = code == "stop_auto";
            const double sec = rec.seconds() - (drop ? rec.heldSeconds() : 0.0);
            const uint64_t lost = rec.droppedBlocks();
            rec.stop(drop);
            // A stylus "dropped" for a few seconds only (record handled, arm moved): not a side,
            // the file is thrown away.
            std::string c2 = code;
            if (drop && sec < kAutoMinS && e.empty()) { if (::unlink((curDir + "/" + recName).c_str()) == 0) c2 = "auto_short"; }
            char d[32];
            std::snprintf(d, sizeof d, "%d:%02d", int(sec) / 60, int(sec) % 60);
            const std::string msg = c2 + "|" + (e.empty() ? recName : e) + "|" + d + "|" + (lost ? "1" : "0");
            { std::lock_guard<std::mutex> lk(stMutex); recMsg = msg; }
            if (!quiet) std::printf("\nRecording finished (%s): %s, %s%s%s\n", code.c_str(), recName.c_str(), d,
                                    e.empty() ? "" : ", ", e.c_str());
            wantRecs = true;
        };
        {
            std::vector<RecCmd> cmds;
            { std::lock_guard<std::mutex> lk(stMutex); cmds.swap(recCmds); }
            for (auto& c : cmds) {
                // USB key: copies, eject.
                if (c.kind >= 6 && c.kind <= 10) {
                    const bool recOnKey = rec.recording() && curDir != recDir;
                    if (c.kind == 6) { if (!(rec.recording() && curDir == recDir && c.arg == recName)) usb.copy(recDir, c.arg); }
                    else if (c.kind == 7) {
                        for (const auto& e : listRecordings(recDir))
                            if (!(rec.recording() && curDir == recDir && e.name == recName)) usb.copy(recDir, e.name);
                    } else if (c.kind == 8) usb.cancelCopies();
                    else if (c.kind == 9) {
                        if (recOnKey || !usb.eject()) { std::lock_guard<std::mutex> lk(stMutex); recMsg = "usb_busy"; }
                    } else usb.retry();
                    wantRecs = true;
                    continue;
                }
                // Where to record: the USB key if chosen and ready, otherwise the SD card.
                std::string dirW = recDir;
                bool usbMissing = false;
                { std::lock_guard<std::mutex> lk(stMutex); if (st.recTo == 1) { dirW = usb.readyDir(); if (dirW.empty()) { dirW = recDir; usbMissing = true; } } }
                // 4: automatic start (stylus dropped), 5: automatic stop (arm raised).
                bool autoNow = false;
                const std::string otherDir = dirW == recDir ? usb.readyDir() : recDir;   // letters: SD card and key together
                if (c.kind == 4) { if (rec.recording()) continue; c.arg = autoRecName(dirW, c.arg, otherDir); c.kind = 1; autoNow = true; }
                // Manual start too: the name typed gets the next free letter ("… A", "… B"…).
                else if (c.kind == 1 && !rec.recording()) c.arg = autoRecName(dirW, c.arg, otherDir);
                if (c.kind == 5) { if (autoRec && rec.recording()) recStop("stop_auto"); autoRec = false; continue; }
                if (c.kind == 2) autoRec = false;
                if (c.kind == 1 && !rec.recording()) {
                    std::string err;
                    if (!engineOpen) err = "card_not_ready";
                    else if (freeBytes(dirW) < (uint64_t(300) << 20)) err = "no_space";
                    else {
                        const std::string base = safeRecName(c.arg);
                        bool clean; int fmtW, bitsW; { std::lock_guard<std::mutex> lk(stMutex); clean = st.recClean; fmtW = st.recFmt; bitsW = st.recBits; }
                        const bool wav = fmtW == 1;
                        // Maximum: FLAC 24 bits (16 if the card only gives 16 bits, raw sound), WAV 32-bit float.
                        int bits = bitsW ? bitsW : (wav ? 32 : ((eng.fmt.bytes == 2 && !clean) ? 16 : 24));
                        if (!wav && bits == 32) bits = 24;   // FLAC: 24 bits at most here
                        const std::string path = uniqueRecPath(dirW, base, wav ? ".wav" : ".flac");
                        sh.recClean = clean;   // before start(): the audio thread then pushes the right signal
                        if (rec.start(path, eng.cfg.rate, std::min(eng.channels, 2), bits, base, err,
                                      clean ? "Cleaned recording — vinylclean" : "Raw recording (no processing) — vinylclean", wav,
                                      autoNow ? kAutoHoldS : 0.0)) {
                            recName = path.substr(dirW.size() + 1);
                            curDir = dirW;
                            // USB key chosen but missing: recorded on the SD card all the same.
                            std::lock_guard<std::mutex> lk(stMutex); recMsg = usbMissing ? "usb_missing" : "";
                            if (!quiet) std::printf("\nRecording: %s (%u Hz, %d bits)\n", path.c_str(), eng.cfg.rate, bits);
                        }
                    }
                    if (!err.empty()) { std::lock_guard<std::mutex> lk(stMutex); recMsg = "start_fail|" + err; }
                    wantRecs = true;
                    if (rec.recording()) autoRec = autoNow;
                } else if (c.kind == 2) {
                    recStop("saved");
                } else if (c.kind == 3) {
                    std::string full;
                    const bool onKey = c.arg.compare(0, 4, "usb:") == 0;
                    const std::string name = onKey ? c.arg.substr(4) : c.arg, dirD = onKey ? usb.readyDir() : recDir;
                    std::lock_guard<std::mutex> lk(stMutex);
                    if (rec.recording() && name == recName && dirD == curDir) recMsg = "del_current|" + name;
                    else if (dirD.empty() || !validRecFile(dirD, name, &full) || ::unlink(full.c_str()) != 0) recMsg = "del_fail|" + name;
                    else recMsg = "del_ok|" + name;
                    wantRecs = true;
                }
            }
            if (rec.failed()) recStop("stop_error");
            static auto lastSpace = now;
            if (rec.recording() && now - lastSpace > std::chrono::seconds(2)) {
                lastSpace = now;
                if (freeBytes(curDir) < (uint64_t(200) << 20)) recStop("stop_disk");
            }
            if (rec.recording() && (!engineOpen || sh.failed)) recStop("stop_card");
        }
#endif
        // Audio reconfiguration requested by the page (card, rate).
        if (reconfig.exchange(false)) {
#ifdef VC_RECORD
            if (rec.recording()) recStop("stop_reconfig");
#endif
            Settings want;
            { std::lock_guard<std::mutex> lk(stMutex); want = pending; }
            if (engineOpen) { eng.stopThread(); eng.close(); engineOpen = false; }
            if (want.rate != good.rate || want.inDev != good.inDev) {
                side.reset(want.rate);   // same card and rate: the side detector keeps what it knows
                levels.reset(want.rate);
            }
            if (openEngine(want)) {
                good = want;
                std::lock_guard<std::mutex> lk(stMutex);
                st.inDev = want.inDev; st.outDev = want.outDev; st.rate = want.rate; st.periods = want.periods;
                dirty = true;
            } else {
                std::string e;
                { std::lock_guard<std::mutex> lk(stMutex); e = lastError; }
                std::printf("\nNew configuration failed (%s): back to the previous one.\n", e.c_str());
                if (openEngine(good)) { std::lock_guard<std::mutex> lk(stMutex); lastError = e + " — previous configuration restored"; }
            }
            web.broadcast(stateJson());
            wantCards = true;
        }
        // Card error (unplugged…): new attempt every 3 s.
        if (engineOpen && sh.failed) { eng.stopThread(); eng.close(); engineOpen = false; { std::lock_guard<std::mutex> lk(stMutex); lastError = "sound card error"; } }
        if (!engineOpen && now - lastRetry > std::chrono::seconds(3)) {
            lastRetry = now;
            chooseCard();   // unplugged and plugged into another port: other card number
            Settings want; { std::lock_guard<std::mutex> lk(stMutex); want = st; }
            if (openEngine(want)) good = want;
        }
        // Watchdog: no sound processed for 5 s although the card is open (card stuck, as
        // in "the output of the sound card is not running"): closed and opened again.
        // Also when the output stays stopped (not running) for 5 s while the sound flows.
        {
            static unsigned long long lastBlocks = 0;
            static auto lastMove = now, lastOutOk = now;
            const unsigned long long bl = sh.blocks.load(std::memory_order_relaxed);
            if (!engineOpen || bl != lastBlocks) { lastBlocks = bl; lastMove = now; }
            bool outOk = true;
            if (engineOpen && eng.play) {
                const snd_pcm_state_t ps = snd_pcm_state(eng.play);
                outOk = ps == SND_PCM_STATE_RUNNING || ps == SND_PCM_STATE_PREPARED;
            }
            if (!engineOpen || outOk) lastOutOk = now;
            const bool stuck = now - lastMove > std::chrono::seconds(5), outStopped = now - lastOutOk > std::chrono::seconds(5);
            if ((stuck || outStopped) && !reconfig.load()) {
                lastMove = lastOutOk = now;
                ++autoRestarts;
                if (!quiet) std::printf("\nThe sound card is stuck (%s): restarted.\n", stuck ? "no sound" : "output stopped");
                if (engineOpen) {
                    // Stop asked first (the sound thread must not restart the card), then
                    // both directions dropped: it may wait in the input or in the output.
                    eng.stopReq = true;
                    if (eng.cap) snd_pcm_drop(eng.cap);
                    if (eng.play) snd_pcm_drop(eng.play);
                }
                std::lock_guard<std::mutex> lk(stMutex);
                if (!reconfig.load()) pending = st;   // a change asked meanwhile by the page is kept
                reconfig = true;
            }
        }
        // Reopening after start-up (see bootReopens). Never during a recording.
        if (engineOpen && bootReopens < 2) {
            if (bootOpened == std::chrono::steady_clock::time_point{}) bootOpened = now;
            bool busy = false;
#ifdef VC_RECORD
            busy = rec.recording();
#endif
            // During a recording: not cut, done as soon as it is finished.
            if (!busy && now - bootOpened > std::chrono::seconds(bootReopens == 0 ? 10 : 30) && !reconfig.load()) {
                ++bootReopens;
                if (!quiet) std::printf("\nStart-up: sound card opened again.\n");
                std::lock_guard<std::mutex> lk(stMutex);
                if (!reconfig.load()) pending = st;
                reconfig = true;
            }
        }
        // "Check" (Advanced → System): in a thread at the lowest priority.
        if (checkReq.exchange(false) && !checkRunning) {
            CheckInput ci;
            {
                std::lock_guard<std::mutex> lk(stMutex);
                ci.rate = engineOpen ? eng.cfg.rate : st.rate;
                ci.prm.declick.intensity = st.declick; ci.prm.decrackle.intensity = st.decrackle;
                ci.prm.declick.maxClickMs = st.maxClick; ci.prm.declick.protect = ci.prm.decrackle.protect = st.protect;
                ci.prm.declick.multiband = ci.prm.decrackle.multiband = st.multiband;
                ci.prm.declick.stereo = ci.prm.decrackle.stereo = st.stereo;
                ci.inDev = st.inDev; ci.outDev = st.outDev;
            }
            ci.engineOpen = engineOpen;
            ci.outState = (engineOpen && eng.play) ? snd_pcm_state_name(snd_pcm_state(eng.play)) : "";
            ci.format = engineOpen ? eng.fmt.name : "";
            ci.xruns = sh.xruns.load(); ci.restarts = autoRestarts;
            ci.loadAvg = sh.load.load(); ci.loadMax = sh.loadMax.load();
#ifdef VC_RECORD
            ci.recDir = recDir;
            { const std::string uj = usb.json(); const size_t a = uj.find("\"state\":\""); if (a != std::string::npos) ci.usbState = uj.substr(a + 9, uj.find('"', a + 9) - a - 9); }
#endif
            checkRunning = true;
            if (checkTh.joinable()) checkTh.join();
            checkTh = std::thread([&, ci] {
                const std::string r = runChecks(ci);
                std::lock_guard<std::mutex> lk(stMutex);
                checkResult = r; checkDone = true;
            });
        }
        if (checkDone.exchange(false)) {
            checkRunning = false;
            std::string r; { std::lock_guard<std::mutex> lk(stMutex); r = checkResult; }
            if (httpPort > 0) web.broadcast("{\"type\":\"check\",\"items\":" + r + "}");
        }
        // "Update": look for the latest published version (tag) on GitHub, in a thread.
        if (updCheckReq.exchange(false) && !updChecking) {
            updChecking = true;
            if (updTh.joinable()) updTh.join();
            updTh = std::thread([&] {
                std::string out;
                if (FILE* p = ::popen("timeout 30 git ls-remote --tags --refs https://github.com/Daxabeur/vinylclean 2>/dev/null", "r")) {
                    char b[256];
                    while (std::fgets(b, sizeof b, p) && out.size() < 200000) out += b;
                    ::pclose(p);
                }
                std::lock_guard<std::mutex> lk(stMutex);
                updResult = latestTag(out); updChecked = true;
            });
        }
        if (updChecked.exchange(false)) {
            updChecking = false;
            { std::lock_guard<std::mutex> lk(stMutex); latest = updResult; }
            if (httpPort > 0) web.broadcast("{\"type\":\"update\",\"latest\":\"" + latest + "\",\"newer\":" +
                                            (versionNumber(latest) > versionNumber(VC_VERSION) ? "true" : "false") + "}");
        }
        // Start: only towards a newer version, and never during a recording.
        if (updStartReq.exchange(false) && upd.status != "running") {
            const char* refused = nullptr;
#ifdef VC_RECORD
            if (rec.recording()) refused = "rec";
#endif
            if (!refused && versionNumber(latest) <= versionNumber(VC_VERSION)) refused = "none";
            if (!refused) {
                std::string out;
                int rc = -1;
                if (FILE* p = ::popen("sudo -n /usr/local/lib/vinylclean/vc-update start 2>&1", "r")) {
                    char b[256];
                    while (std::fgets(b, sizeof b, p)) out += b;
                    rc = ::pclose(p);
                }
                if (rc != 0) refused = "fail";
                else { updSeen.clear(); upd = updateProgress(updDir); }
                if (!quiet) std::printf("\nUpdate: %s\n", rc == 0 ? "started" : out.c_str());
            }
            if (refused && httpPort > 0) web.broadcast(std::string("{\"type\":\"update\",\"refused\":\"") + refused + "\"}");
        }
        {   // Progress, once a second. Once installed: restart (by systemd), after any recording.
            static auto lastUpd = now - std::chrono::seconds(2);
            if (now - lastUpd >= std::chrono::seconds(1)) {
                lastUpd = now;
                upd = updateProgress(updDir);
                bool busy = false;
#ifdef VC_RECORD
                busy = rec.recording();
#endif
                if (!busy && upd.status != updSeen && upd.status.compare(0, 5, "done ") == 0 && std::getenv("INVOCATION_ID")) {
                    if (!quiet) std::printf("\nUpdate installed: restarting.\n");
                    gRun = false;
                }
            }
        }
        // "Restart the Pi" / "Shut down the Pi": the recording is saved, the settings
        // written, then the helper (sudo) asks the system.
        {
            std::string what; { std::lock_guard<std::mutex> lk(stMutex); what.swap(powerReq); }
            if (!what.empty() && upd.status != "running") {   // never cut an update
#ifdef VC_RECORD
                if (rec.recording()) recStop("stop_quit");
#endif
                std::string js; { std::lock_guard<std::mutex> lk(stMutex); js = settingsToJson(st); }
                if (save) writeSettings(settingsPath, js);
                ::sync();
                const std::string cmd = "sudo -n /usr/local/lib/vinylclean/vc-power " + what + " 2>&1";
                std::string out;
                int rc = -1;
                if (FILE* p = ::popen(cmd.c_str(), "r")) { char b[256]; while (std::fgets(b, sizeof b, p)) out += b; rc = ::pclose(p); }
                if (httpPort > 0) web.broadcast(std::string("{\"type\":\"power\",\"what\":\"") + what + "\",\"ok\":" + (rc == 0 ? "true" : "false") + "}");
                if (!quiet) std::printf("\n%s: %s\n", what.c_str(), rc == 0 ? "asked to the system" : out.c_str());
            }
        }
        // Loudness and dynamic range (computed once per second).
        { SideItem it; while (sh.side.pop(it)) side.add(it); }
#ifdef VC_RECORD
        if (rec.recording()) side.setLabel(recName);
#endif
        if (floorNew.exchange(false)) side.resetFloor();   // other gain / preamp: the floor of the raised arm is learned again
        if (sideNew.exchange(false)) side.startSide();
        // Stylus dropped (seen by the side measurement, which ignores the hum of a raised
        // arm): the anti-distortion position starts again from the edge of the record too.
        if (side.autoSides != seenAutoSides) { seenAutoSides = side.autoSides; sh.adNewSide.fetch_add(1); }
        // Automatic recording: the stylus is dropped → a file starts; the arm is raised → it is saved.
        if (side.drops != seenDrops) {
            seenDrops = side.drops;
            std::lock_guard<std::mutex> lk(stMutex);
            if (st.recAuto) recCmds.push_back({4, st.recBase});
        }
        if (side.lifts != seenLifts) {
            seenLifts = side.lifts;
            std::lock_guard<std::mutex> lk(stMutex);
            recCmds.push_back({5, ""});
        }
        {   // A side has ended: into the history (kept on disk).
            SideMeter::Summary sm;
            if (side.takeFinished(sm)) { sideHist.add(sm); sideHist.save(sidesPath, openHist); wantSides = true; }
            if (sidesClear.exchange(false)) { sideHist.items.clear(); sideHist.save(sidesPath, openHist); wantSides = true; }
            if (wantSides.exchange(false)) web.broadcast(sideHist.json([](const std::string& x) { return jsonEscape(x); }));
        }
        { LevelItem it; while (sh.lv.pop(it)) levels.add(it); }
        if (now - lastLoud >= std::chrono::seconds(1)) {
            lastLoud = now; side.compute(); levels.compute();
            // Sensitivity suited to the record: only in Auto mode (by hand, nothing is measured or suggested).
            std::lock_guard<std::mutex> lk(stMutex);
            int cur = commonSens(st);
            if (st.sensAuto && (cur < 1 || cur > 5)) {   // Auto from 0 or a custom setting: start in the middle
                st.declick = declickIntensityForSens(3); st.decrackle = decrackleIntensityForSens(3); cur = 3;
                pushToShared(st); dirty = true; changed = true;
            }
            if (st.sensAuto) autoSens.update(sh.found.load(), side.seconds, side.armUp, side.sideCount, cur, st.protect);
            else autoSens = AutoSens{};
            const int g = autoSens.suggestion();
            if (st.sensAuto && g > 0 && g != cur) {
                st.declick = declickIntensityForSens(g); st.decrackle = decrackleIntensityForSens(g);
                pushToShared(st); dirty = true; changed = true;
                if (!quiet) std::printf("\nAuto sensitivity: %d (%.1f clicks/s at %d)\n", g, autoSens.rate(), cur);
            }
        }
        if (changed.exchange(false) && httpPort > 0) web.broadcast(stateJson());
        if (wantCards.exchange(false) && httpPort > 0) web.broadcast(cardsJson(eng, engineOpen));
#ifdef VC_RECORD
        {
            static auto lastRecs = now, lastUsb = now;
            // USB key: found / mounted / removed (every 2 s), copies (progress every second).
            if (now - lastUsb >= std::chrono::seconds(2)) {
                lastUsb = now;
                if (usb.poll()) wantRecs = true;
                if (rec.recording() && curDir != recDir && usb.readyDir() != curDir) recStop("stop_error");   // key removed
            }
            if (usb.copyChanged()) wantRecs = true;
            static auto lastCopy = now;
            if (usb.copying() && now - lastCopy >= std::chrono::seconds(1) && httpPort > 0) {
                lastCopy = now;
                web.broadcast("{\"type\":\"usb\",\"usb\":" + usb.json() + "}");
            }
            if (rec.recording() && now - lastRecs > std::chrono::seconds(5)) wantRecs = true;
            if (wantRecs.exchange(false) && httpPort > 0) {
                lastRecs = now;
                const std::string usbDir = usb.readyDir();
                std::string js = "{\"type\":\"recs\",\"free\":" + std::to_string(freeBytes(recDir)) +
                                 ",\"usb\":" + usb.json() + ",\"items\":[";
                bool first = true;
                for (int loc = 0; loc < 2; ++loc) {
                    const std::string& dirL = loc ? usbDir : recDir;
                    if (dirL.empty()) continue;
                    for (const auto& e : listRecordings(dirL)) {
                        char d[32]; std::strftime(d, sizeof d, "%d/%m/%Y %H:%M", std::localtime(&e.mtime));
                        const bool cur = rec.recording() && e.name == recName && dirL == curDir;
                        char b[180];
                        std::snprintf(b, sizeof b, "\"bytes\":%llu,\"sec\":%.1f,\"date\":\"%s\",\"rec\":%s,\"loc\":\"%s\"}",
                                      (unsigned long long)e.bytes, cur ? rec.seconds() : e.seconds, d, cur ? "true" : "false", loc ? "usb" : "sd");
                        js += (first ? "" : ",") + std::string("{\"name\":\"") + jsonEscape(e.name) + "\"," + b;
                        first = false;
                    }
                }
                js += "]}";
                web.broadcast(js);
            }
        }
#endif

        // Saving the settings (at most every 2 s).
        if (save && dirty && now - lastSave > std::chrono::seconds(2)) {
            lastSave = now;
            dirty = false;
            std::string js; { std::lock_guard<std::mutex> lk(stMutex); js = settingsToJson(st); }
            writeSettings(settingsPath, js);
        }

        // Recent clipping (less than 3 s).
        static unsigned lastSat = 0;
        static auto lastSatTime = now - std::chrono::seconds(10);
        if (sh.satCount.load() != lastSat) { lastSat = sh.satCount.load(); lastSatTime = now; }
        const bool satRecent = now - lastSatTime < std::chrono::seconds(3);
        static unsigned lastSatP = 0;
        static auto lastSatPTime = now - std::chrono::seconds(10);
        if (sh.satPhono.load() != lastSatP) { lastSatP = sh.satPhono.load(); lastSatPTime = now; }
        const bool satPhonoRecent = now - lastSatPTime < std::chrono::seconds(3);
        // State to the page (10 times per second).
        auto db = [](float v) { return v > 1e-9f ? 20.f * std::log10(v) : -120.f; };
        if (httpPort > 0 && now - lastBcast >= std::chrono::milliseconds(100)) {
            lastBcast = now;
            float pi[2], po[2];
            for (int c = 0; c < 2; ++c) { pi[c] = sh.peakIn[c].exchange(0.f); po[c] = sh.peakOut[c].exchange(0.f); }
            std::string err; { std::lock_guard<std::mutex> lk(stMutex); err = lastError; }
            std::string recJs = std::string(",\"satPhono\":") + (satPhonoRecent ? "true" : "false") + ",\"recOn\":false";
#ifdef VC_RECORD
            {
                std::string msg; { std::lock_guard<std::mutex> lk(stMutex); msg = recMsg; }
                char rb[256];
                std::snprintf(rb, sizeof rb, ",\"recOn\":%s,\"recSec\":%.1f,\"recLost\":%llu,\"recAvail\":true,\"recName\":\"",
                              rec.recording() ? "true" : "false", rec.seconds(), (unsigned long long)rec.droppedBlocks());
                recJs = std::string(",\"satPhono\":") + (satPhonoRecent ? "true" : "false") + rb + jsonEscape(rec.recording() ? recName : std::string()) + "\",\"recMsg\":\"" + jsonEscape(msg) + "\""
                      + ",\"recIsAuto\":" + (autoRec && rec.recording() ? "true" : "false");
            }
#endif
            char b[1600];
            std::snprintf(b, sizeof b,
                          "{\"type\":\"status\",\"running\":%s,\"inL\":%.1f,\"inR\":%.1f,\"outL\":%.1f,\"outR\":%.1f,"
                          "\"sat\":%s,\"clicks\":%llu,\"crackles\":%llu,\"load\":%.1f,\"loadMax\":%.1f,\"xruns\":%u,"
                          "\"rate\":%u,\"outState\":\"%s\",\"format\":\"%s\",\"latency\":%.0f,\"rt\":%s,\"error\":\"%s\",\"clients\":%d,"
                          "\"sys\":true,\"checkOn\":%s,\"restarts\":%u}",
                          engineOpen ? "true" : "false", db(pi[0]), db(pi[1]), db(po[0]), db(po[1]),
                          satRecent ? "true" : "false", sh.repaired.load(), sh.crackles.load(),
                          (double)sh.load.load(), (double)sh.loadMax.load(), sh.xruns.load(),
                          engineOpen ? eng.cfg.rate : 0u, (engineOpen && eng.play) ? snd_pcm_state_name(snd_pcm_state(eng.play)) : "",
                          engineOpen ? eng.fmt.name : "",
                          engineOpen ? 1000.0 * (eng.dec.latency() + eng.buffer) / eng.cfg.rate : 0.0,
                          sh.rtOk ? "true" : "false", jsonEscape(err).c_str(), web.clients(), checkRunning ? "true" : "false", autoRestarts);
            std::string full = b;
            full.insert(full.size() - 1, recJs);
            {   // version and update
                const bool done = upd.status != updSeen && upd.status.compare(0, 5, "done ") == 0;
                const bool failed = upd.status != updSeen && upd.status == "failed";
                full.insert(full.size() - 1, std::string(",\"version\":\"" VC_VERSION "\",\"upd\":\"") +
                                             (upd.status == "running" ? "running" : done ? "done" : failed ? "failed" : "") +
                                             "\",\"updStep\":" + std::to_string(upd.step) + ",\"updPct\":" + std::to_string(upd.percent));
            }
            {
                char ab[200];
                std::snprintf(ab, sizeof ab, ",\"adR\":%.1f,\"adErr\":%.2f,\"adV\":%.1f,\"adSide\":%.0f,\"adReady\":%s",
                              (double)sh.adRadius.load(), (double)sh.adTrack.load(), (double)sh.adGroove.load(),
                              (double)sh.adSide.load(), sh.adReady.load() ? "true" : "false");
                full.insert(full.size() - 1, ab);
                auto num = [](double v, const char* f) { char t[32]; if (std::isfinite(v)) std::snprintf(t, sizeof t, f, v); else std::snprintf(t, sizeof t, "null"); return std::string(t); };
                full.insert(full.size() - 1, ",\"bal\":" + num(levels.balanceDb, "%.1f") + ",\"corr\":" + num(levels.correlation, "%.2f") +
                                             ",\"noise\":" + num(levels.noiseDb, "%.0f") + ",\"recClean\":" + (sh.recClean ? "true" : "false"));
                // Dynamics of the side (original sound): DR, PLR, integrated loudness, duration.
                full.insert(full.size() - 1, ",\"sideSec\":" + num(side.seconds, "%.0f") + ",\"sideDr\":" + num(side.dr, "%.1f") +
                                             ",\"sidePlr\":" + num(side.plr, "%.1f") + ",\"sideLufs\":" + num(side.lufs, "%.1f") +
                                             ",\"sidePeak\":" + num(side.peakDb, "%.1f") + ",\"sideArm\":" + (side.armUp ? "true" : "false") +
                                             ",\"sideN\":" + std::to_string(side.sideCount));
                // Sensitivity suited to the record (suggestion, or what the Auto mode does).
                const int sg = autoSens.suggestion();
                full.insert(full.size() - 1, ",\"sensSug\":" + (sg > 0 ? std::to_string(sg) : std::string("null")) +
                                             ",\"sensRate\":" + num(autoSens.rate(), "%.2f") + ",\"sensSec\":" + num(autoSens.seconds(), "%.0f"));
                full.insert(full.size() - 1, std::string(",\"driftPpm\":") + ((engineOpen && eng.drift) ? num(eng.driftPpm.load(), "%.1f") : std::string("null")));
            }
            web.broadcast(full);
        }

        // Terminal display.
        if (!quiet && now - lastPrint >= std::chrono::seconds(tty ? 1 : 10)) {
            lastPrint = now;
            if (!rtReported && engineOpen) {
                rtReported = true;
                if (!sh.rtOk) std::printf("Warning: real-time priority refused (check the audio group and limits.d).\n");
            }
            static const char* modes[] = {"Bypass ", "Removed", "Repair "};
            static const char* prots[] = {"none", "normal", "max"};
            Settings s; { std::lock_guard<std::mutex> lk(stMutex); s = st; }
            auto sensTxt = [](int v) { static char b[2][16]; static int k = 0; k ^= 1; if (v < 0) std::snprintf(b[k], 16, "custom"); else std::snprintf(b[k], 16, "%d", v); return b[k]; };
            std::printf("%s[%s] declick %s | decrackle %s | protection %s | clicks %llu | crackles %llu | load %4.1f %% (max %4.1f %%) | xruns %u%s%s%s%s",
                        tty ? "\r" : "", modes[s.mode], sensTxt(declickSensForIntensity(s.declick)), sensTxt(decrackleSensForIntensity(s.decrackle)), prots[s.protect],
                        sh.repaired.load(), sh.crackles.load(), (double)sh.load.load(), (double)sh.loadMax.load(),
                        sh.xruns.load(), satRecent ? " | CLIPPING!" : "",
                        s.adOn ? " | anti-dist." : "",
#ifdef VC_RECORD
                        rec.recording() ? " | ● RECORDING" : "",
#else
                        "",
#endif
                        tty ? "   " : "\n");
            std::fflush(stdout);
        }
    }
    {   // The side being played goes into the history too.
        side.startSide();
        SideMeter::Summary sm;
        if (side.takeFinished(sm)) { sideHist.add(sm); sideHist.save(sidesPath, openHist); }
    }
    gRun = false;
#ifdef VC_RECORD
    if (rec.recording()) { rec.stop(); if (!quiet) std::printf("\nRecording finished and closed cleanly.\n"); }
#endif
    if (checkTh.joinable()) checkTh.join();
    if (updTh.joinable()) updTh.join();
    if (engineOpen) { eng.stopThread(); eng.close(); }
    web.stop();
    if (tty) { tcsetattr(0, TCSANOW, &oldt); std::printf("\n"); }
    if (save) writeSettings(settingsPath, settingsToJson(st));
    std::printf("Done. %llu clicks and %llu crackles repaired, %u xruns.\n", sh.repaired.load(), sh.crackles.load(), sh.xruns.load());
    return 0;
}
