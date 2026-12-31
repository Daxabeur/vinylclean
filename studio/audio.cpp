// VinylClean Studio — recordings: decoding to the cache, reading, writing. Original work.
#include "audio.h"
#include "platform.h"

#include "miniaudio.h"
#include <FLAC/metadata.h>
#include <FLAC/stream_encoder.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#ifndef _WIN32
#  include <fcntl.h>
#  include <unistd.h>
#endif

namespace vcs {

// ---- RandomFile ----
bool RandomFile::open(const std::string& path) {
    close();
#ifdef _WIN32
    HANDLE h = CreateFileW(vcd::widen(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    h_ = h == INVALID_HANDLE_VALUE ? nullptr : h;
    return h_ != nullptr;
#else
    fd_ = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    return fd_ >= 0;
#endif
}
void RandomFile::close() {
#ifdef _WIN32
    if (h_) CloseHandle(static_cast<HANDLE>(h_));
    h_ = nullptr;
#else
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
#endif
}
bool RandomFile::readAt(uint64_t pos, void* buf, size_t n) const {
    char* p = static_cast<char*>(buf);
    while (n > 0) {
#ifdef _WIN32
        OVERLAPPED o{};
        o.Offset = DWORD(pos); o.OffsetHigh = DWORD(pos >> 32);
        DWORD k = 0;
        if (!h_ || !ReadFile(static_cast<HANDLE>(h_), p, DWORD(std::min<size_t>(n, 1u << 24)), &k, &o) || k == 0) return false;
#else
        const ssize_t k = fd_ >= 0 ? ::pread(fd_, p, std::min<size_t>(n, size_t(1) << 24), off_t(pos)) : -1;
        if (k <= 0) return false;
#endif
        p += k; n -= size_t(k); pos += uint64_t(k);
    }
    return true;
}

Peak peakOf(const float* x, size_t n, int step) {
    Peak p;
    if (!n) return p;
    p.lo = p.hi = x[0];
    double s = 0;
    for (size_t i = 0; i < n; ++i) { const float v = x[i * size_t(step)]; p.lo = std::min(p.lo, v); p.hi = std::max(p.hi, v); s += double(v) * v; }
    p.ms = float(s / double(n));
    return p;
}

// ---- Source ----
Source::~Source() {
    file_.close();
    if (!cache_.empty()) { std::error_code ec; std::filesystem::remove(vcd::u8(cache_), ec); }
}

// Bits per sample announced by a FLAC file (0: not a FLAC file).
static int flacBits(const std::string& path) {
    FILE* f = vcd::openUtf8(path, "rb");
    if (!f) return 0;
    unsigned char b[4 + 4 + 34];
    int bits = 0;
    // An ID3 tag may come first (some programs add one).
    if (std::fread(b, 1, 10, f) == 10 && !std::memcmp(b, "ID3", 3)) std::fseek(f, 10 + ((b[6] & 127) << 21 | (b[7] & 127) << 14 | (b[8] & 127) << 7 | (b[9] & 127)), SEEK_SET);
    else std::fseek(f, 0, SEEK_SET);
    if (std::fread(b, 1, sizeof b, f) == sizeof b && !std::memcmp(b, "fLaC", 4) && (b[4] & 127) == 0) bits = ((b[8 + 12] & 1) << 4 | b[8 + 13] >> 4) + 1;
    std::fclose(f);
    return bits;
}

// WAV file that ends before the size written in its header (copy interrupted…).
static bool wavCut(const std::string& path) {
    FILE* f = vcd::openUtf8(path, "rb");
    if (!f) return false;
    std::error_code ec;
    const uint64_t size = std::filesystem::file_size(vcd::u8(path), ec);
    unsigned char b[12];
    bool cut = false;
    if (!ec && std::fread(b, 1, 12, f) == 12 && !std::memcmp(b, "RIFF", 4) && !std::memcmp(b + 8, "WAVE", 4)) {
        uint64_t at = 12;
        for (int i = 0; i < 64 && std::fread(b, 1, 8, f) == 8; ++i) {
            const uint32_t n = uint32_t(b[4]) | uint32_t(b[5]) << 8 | uint32_t(b[6]) << 16 | uint32_t(b[7]) << 24;
            at += 8;
            if (!std::memcmp(b, "data", 4)) { cut = n != 0 && n < 0xFFFFFF00u && at + n > size; break; }   // (0 or the maximum: size not known when it was written)
            at += uint64_t(n) + (n & 1);
            if (at >= size || at > 0x7FFFFFFF || std::fseek(f, long(at), SEEK_SET) != 0) break;
        }
    }
    std::fclose(f);
    return cut;
}

static ma_result openDecoder(const std::string& path, const ma_decoder_config& cfg, ma_decoder& dec) {
#ifdef _WIN32
    return ma_decoder_init_file_w(vcd::widen(path).c_str(), &cfg, &dec);
#else
    return ma_decoder_init_file(path.c_str(), &cfg, &dec);
#endif
}

std::shared_ptr<Source> Source::open(const std::string& path, const std::string& cacheDir,
                                     const std::function<bool(double)>& progress, std::string& err) {
    ma_decoder dec;
    ma_decoder_config nc = ma_decoder_config_init(ma_format_unknown, 0, 0);
    if (openDecoder(path, nc, dec) != MA_SUCCESS) { err = "unreadable"; return nullptr; }
    const ma_format nat = dec.outputFormat;
    ma_decoder_uninit(&dec);
    ma_decoder_config dc = ma_decoder_config_init(ma_format_f32, 0, 0);
    if (openDecoder(path, dc, dec) != MA_SUCCESS) { err = "unreadable"; return nullptr; }
    struct Uninit { ma_decoder* d; ~Uninit() { ma_decoder_uninit(d); } } un{&dec};

    auto s = std::make_shared<Source>();
    s->path = path;
    s->rate = dec.outputSampleRate;
    s->ch = int(dec.outputChannels);
    if (s->ch < 1 || s->ch > 2 || s->rate < 8000 || s->rate > 384000) { err = "unsupported"; return nullptr; }
    const int fb = flacBits(path);
    s->bits = fb ? (fb <= 16 ? 16 : fb <= 24 ? 24 : 32) : (nat == ma_format_s16 || nat == ma_format_u8) ? 16 : nat == ma_format_s24 ? 24 : 32;
    s->bytes_ = s->bits / 8;
    ma_uint64 total = 0;
    ma_decoder_get_length_in_pcm_frames(&dec, &total);
    if (total && vcd::freeBytes(cacheDir) < total * uint64_t(s->ch * s->bytes_) + (uint64_t(200) << 20)) { err = "no_space"; return nullptr; }

    static std::atomic<unsigned> serial{0};
    s->cache_ = cacheDir + "/" + std::to_string(++serial) + ".pcm";
    FILE* out = vcd::openUtf8(s->cache_, "wb");
    if (!out) { s->cache_.clear(); err = "no_space"; return nullptr; }

    const size_t C = size_t(s->ch), B = kPeakBlock * 64;
    std::vector<float> x(B * C), rest;
    std::vector<uint8_t> raw(B * C * size_t(s->bytes_));
    // 10 ms levels above 60 Hz (rumble does not count as music).
    const double k = std::tan(3.14159265358979 * 60.0 / s->rate), a0 = 1 + std::sqrt(2.0) * k + k * k;
    const double b0 = 1 / a0, a1 = 2 * (k * k - 1) / a0, a2 = (1 - std::sqrt(2.0) * k + k * k) / a0;
    double z1 = 0, z2 = 0, acc = 0;
    uint64_t hash = 1469598103934665603ull;
    size_t inEnv = 0;
    const size_t envLen = s->rate / 100;
    bool ok = true, cancelled = false;
    for (;;) {
        // Always whole blocks, except at the end.
        size_t have = 0;
        while (have < B) {
            ma_uint64 got = 0;
            ma_decoder_read_pcm_frames(&dec, x.data() + have * C, B - have, &got);
            if (!got) break;
            have += size_t(got);
        }
        if (!have) break;
        for (size_t i = 0; i < have * C; ++i) if (!(std::fabs(x[i]) < 1e6f)) x[i] = 0.f;   // broken float files (NaN, infinite)
        uint8_t* r = raw.data();
        if (s->bytes_ == 4) std::memcpy(r, x.data(), have * C * 4);
        else for (size_t i = 0; i < have * C; ++i, r += s->bytes_) {
            const int32_t v = int32_t(std::lrintf(x[i] * (s->bytes_ == 2 ? 32768.f : 8388608.f)));
            r[0] = uint8_t(v); r[1] = uint8_t(v >> 8);
            if (s->bytes_ == 3) r[2] = uint8_t(v >> 16);
        }
        for (size_t i = 0, e = have * C * size_t(s->bytes_); i < e; i += 8) {   // FNV-1a, 8 bytes at a time
            uint64_t v = 0; std::memcpy(&v, raw.data() + i, std::min<size_t>(8, e - i));
            hash = (hash ^ v) * 1099511628211ull; hash ^= hash >> 32;
        }
        ok = std::fwrite(raw.data(), size_t(s->bytes_) * C, have, out) == have;
        if (!ok) break;
        for (size_t i = 0; i < have; i += kPeakBlock)
            for (size_t c = 0; c < C; ++c) {
                const Peak p = peakOf(&x[i * C + c], std::min<size_t>(kPeakBlock, have - i), s->ch);
                s->peaks.p[c].push_back(p);
                s->peak = std::max(s->peak, std::max(p.hi, -p.lo));
            }
        for (size_t i = 0; i < have; ++i) {
            const double v = C == 2 ? 0.5 * (double(x[2 * i]) + x[2 * i + 1]) : double(x[i]);
            const double y = b0 * v + z1;
            z1 = -2 * b0 * v - a1 * y + z2; z2 = b0 * v - a2 * y;
            acc += y * y;
            if (++inEnv == envLen) { s->env.push_back(float(acc / double(envLen))); acc = 0; inEnv = 0; }
        }
        s->frames += int64_t(have);
        if (progress && !progress(total ? std::min(1.0, double(s->frames) / double(total)) : 0.5)) { cancelled = true; break; }
        if (have < B) break;
    }
    ok = std::fclose(out) == 0 && ok;
    if (cancelled) { err = "cancelled"; return nullptr; }
    if (!ok) { err = "no_space"; return nullptr; }
    if (s->frames < int64_t(s->rate / 10)) { err = "empty"; return nullptr; }
    char hx[20]; std::snprintf(hx, sizeof hx, "%016llx", (unsigned long long)hash); s->hash = hx;
    s->damaged = (total && uint64_t(s->frames) < total) || wavCut(path);
    if (!s->file_.open(s->cache_)) { err = "no_space"; return nullptr; }
    return s;
}

void Source::read(int64_t pos, int64_t n, float* out) const {
    const size_t C = size_t(ch);
    if (pos < 0) { const int64_t z = std::min(n, -pos); std::fill(out, out + size_t(z) * C, 0.f); out += size_t(z) * C; pos += z; n -= z; }
    const int64_t in = std::max<int64_t>(0, std::min(n, frames - pos));
    if (in > 0) {
        const size_t N = size_t(in) * C;
        if (bytes_ == 4) {
            if (!file_.readAt(uint64_t(pos) * C * 4, out, N * 4)) std::fill(out, out + N, 0.f);
        } else {
            thread_local std::vector<uint8_t> raw;
            raw.resize(N * size_t(bytes_));
            if (!file_.readAt(uint64_t(pos) * C * uint64_t(bytes_), raw.data(), raw.size())) std::fill(raw.begin(), raw.end(), 0);
            const uint8_t* r = raw.data();
            if (bytes_ == 2) for (size_t i = 0; i < N; ++i, r += 2) out[i] = float(int16_t(r[0] | r[1] << 8)) * (1.f / 32768.f);
            else for (size_t i = 0; i < N; ++i, r += 3) out[i] = float(int32_t(uint32_t(r[0]) << 8 | uint32_t(r[1]) << 16 | uint32_t(r[2]) << 24) >> 8) * (1.f / 8388608.f);
        }
    }
    if (in < n) std::fill(out + size_t(std::max<int64_t>(in, 0)) * C, out + size_t(n) * C, 0.f);
}

// ---- Writers ----
namespace {

// Rounds to `bits`; with dither: triangular noise of ±1 step (reduction to 16 bits).
struct Quantizer {
    double scale; int32_t max; bool dither; uint32_t rng = 0x1234567;
    double rnd() { rng = rng * 1664525u + 1013904223u; return double(rng) / 4294967296.0; }
    int32_t operator()(float x) {
        double d = double(x) * scale;
        // A value already on the scale (sample of a 16-bit original left as it is) stays exact.
        if (dither && d != std::nearbyint(d)) d += rnd() - rnd();
        d = std::nearbyint(d);
        return int32_t(std::min(std::max(d, -double(max) - 1), double(max)));
    }
};

class WavOut : public Writer {
public:
    WavOut(FILE* f, unsigned rate, int ch, int bits, bool dither) : f_(f), rate_(rate), ch_(ch), bits_(bits), q_{std::ldexp(1.0, bits - 1), int32_t((int64_t(1) << (bits - 1)) - 1), dither} { header(); }
    ~WavOut() override { if (f_) std::fclose(f_); }
    bool write(const float* x, size_t n) override {
        n *= size_t(ch_);
        const size_t b = size_t(bits_ / 8);
        buf_.resize(n * b);
        if (bits_ == 32) std::memcpy(buf_.data(), x, n * 4);
        else for (size_t i = 0; i < n; ++i) { const int32_t v = q_(x[i]); for (size_t k = 0; k < b; ++k) buf_[i * b + k] = uint8_t(v >> (8 * k)); }
        data_ += buf_.size();
        return std::fwrite(buf_.data(), 1, buf_.size(), f_) == buf_.size();
    }
    bool close() override {
        if (!f_) return false;
        std::fseek(f_, 0, SEEK_SET);
        header();
        const bool ok = !std::ferror(f_);
        const bool c = std::fclose(f_) == 0;
        f_ = nullptr;
        return ok && c;
    }
private:
    void header() {
        std::vector<uint8_t> h;
        auto tx = [&](const char* s) { h.insert(h.end(), s, s + 4); };
        auto w = [&](uint32_t v, int n) { for (int i = 0; i < n; ++i) h.push_back(uint8_t(v >> (8 * i))); };
        tx("RIFF"); w(uint32_t(36 + data_), 4); tx("WAVE");
        tx("fmt "); w(16, 4); w(bits_ == 32 ? 3 : 1, 2); w(uint32_t(ch_), 2); w(rate_, 4); w(rate_ * uint32_t(ch_ * bits_ / 8), 4); w(uint32_t(ch_ * bits_ / 8), 2); w(uint32_t(bits_), 2);
        tx("data"); w(uint32_t(data_), 4);
        std::fwrite(h.data(), 1, h.size(), f_);
    }
    FILE* f_; unsigned rate_; int ch_, bits_; uint64_t data_ = 0; Quantizer q_; std::vector<uint8_t> buf_;
};

class FlacOut : public Writer {
public:
    ~FlacOut() override { if (enc_) { FLAC__stream_encoder_finish(enc_); FLAC__stream_encoder_delete(enc_); } free(); }
    bool open(const std::string& path, unsigned rate, int ch, int bits, uint64_t total, bool dither, const Tags* t) {
        ch_ = ch;
        q_ = Quantizer{std::ldexp(1.0, bits - 1), int32_t((int64_t(1) << (bits - 1)) - 1), dither};
        enc_ = FLAC__stream_encoder_new();
        if (!enc_) return false;
        FLAC__stream_encoder_set_channels(enc_, unsigned(ch));
        FLAC__stream_encoder_set_bits_per_sample(enc_, unsigned(bits));
        FLAC__stream_encoder_set_sample_rate(enc_, rate);
        FLAC__stream_encoder_set_compression_level(enc_, 5);
        FLAC__stream_encoder_set_total_samples_estimate(enc_, total);
        if (auto* sk = FLAC__metadata_object_new(FLAC__METADATA_TYPE_SEEKTABLE)) {   // jumps are instant, even in a long side
            if (total && FLAC__metadata_object_seektable_template_append_spaced_points_by_samples(sk, rate * 10, total)) { FLAC__metadata_object_seektable_template_sort(sk, true); meta_.push_back(sk); }
            else FLAC__metadata_object_delete(sk);
        }
        if (t && !t->kv.empty()) {
            auto* vc = FLAC__metadata_object_new(FLAC__METADATA_TYPE_VORBIS_COMMENT);
            for (auto& p : t->kv) {
                if (p.second.empty()) continue;
                FLAC__StreamMetadata_VorbisComment_Entry e;
                if (FLAC__metadata_object_vorbiscomment_entry_from_name_value_pair(&e, p.first.c_str(), p.second.c_str())) FLAC__metadata_object_vorbiscomment_append_comment(vc, e, false);
            }
            meta_.push_back(vc);
        }
        if (t && !t->cover.empty() && t->cover.size() < (1u << 24) - 1024) {
            auto* pic = FLAC__metadata_object_new(FLAC__METADATA_TYPE_PICTURE);
            pic->data.picture.type = FLAC__STREAM_METADATA_PICTURE_TYPE_FRONT_COVER;
            FLAC__metadata_object_picture_set_mime_type(pic, const_cast<char*>(t->coverMime.c_str()), true);
            FLAC__metadata_object_picture_set_data(pic, reinterpret_cast<FLAC__byte*>(const_cast<char*>(t->cover.data())), FLAC__uint32(t->cover.size()), true);
            pic->data.picture.width = unsigned(t->coverW); pic->data.picture.height = unsigned(t->coverH); pic->data.picture.depth = 24;
            meta_.push_back(pic);
        }
        if (!meta_.empty()) FLAC__stream_encoder_set_metadata(enc_, meta_.data(), unsigned(meta_.size()));
        FILE* f = vcd::openUtf8(path, "w+b");
        if (!f) return false;
        if (FLAC__stream_encoder_init_FILE(enc_, f, nullptr, nullptr) != FLAC__STREAM_ENCODER_INIT_STATUS_OK) { std::fclose(f); return false; }
        return true;
    }
    bool write(const float* x, size_t n) override {
        buf_.resize(n * size_t(ch_));
        for (size_t i = 0; i < buf_.size(); ++i) buf_[i] = q_(x[i]);
        return FLAC__stream_encoder_process_interleaved(enc_, buf_.data(), unsigned(n));
    }
    bool close() override {
        if (!enc_) return false;
        const bool ok = FLAC__stream_encoder_finish(enc_);   // closes the file too
        FLAC__stream_encoder_delete(enc_);
        enc_ = nullptr;
        free();
        return ok;
    }
private:
    void free() { for (auto* m : meta_) FLAC__metadata_object_delete(m); meta_.clear(); }
    FLAC__StreamEncoder* enc_ = nullptr;
    std::vector<FLAC__StreamMetadata*> meta_;
    int ch_ = 2;
    Quantizer q_{8388608.0, 8388607, false};
    std::vector<int32_t> buf_;
};

} // namespace

std::unique_ptr<Writer> Writer::create(const std::string& path, const std::string& fmt, unsigned rate, int ch, int bits,
                                       uint64_t total, bool dither, const Tags* tags, std::string& err) {
    if (fmt == "flac") {
        auto w = std::make_unique<FlacOut>();
        if (!w->open(path, rate, ch, bits == 16 ? 16 : 24, total, dither && bits == 16, tags)) { err = "cannot_write"; return nullptr; }
        return w;
    }
    if (total * uint64_t(ch * bits / 8) > 0xFFFFFFFFull - 100) { err = "wav_too_big"; return nullptr; }
    FILE* f = vcd::openUtf8(path, "wb");
    if (!f) { err = "cannot_write"; return nullptr; }
    return std::make_unique<WavOut>(f, rate, ch, bits, dither && bits == 16);
}

} // namespace vcs
