// vinylclean — tests of the FLAC recorder (raw sound).
#include "recorder.h"
#include "usbkey.h"
#include <FLAC/stream_decoder.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <thread>

using namespace vc;

static int gPass = 0, gFail = 0;
static void check(bool ok, const char* what) {
    std::printf("  [%s] %s\n", ok ? " OK " : "FAIL", what);
    (ok ? gPass : gFail)++;
}

// Reads a whole FLAC file (interleaved) for comparison.
struct Dec { std::vector<int32_t> s; unsigned ch = 0, bits = 0, rate = 0; uint64_t total = 0; };
static FLAC__StreamDecoderWriteStatus wcb(const FLAC__StreamDecoder*, const FLAC__Frame* f, const FLAC__int32* const b[], void* u) {
    auto* d = static_cast<Dec*>(u);
    for (unsigned i = 0; i < f->header.blocksize; ++i)
        for (unsigned c = 0; c < f->header.channels; ++c) d->s.push_back(b[c][i]);
    return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
}
static void mcb(const FLAC__StreamDecoder*, const FLAC__StreamMetadata* m, void* u) {
    auto* d = static_cast<Dec*>(u);
    if (m->type == FLAC__METADATA_TYPE_STREAMINFO) {
        d->ch = m->data.stream_info.channels; d->bits = m->data.stream_info.bits_per_sample;
        d->rate = m->data.stream_info.sample_rate; d->total = m->data.stream_info.total_samples;
    }
}
static void ecb(const FLAC__StreamDecoder*, FLAC__StreamDecoderErrorStatus, void*) {}
static bool readFlac(const std::string& p, Dec& d) {
    FLAC__StreamDecoder* dec = FLAC__stream_decoder_new();
    if (FLAC__stream_decoder_init_file(dec, p.c_str(), wcb, mcb, ecb, &d) != FLAC__STREAM_DECODER_INIT_STATUS_OK) { FLAC__stream_decoder_delete(dec); return false; }
    const bool ok = FLAC__stream_decoder_process_until_end_of_stream(dec);
    FLAC__stream_decoder_finish(dec);
    FLAC__stream_decoder_delete(dec);
    return ok;
}

// Simulates the audio thread: blocks of `period` frames, ≈ 20 times faster than real time.
static std::vector<int32_t> feed(Recorder& rec, int nch, int bits, unsigned rate, double sec, unsigned seed, int period = 256, bool fast = false) {
    std::mt19937 g(seed);
    const int full = 1 << (bits - 1);
    std::uniform_int_distribution<int> u(-full, full - 1);
    const size_t F = size_t(sec * rate);
    std::vector<int32_t> ref;
    std::vector<float> pl(size_t(period) * nch);
    std::vector<const float*> ptr(nch);
    for (size_t t = 0; t < F; t += period) {
        const int n = int(std::min<size_t>(period, F - t));
        for (int c = 0; c < nch; ++c) ptr[c] = &pl[size_t(c) * period];
        for (int i = 0; i < n; ++i)
            for (int c = 0; c < nch; ++c) {
                // random value, sometimes a peak at full scale (clipping)
                int v = (i % 997 == 0) ? (c ? -full : full - 1) : u(g) / 3;
                pl[size_t(c) * period + i] = float(v) / float(full);
                ref.push_back(v);
            }
        rec.push(ptr.data(), nch, size_t(n));
        if (!fast) std::this_thread::sleep_for(std::chrono::microseconds(int(1e6 * n / rate / 20)));
    }
    return ref;
}

