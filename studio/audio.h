// VinylClean Studio — a recording opened for work. It is decoded once into a
// file of the cache folder (never kept in memory: a 25-minute side at 96 kHz is
// close to 1 GB) and read from there at any position. The original file is only
// read, never written. Original work.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace vcs {

// File read at any position by several threads at once.
class RandomFile {
public:
    ~RandomFile() { close(); }
    bool open(const std::string& path);
    void close();
    bool readAt(uint64_t pos, void* buf, size_t n) const;
private:
#ifdef _WIN32
    void* h_ = nullptr;
#else
    int fd_ = -1;
#endif
};

// Minimum, maximum and mean square of every block of kPeakBlock frames.
constexpr int kPeakBlock = 256;
struct Peak { float lo = 0, hi = 0, ms = 0; };
struct Peaks {
    std::vector<Peak> p[2];
    void resize(size_t blocks) { p[0].resize(blocks); p[1].resize(blocks); }
};
Peak peakOf(const float* x, size_t n, int step);

class Source {
public:
    ~Source();
    // Decodes `path` (WAV or FLAC). nullptr + err in case of failure or if progress returns false.
    static std::shared_ptr<Source> open(const std::string& path, const std::string& cacheDir,
                                        const std::function<bool(double)>& progress, std::string& err);
    // n interleaved frames from `pos`; silence outside the recording.
    void read(int64_t pos, int64_t n, float* out) const;

    std::string path;
    unsigned rate = 0;
    int ch = 0, bits = 0;      // bits: 16, 24 or 32 (float)
    int64_t frames = 0;
    bool damaged = false;      // the file stops before its announced end
    std::string hash;          // of the decoded sound: tells if the file was changed since
    float peak = 0;            // highest sample
    Peaks peaks;
    std::vector<float> env;    // mean square of each 10 ms (mono, above 60 Hz)

private:
    RandomFile file_;
    std::string cache_;
    int bytes_ = 3;            // per sample in the cache
};

// WAV and FLAC writers (tags and cover for FLAC).
struct Tags {
    std::vector<std::pair<std::string, std::string>> kv;   // Vorbis comments, in order
    std::string cover, coverMime;                          // bytes of the picture (may be empty)
    int coverW = 0, coverH = 0;
};
class Writer {
public:
    virtual ~Writer() = default;
    virtual bool write(const float* x, size_t frames) = 0;   // interleaved
    virtual bool close() = 0;
    // fmt "flac" (bits 16 or 24) or "wav" (16, 24 or 32 = float). dither: for 16 bits.
    static std::unique_ptr<Writer> create(const std::string& path, const std::string& fmt, unsigned rate, int ch, int bits,
                                          uint64_t totalFrames, bool dither, const Tags* tags, std::string& err);
};

} // namespace vcs
