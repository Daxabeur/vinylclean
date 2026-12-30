// vinylclean — sensitivity suited to the record, from the clicks found per second.
//
// Measured on the music of the side (arm down), at the sensitivity in use, then
// brought back to what sensitivity 3 would find (factors measured on a real
// worn record: 0.33 / 0.62 / 1 / 1.36 / 1.97 for 1 to 5), and compared with
// thresholds:
//   under 0.5 click/s → 2 (clean record: a light touch),
//   under 3           → 3,
//   under 20          → 4,
//   otherwise         → 5 (very worn record only: 5 also touches very dense music
//                          a little more, so it is kept for records that need it).
// Next to a threshold (± 25 %), the current setting is kept: no back and forth.
//
// At least 45 s of music are needed. The measurement starts again on a new side,
// when the sensitivity or the protection changes and on a restart.
// Used by the Auto mode only (not fed when the sensitivity is set by hand), which
// applies it by itself (the program does it: no need for the page to be open).
// Original work.
#pragma once

#include <cmath>
#include <cstdint>

namespace vc {

class AutoSens {
public:
    static constexpr double kMinSeconds = 45.0;

    // Once a second or so. clicks: total of the clicks found since the start;
    // sideSec: seconds of music of the side; armUp: no groove at the moment;
    // sideCount: number of sides started; sens: sensitivity in use (−1 custom).
    void update(uint64_t clicks, double sideSec, bool armUp, unsigned sideCount, int sens, int protect = 1) {
        // Clicks counted as the detector of 1.16 did (the thresholds were set with it;
        // measured on real records: 1.7 times more are found since 1.17 at normal protection).
        static const double same[3] = {1.0, 0.6, 0.95};
        const double k = same[protect < 0 ? 0 : protect > 2 ? 2 : protect];
        if (!init_ || sens != sens_ || protect != protect_ || sideCount != side_ || sideSec < lastSec_ || clicks < lastClicks_) {
            sec_ = 0; clicks_ = 0;
        } else {
            const double dt = sideSec - lastSec_;
            if (!armUp && dt > 0 && dt <= 5) { sec_ += dt; clicks_ += k * double(clicks - lastClicks_); }
        }
        init_ = true; sens_ = sens; protect_ = protect; side_ = sideCount; lastSec_ = sideSec; lastClicks_ = clicks;
    }
    // Seconds of music measured so far, clicks per second (NAN before any music).
    double seconds() const { return sec_; }
    double rate() const { return sec_ > 0 ? clicks_ / sec_ : NAN; }
    // Setting suited to the record, or −1 (not enough music yet, sensitivity 0 or custom).
    int suggestion() const {
        if (sec_ < kMinSeconds || sens_ < 1 || sens_ > 5) return -1;
        return suggestFor(rate(), sens_);
    }
    static int suggestFor(double rate, int sens) {
        static const double f[6] = {0, 0.33, 0.62, 1, 1.36, 1.97};
        static const double b[5] = {0, 0, 0.5, 3, 20};   // threshold between k and k + 1
        if (!(rate >= 0) || sens < 1 || sens > 5) return -1;
        const double r3 = rate / f[sens];
        int g = r3 < b[2] ? 2 : r3 < b[3] ? 3 : r3 < b[4] ? 4 : 5;
        if (std::abs(g - sens) == 1) {   // next to a threshold: keep the current setting
            const double t = b[g < sens ? g : sens];
            if (r3 > t * 0.8 && r3 < t * 1.25) g = sens;
        }
        return g;
    }

private:
    bool init_ = false;
    int sens_ = -2;
    int protect_ = 1;
    unsigned side_ = 0;
    double lastSec_ = 0, sec_ = 0, clicks_ = 0;
    uint64_t lastClicks_ = 0;
};

} // namespace vc