int main() {
    std::printf("=== vinylclean: recorder tests ===\n");
    char tmpl[] = "/tmp/vcrecXXXXXX";
    const std::string dir = mkdtemp(tmpl);

    std::printf("\n1. Raw sound recorded bit-exact\n");
    for (int bits : {24, 16}) {
        Recorder rec;
        std::string err;
        const std::string p = dir + "/test" + std::to_string(bits) + ".flac";
        const bool st = rec.start(p, 96000, 2, bits, "Test é à ü", err);
        auto ref = feed(rec, 2, bits, 96000, 6.0, 7 + bits);
        rec.stop();
        Dec d;
        const bool rd = st && readFlac(p, d);
        char msg[160];
        std::snprintf(msg, sizeof msg, "%d bits, 96 kHz, 6 s: readable file, %u bits, %u Hz, %llu frames", bits, d.bits, d.rate, (unsigned long long)d.total);
        check(rd && d.bits == unsigned(bits) && d.rate == 96000 && d.ch == 2 && d.total == ref.size() / 2, msg);
        check(rd && d.s == ref, "bit-identical content (peaks at 0 dBFS included)");
        check(rec.droppedBlocks() == 0, "no block lost");
    }

    std::printf("\n1b. Several recordings in a row (same object)\n");
    {
        Recorder rec;
        std::string err;
        bool ok = true;
        for (int k = 0; k < 3; ++k) {
            const std::string p = dir + "/series" + std::to_string(k) + ".flac";
            ok = ok && rec.start(p, 48000, 2, 24, "series", err);
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            ok = ok && !rec.failed();          // must not think it failed at start
            auto ref = feed(rec, 2, 24, 48000, 1.0, 40 + k);
            ok = ok && !rec.failed();
            rec.stop();
            Dec d;
            ok = ok && readFlac(p, d) && d.s == ref;
        }
        check(ok, "3 recordings in a row: each one complete and bit-identical");
    }

    std::printf("\n1c. Automatic recording: the end held in memory, dropped on an automatic stop\n");
    {
        bool okKeep = true, okDrop = true, okWav = true, okSec = true;
        for (int k = 0; k < 2; ++k) {
            Recorder rec;
            std::string err;
            const std::string p = dir + "/hold" + std::to_string(k) + ".flac";
            okKeep = okKeep && rec.start(p, 48000, 2, 24, "hold", err, "test", false, 0.5);
            auto ref = feed(rec, 2, 24, 48000, 2.0, 60 + k, 256, true);
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            okSec = okSec && std::fabs(rec.seconds() - 2.0) < 0.01 && std::fabs(rec.heldSeconds() - 0.5) < 0.01;
            rec.stop(k == 1);
            Dec d;
            if (k == 0) okKeep = okKeep && readFlac(p, d) && d.s == ref;   // normal stop: everything is kept
            else {
                ref.resize(ref.size() - size_t(0.5 * 48000) * 2);
                okDrop = readFlac(p, d) && d.s == ref;                         // automatic stop: the last 0.5 s dropped
            }
        }
        {   // the same in WAV
            Recorder rec;
            std::string err;
            const std::string p = dir + "/hold.wav";
            okWav = rec.start(p, 48000, 2, 16, "hold", err, "test", true, 1.0);
            feed(rec, 2, 16, 48000, 3.0, 70, 256, true);
            rec.stop(true);
            FILE* f = std::fopen(p.c_str(), "rb");
            long sz = 0;
            if (f) { std::fseek(f, 0, SEEK_END); sz = std::ftell(f); std::fclose(f); }
            okWav = okWav && sz > 0 && std::fabs((sz - 200) / (48000.0 * 4) - 2.0) < 0.01;   // ≈ 2 s of data (+ header)
        }
        check(okSec, "duration shown includes what is held in memory");
        check(okKeep, "normal stop: everything written, bit-identical");
        check(okDrop, "automatic stop: the part held back is dropped, the rest bit-identical");
        check(okWav, "the same in WAV (3 s recorded, 1 s held back → 2 s)");
    }

    std::printf("\n2. Disk too slow: the live sound never waits\n");
    {
        Recorder rec(4096);   // tiny reserve
        std::string err;
        const std::string p = dir + "/slow.flac";
        rec.start(p, 48000, 2, 24, "slow", err);
        const auto t0 = std::chrono::steady_clock::now();
        feed(rec, 2, 24, 48000, 20.0, 3, 256, true);   // as fast as possible
        const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        rec.stop();
        Dec d;
        char msg[160];
        std::snprintf(msg, sizeof msg, "push() does not block (20 s pushed in %.2f s); lost blocks counted: %llu", dt, (unsigned long long)rec.droppedBlocks());
        check(dt < 2.0 && rec.droppedBlocks() > 0, msg);
        check(readFlac(p, d) && d.total > 0, "the file stays valid");
    }

    std::printf("\n3. File names\n");
    check(safeRecName("Artist - Album - Side A") == "Artist - Album - Side A", "normal name kept (spaces, dashes)");
    check(safeRecName("AC/DC: Back in Black?") == "AC-DC- Back in Black-", "forbidden characters replaced");
    check(safeRecName("  ../../etc/passwd  ") == "-..-etc-passwd", "cannot leave the folder");
    check(safeRecName("Side B.flac") == "Side B", "extra \".flac\" typed by the user removed");
    check(safeRecName("Side C.WAV") == "Side C", "extra \".wav\" typed by the user removed");
    check(safeRecName("").rfind("Recording ", 0) == 0, "empty name → \"Recording <date> <time>\"");
    check(safeRecName(std::string(300, 'e') + "é").size() <= 150, "too long name shortened");
    {
        std::string longName(149, 'a'); longName += "é";   // é cut in the middle at 150 bytes
        const std::string s = safeRecName(longName);
        check(s == std::string(149, 'a'), "no UTF-8 character cut in two");
    }
    {
        FILE* f = std::fopen((dir + "/Side A.flac").c_str(), "w"); std::fclose(f);
        f = std::fopen((dir + "/Side A (2).flac").c_str(), "w"); std::fclose(f);
        check(uniqueRecPath(dir, "Side A") == dir + "/Side A (3).flac", "name already taken → \"(3)\", never overwritten");
    }
    {   // automatic recording: "<base> A", "<base> B"… the first letter not used yet (FLAC or WAV)
        check(autoRecName(dir, "Album") == "Album A", "automatic name: first side → \"Album A\"");
        FILE* f = std::fopen((dir + "/Album A.flac").c_str(), "w"); std::fclose(f);
        f = std::fopen((dir + "/Album B.wav").c_str(), "w"); std::fclose(f);
        check(autoRecName(dir, "Album") == "Album C", "automatic name: A (FLAC) and B (WAV) taken → \"Album C\"");
        check(autoRecName(dir, "AC/DC: Live") == "AC-DC- Live A", "automatic name: forbidden characters replaced");
        check(autoRecName(dir, "").rfind("Recording ", 0) == 0, "automatic name without a base → date and time");
        check(autoRecName(dir, "Side A") == "Side B", "name typed with its letter, already taken → next letter");
        check(autoRecName(dir, "Album D") == "Album D", "name typed with a free letter → kept");
    }
    check(!validRecFile(dir, "../test24.flac") && !validRecFile(dir, ".cache.flac") && !validRecFile(dir, "a/b.flac") &&
          !validRecFile(dir, "test24.wav") && !validRecFile(dir, "absent.flac") && validRecFile(dir, "test24.flac"),
          "download / delete: only the .flac files of the folder");

    std::printf("\n4. Folder listing\n");
    {
        auto v = listRecordings(dir);
        bool found = false;
        for (auto& e : v) if (e.name == "test24.flac") found = std::fabs(e.seconds - 6.0) < 0.01 && e.bytes > 0;
        check(found, "duration and size read from the file (6.0 s)");
        check(freeBytes(dir) > 0, "free space measured");
    }

    std::printf("\n5. USB key (fake /sys/block, fake helper)\n");
    {
        const std::string root = dir + "/usbtest", sys = root + "/sys", dev = root + "/devices/usb1/1-1/host0/block/sda";
        const std::string mnt = root + "/mnt", mounts = root + "/mounts", helper = root + "/helper.sh";
        auto sh = [](const std::string& c) { if (std::system(c.c_str()) != 0) {} };
        sh("mkdir -p '" + sys + "' '" + dev + "/sda1' '" + mnt + "' && echo 0 > '" + root + "/none'");
        sh("echo 31260672 > '" + dev + "/size' && echo 31258624 > '" + dev + "/sda1/size' && : > '" + mounts + "'");
        // The fake helper "mounts" by writing a line in the fake /proc/mounts, or fails.
        FILE* h = std::fopen(helper.c_str(), "w");
        std::fprintf(h, "#!/bin/sh\nif [ \"$1\" = mount ]; then [ -e '%s/fail' ] && { echo 'mount failed'; exit 7; }; "
                        "echo \"/dev/$2 %s vfat rw 0 0\" > '%s'; echo ok; else : > '%s'; echo ok; fi\n",
                     root.c_str(), mnt.c_str(), mounts.c_str(), mounts.c_str());
        std::fclose(h);
        sh("chmod +x '" + helper + "'");
        UsbKey u;
        u.sysBlock = sys; u.procMounts = mounts;
        u.helper = helper;
        // "sudo -n" is not wanted in the test: a helper path that ignores it.
        sh("printf '#!/bin/sh\\nshift\\nexec \"$@\"\\n' > '" + root + "/sudo' && chmod +x '" + root + "/sudo'");
        const std::string oldPath = std::getenv("PATH") ? std::getenv("PATH") : "";
        setenv("PATH", (root + ":" + oldPath).c_str(), 1);
        auto waitState = [&](const char* st) {
            for (int i = 0; i < 100; ++i) { u.poll(); if (u.json().find(std::string("\"state\":\"") + st + "\"") != std::string::npos) return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(20)); }
            return false;
        };
        check(waitState("none"), "no USB disk: nothing");
        sh("ln -s '" + dev + "' '" + sys + "/sda'");
        check(waitState("ready"), "USB disk plugged in: mounted by the helper, ready");
        check(u.readyDir() == mnt + "/vinylclean", "recordings folder on the key");
        // Copies: two files, one of them already on the key (same size → skipped).
        const std::string src = root + "/sd";
        sh("mkdir -p '" + src + "' && head -c 3000000 /dev/urandom > '" + src + "/Album A.flac' && head -c 1000 /dev/urandom > '" + src + "/Album B.wav'");
        sh("cp '" + src + "/Album B.wav' '" + mnt + "/vinylclean/'");
        u.copy(src, "Album A.flac"); u.copy(src, "Album B.wav"); u.copy(src, "../etc.flac");
        for (int i = 0; i < 200 && u.copying(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        check(std::system(("cmp -s '" + src + "/Album A.flac' '" + mnt + "/vinylclean/Album A.flac'").c_str()) == 0, "file copied identical");
        check(u.json().find("\"copied\":1,\"skipped\":1") != std::string::npos, "one copied, one already on the key");
        sh("head -c 500 /dev/urandom > '" + src + "/Album B.wav'");   // same name, other content
        u.copy(src, "Album B.wav");
        for (int i = 0; i < 200 && u.copying(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        struct stat st2;
        check(::stat((mnt + "/vinylclean/Album B (2).wav").c_str(), &st2) == 0, "same name, other file: \"(2)\", nothing overwritten");
        check(listRecordings(mnt + "/vinylclean").size() == 3, "no temporary file left");
        check(u.eject() && waitState("ejected"), "eject: unmounted, \"you can remove the key\"");
        sh("rm '" + sys + "/sda' && : > '" + mounts + "'");
        check(waitState("none"), "key removed");
        sh("touch '" + root + "/fail' && ln -s '" + dev + "' '" + sys + "/sda'");
        check(waitState("failed") && u.json().find("mount failed") != std::string::npos, "mount refused: error shown");
        sh("rm '" + root + "/fail'"); u.retry();
        check(waitState("ready"), "try again: ready");
        sh("rm '" + sys + "/sda' && echo '/dev/sda1 /media/vinylclean vfat rw 0 0' > '" + mounts + "'");
        bool forgot = false;
        for (int i = 0; i < 100 && !forgot; ++i) { u.poll(); std::this_thread::sleep_for(std::chrono::milliseconds(20));
            std::ifstream f(mounts); std::string l; forgot = !std::getline(f, l); }
        check(forgot && waitState("none"), "key pulled out without Eject: its mount is removed");
        setenv("PATH", oldPath.c_str(), 1);
    }

    std::string cmd = "rm -rf '" + dir + "'";
    if (std::system(cmd.c_str()) != 0) {}
    std::printf("\nResult: %d passed, %d failed\n", gPass, gFail);
    return gFail ? 1 : 0;
}
