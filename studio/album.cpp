// VinylClean Studio — album. Original work.
#include "album.h"
#include "platform.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>

namespace vcs {

static constexpr double kPiA = 3.14159265358979323846;

// ---- Loudness ----
Loudness::Loudness(unsigned rate, int ch) : ch_(ch), len_(rate / 10) {
    const double fs = rate;
    {   // K weighting (coefficients of the standard, for any sample rate)
        const double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196, K = std::tan(kPiA * f0 / fs), Vh = std::pow(10.0, G / 20), Vb = std::pow(Vh, 0.4996667741545416), a0 = 1 + K / Q + K * K;
        f_[0] = {(Vh + Vb * K / Q + K * K) / a0, 2 * (K * K - Vh) / a0, (Vh - Vb * K / Q + K * K) / a0, 2 * (K * K - 1) / a0, (1 - K / Q + K * K) / a0};
    }
    {
        const double f0 = 38.13547087602444, Q = 0.5003270373238773, K = std::tan(kPiA * f0 / fs), a0 = 1 + K / Q + K * K;
        f_[1] = {1, -2, 1, 2 * (K * K - 1) / a0, (1 - K / Q + K * K) / a0};
    }
    // 4× oversampling: windowed sinc, 12 samples on each side.
    fir_.resize(3 * 24);
    for (int p = 0; p < 3; ++p) {
        double s = 0;
        for (int i = 0; i < 24; ++i) { const double t = i - 11 - (p + 1) / 4.0, w = 0.5 + 0.5 * std::cos(kPiA * t / 12.5); fir_[size_t(p * 24 + i)] = (std::fabs(t) < 1e-9 ? 1 : std::sin(kPiA * t) / (kPiA * t)) * w; s += fir_[size_t(p * 24 + i)]; }
        for (int i = 0; i < 24; ++i) fir_[size_t(p * 24 + i)] /= s;
    }
    hist_.assign(23 * size_t(ch), 0.f);
}

void Loudness::add(const float* x, size_t n) {
    const size_t C = size_t(ch_);
    for (size_t i = 0; i < n; ++i) {
        double e = 0;
        for (size_t c = 0; c < C; ++c) {
            double y = x[i * C + c];
            for (int b = 0; b < 2; ++b) { auto& z = z_[c][b]; const auto& q = f_[b]; const double u = q.b0 * y + z[0]; z[0] = q.b1 * y - q.a1 * u + z[1]; z[1] = q.b2 * y - q.a2 * u; y = u; }
            e += y * y;
        }
        acc_ += C == 1 ? 2 * e : e;   // mono = the same sound on both sides
        if (++n_ == len_) { blocks_.push_back(acc_ / double(len_)); acc_ = 0; n_ = 0; }
    }
    // True peak: between the samples too, computed only where it can matter.
    std::vector<float> h(hist_);
    h.insert(h.end(), x, x + n * C);
    const size_t N = h.size() / C;
    for (size_t c = 0; c < C; ++c) {
        for (size_t i = 23; i < N; ++i) peak_ = std::max(peak_, double(std::fabs(h[i * C + c])));
        for (size_t i = 0; i + 24 <= N; ++i) {
            if (std::max(std::fabs(h[(i + 11) * C + c]), std::fabs(h[(i + 12) * C + c])) < 0.6 * peak_) continue;
            for (int p = 0; p < 3; ++p) { double s = 0; for (size_t k = 0; k < 24; ++k) s += fir_[size_t(p) * 24 + k] * h[(i + k) * C + c]; peak_ = std::max(peak_, std::fabs(s)); }
        }
    }
    hist_.assign(h.end() - std::ptrdiff_t(23 * C), h.end());
}

double Loudness::integrated(const std::vector<const std::vector<double>*>& parts) {
    std::vector<double> g;   // 400 ms blocks every 100 ms
    for (auto* b : parts) for (size_t i = 0; i + 4 <= b->size(); ++i) g.push_back(((*b)[i] + (*b)[i + 1] + (*b)[i + 2] + (*b)[i + 3]) / 4);
    const auto lufs = [](double e) { return e > 1e-20 ? -0.691 + 10 * std::log10(e) : -120.0; };
    double gate = -70, r = -120;
    for (int pass = 0; pass < 2; ++pass) {
        double s = 0; size_t n = 0;
        for (double e : g) if (lufs(e) > gate) { s += e; ++n; }
        if (!n) return -120;
        r = lufs(s / double(n));
        gate = r - 10;
    }
    return r;
}

// ---- Names and .cue ----
std::string rippedOn(const std::string& iso) {
    static const char* m[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};
    int y = 0, mo = 0, d = 0;
    if (std::sscanf(iso.c_str(), "%d-%d-%d", &y, &mo, &d) != 3 || mo < 1 || mo > 12 || d < 1 || d > 31) return iso;
    char b[64];
    std::snprintf(b, sizeof b, "%02d %s %04d", d, m[mo - 1], y);
    return b;
}
std::string cueTime(int64_t frames, unsigned rate) {
    const int64_t f = std::max<int64_t>(0, frames) * 75 / int64_t(rate);
    char b[48];
    std::snprintf(b, sizeof b, "%02lld:%02d:%02d", (long long)(f / 75 / 60), int(f / 75 % 60), int(f % 75));
    return b;
}
// At most n bytes, without cutting a letter in two.
static std::string shorten(std::string r, size_t n) {
    if (r.size() <= n) return r;
    while (n > 0 && (static_cast<unsigned char>(r[n]) & 0xC0) == 0x80) --n;
    r.resize(n);
    while (!r.empty() && (r.back() == ' ' || r.back() == '.' || r.back() == '-')) r.pop_back();
    return r;
}
std::string safeName(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            if (std::isalnum(c) || c == ' ' || c == '.' || c == '_' || c == '-') o += char(c);
            else if (c == '/' || c == '\\' || c == '|') o += '-';
            ++i;
            continue;
        }
        const size_t n = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC2 ? 2 : 1;
        // Curly quotes, long dashes, symbols (U+2000–U+2BFF, U+0080–U+00BF, U+FE00–): left out; letters stay.
        bool keep = n > 1 && i + n <= s.size();
        if (keep) {
            unsigned cp = c & (n == 2 ? 0x1F : n == 3 ? 0x0F : 0x07);
            for (size_t k = 1; k < n; ++k) cp = cp << 6 | (static_cast<unsigned char>(s[i + k]) & 0x3F);
            if (cp == 0x2010 || cp == 0x2011 || cp == 0x2013 || cp == 0x2014) { o += '-'; keep = false; }
            else if ((cp >= 0x80 && cp < 0xC0) || cp == 0xD7 || cp == 0xF7 || (cp >= 0x2000 && cp < 0x2C00) || (cp >= 0x3000 && cp < 0x3005) || (cp >= 0x3008 && cp < 0x3021) ||
                     (cp >= 0xFF00 && cp < 0xFF10) || (cp >= 0xFF1A && cp < 0xFF21) || (cp >= 0xFF3B && cp < 0xFF41) || (cp >= 0xFF5B && cp < 0xFF66) || (cp >= 0xE000 && cp < 0xF900) || (cp >= 0xFE00 && cp < 0xFE70) || cp >= 0x1F000) keep = false;
        }
        if (keep) o.append(s, i, n);
        i += n;
    }
    std::string r;   // one space at a time, none at the ends, no final point (Windows)
    for (char c : o) if (c != ' ' || (!r.empty() && r.back() != ' ')) r += c;
    while (!r.empty() && (r.back() == ' ' || r.back() == '.')) r.pop_back();
    while (!r.empty() && (r.front() == ' ' || r.front() == '.')) r.erase(0, 1);
    r = shorten(r, 150);
    // Names refused by Windows.
    std::string u = r.substr(0, r.find('.'));
    for (auto& c : u) c = char(std::toupper(static_cast<unsigned char>(c)));
    if (u == "CON" || u == "PRN" || u == "AUX" || u == "NUL" || (u.size() == 4 && (u.compare(0, 3, "COM") == 0 || u.compare(0, 3, "LPT") == 0) && std::isdigit(static_cast<unsigned char>(u[3])))) r += "_";
    return r;
}
// One line, without the character that ends a text in a .cue.
static std::string line(const std::string& s) {
    std::string o;
    for (char c : s) o += c == '"' ? '\'' : (static_cast<unsigned char>(c) < 0x20) ? ' ' : c;
    while (!o.empty() && o.back() == ' ') o.pop_back();
    return o;
}
static std::string gainText(double db) { char b[32]; std::snprintf(b, sizeof b, "%.2f dB", db); return b; }
static std::string peakText(double p) { char b[32]; std::snprintf(b, sizeof b, "%.6f", p); return b; }

std::string cueSheet(const std::vector<std::string>& rem, const std::string& artist, const std::string& title, const std::vector<AlbumFile>& files) {
    std::string o = "\xEF\xBB\xBF";
    const std::string nl = "\r\n";
    for (auto& r : rem) o += "REM " + r + nl;
    o += "PERFORMER \"" + line(artist) + "\"" + nl + "TITLE \"" + line(title) + "\"" + nl;
    for (auto& f : files) {
        o += "FILE \"" + line(f.name) + "\" " + f.type + nl;
        for (auto& t : f.tracks) {
            char n[16];
            std::snprintf(n, sizeof n, "%02d", t.number);
            o += std::string("  TRACK ") + n + " AUDIO" + nl;
            o += "    TITLE \"" + line(t.title) + "\"" + nl;
            o += "    PERFORMER \"" + line(t.artist.empty() ? artist : t.artist) + "\"" + nl;
            if (t.hasGain) o += "    REM REPLAYGAIN_TRACK_GAIN " + gainText(t.gain) + nl + "    REM REPLAYGAIN_TRACK_PEAK " + peakText(t.peak) + nl;
            o += "    INDEX 01 " + cueTime(t.at, f.rate) + nl;
        }
    }
    return o;
}

std::vector<std::string> remLines(const Json& al) {
    std::vector<std::string> r;
    const Json& e = al["equip"];
    auto add = [&](const char* k, const std::string& v) { const std::string t = line(v); if (!t.empty()) r.push_back(std::string(k) + ": " + t); };
    add("TURNTABLE", e["turntable"].str());
    add("PHONO_STAGE", e["phono"].str());
    add("CARTRIDGE", e["cartridge"].str());
    add("INTERFACE", e["interface"].str());
    add("POST_PROCESSING", al["processing"].str());
    if (!al["ripday"].str().empty()) r.push_back("RIP DAY : " + line(rippedOn(al["ripday"].str())));
    const std::string notes = al["notes"].str();   // one line of the notes = one line of the .cue
    for (size_t i = 0; i < notes.size();) {
        size_t n = notes.find('\n', i); if (n == std::string::npos) n = notes.size();
        const std::string t = line(notes.substr(i, n - i));
        if (!t.empty()) r.push_back("NOTES: " + t);
        i = n + 1;
    }
    return r;
}

static int64_t kept(const FaceState& st) { return st.trimB - st.trimA; }

// Marks that make a track, in order: not those after the end, and only the last of those
// before the start (it is the first track). left: some were left out.
static std::vector<std::pair<int64_t, const Json*>> liveMarks(const Json& fd, const FaceState& st, bool* left = nullptr) {
    std::vector<std::pair<int64_t, const Json*>> m;
    for (size_t k = 0; k < fd["marks"].size(); ++k) m.emplace_back(fd["marks"][k]["t"].i64(), &fd["marks"][k]);
    std::stable_sort(m.begin(), m.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    const size_t all = m.size();
    while (m.size() > 1 && m[1].first <= st.trimA) m.erase(m.begin());
    while (!m.empty() && m.back().first >= st.trimB) m.pop_back();
    if (left) *left = m.size() != all;
    return m;
}

AlbumPlan planAlbum(const Json& doc, const std::vector<FaceRef>& faces, const GainPlan* g) {
    AlbumPlan p;
    const Json& al = doc["album"]; const Json& out = doc["out"];
    const std::string artist = al["artist"].str(), title = al["title"].str();
    std::string base = safeName(artist);
    const std::string t = safeName(title);
    if (!t.empty()) base += (base.empty() ? "" : " - ") + t;
    if (base.empty()) base = safeName(doc["name"].str());
    if (base.empty()) base = "Album";
    base = shorten(base, 180);   // (the disk allows 255 with the ending)
    if (artist.empty() || title.empty()) p.warnings.push_back("no_title");
    p.folder = base;
    p.cueName = base + ".cue";
    const bool one = out["mode"].str() == "one", wav = out["fmt"].str() == "wav";
    int number = 1;
    std::set<std::string> used;
    for (size_t i = 0; i < faces.size(); ++i) {
        const Json& fd = *faces[i].doc;
        const auto st = faces[i].st;
        const unsigned rate = faces[i].face->src->rate;
        if (!one || p.files.empty()) {
            AlbumFile f;
            std::string side = safeName(fd["letter"].str());
            if (side.empty()) side = std::string(1, char('A' + int(i % 26)));
            std::string n = one || faces.size() == 1 ? base : base + " " + side;
            // "a" and "A" are the same file on Windows.
            auto low = [](std::string x) { for (auto& c : x) c = char(std::tolower(static_cast<unsigned char>(c))); return x; };
            while (!used.insert(low(n)).second) n += "_";
            f.name = n + (wav ? ".wav" : ".flac");
            f.type = wav ? "WAVE" : "FLAC";
            f.rate = rate;
            p.files.push_back(f);
            p.parts.push_back({});
        }
        AlbumFile& f = p.files.back();
        int64_t before = 0;
        for (size_t k : p.parts.back()) before += kept(*faces[k].st);
        p.parts.back().push_back(i);
        if (rate != f.rate || faces[i].face->src->ch != faces[p.parts.back()[0]].face->src->ch) p.warnings.push_back("rates");
        // The first track of a side starts with it.
        const std::string letter = fd["letter"].str();
        bool left = false;
        const auto m = liveMarks(fd, *st, &left);
        if (left) p.warnings.push_back("outside:" + letter);
        if (m.empty()) p.warnings.push_back("no_marks:" + letter);
        size_t added = 0;
        int64_t last = -1;
        for (size_t k = 0; k < std::max<size_t>(1, m.size()); ++k) {
            AlbumTrack tr;
            tr.number = number;
            if (k < m.size()) {
                tr.title = (*m[k].second)["title"].str();
                tr.artist = (*m[k].second)["artist"].str();
                tr.at = added == 0 ? 0 : std::max<int64_t>(0, m[k].first - st->trimA);
                if (k && tr.at - last < int64_t(rate)) p.warnings.push_back("close:" + letter);   // two marks in the same place
                last = tr.at;
            }
            if (tr.title.empty()) { char b[24]; std::snprintf(b, sizeof b, "Track %02d", number); tr.title = b; if (k < m.size()) p.warnings.push_back("untitled:" + letter); }
            tr.at += before;
            if (g && i < g->tracks.size() && k < g->tracks[i].size() && g->tracks[i][k].first > -100) { tr.hasGain = true; tr.gain = -18 - g->tracks[i][k].first; tr.peak = g->tracks[i][k].second; }
            f.tracks.push_back(tr);
            ++number; ++added;
        }
        if (!one && faces.size() > 1 && added == 1) p.warnings.push_back("single_track:" + letter);
    }
    if (number > 100) p.warnings.push_back("over99");
    // The same warning once.
    std::set<std::string> seen;
    p.warnings.erase(std::remove_if(p.warnings.begin(), p.warnings.end(), [&](const std::string& w) { return !seen.insert(w).second; }), p.warnings.end());
    return p;
}

AlbumPlan planOriginals(const Json& doc, const std::vector<FaceRef>& faces) {
    Json d = doc;
    Json out = d["out"];
    out.set("mode", "faces");
    d.set("out", out);
    AlbumPlan p = planAlbum(d, faces);
    std::string dir;
    for (size_t i = 0; i < p.files.size() && i < faces.size(); ++i) {
        AlbumFile& f = p.files[i];
        const auto path = vcd::u8((*faces[i].doc)["src"]["path"].str());
        const std::string parent = vcd::fromPath(path.parent_path());
        if (i && parent != dir) p.warnings.push_back("cue_apart");
        dir = parent;
        f.name = vcd::fromPath(path.filename());
        std::string x = vcd::fromPath(path.extension());
        for (auto& c : x) c = char(std::tolower(static_cast<unsigned char>(c)));
        f.type = x == ".flac" ? "FLAC" : "WAVE";
        // Times from the start of the recording; the first track begins with it.
        for (size_t k = 1; k < f.tracks.size(); ++k) f.tracks[k].at += faces[i].st->trimA;
        if (faces.size() == 1) p.cueName = vcd::fromPath(path.stem()) + ".cue";   // (found by the players next to its file)
    }
    return p;
}

std::string planCue(const Json& doc, const AlbumPlan& p, const GainPlan* g) {
    auto rem = remLines(doc["album"]);
    if (g && g->albumLufs > -100) { rem.push_back("REPLAYGAIN_ALBUM_GAIN " + gainText(-18 - g->albumLufs)); rem.push_back("REPLAYGAIN_ALBUM_PEAK " + peakText(g->albumPeak)); }
    return cueSheet(rem, doc["album"]["artist"].str(), doc["album"]["title"].str(), p.files);
}

// Sound of a side as it is exported (trimmed, faded), without the gain.
static bool runFace(const Face& f, const FaceState& st, const std::function<bool(const float*, size_t, int64_t)>& sink) {
    Stream s;
    const size_t C = size_t(f.src->ch);
    std::vector<float> x(65536 * C);
    for (int64_t pos = st.trimA; pos < st.trimB;) {
        const int64_t n = std::min<int64_t>(65536, st.trimB - pos);
        f.render(st, View::After, pos, n, x.data(), &s);
        for (int64_t i = 0; i < n; ++i) {   // fades: quarter of a cosine
            const int64_t a = pos + i - st.trimA, b = st.trimB - 1 - (pos + i);
            double g = 1;
            if (a < st.fadeIn) g *= 0.5 - 0.5 * std::cos(kPiA * (double(a) + 0.5) / double(st.fadeIn));
            if (b < st.fadeOut) g *= 0.5 - 0.5 * std::cos(kPiA * (double(b) + 0.5) / double(st.fadeOut));
            if (g != 1) for (size_t c = 0; c < C; ++c) x[size_t(i) * C + c] = float(x[size_t(i) * C + c] * g);
        }
        if (!sink(x.data(), size_t(n), pos)) return false;
        pos += n;
    }
    return true;
}

bool measureAlbum(const Json& doc, const std::vector<FaceRef>& faces, GainPlan& g, const Progress& progress) {
    g = GainPlan();
    double total = 0, done = 0;
    for (auto& f : faces) total += double(kept(*f.st));
    std::vector<std::vector<double>> blocks(faces.size());
    for (size_t i = 0; i < faces.size(); ++i) {
        const Face& f = *faces[i].face;
        const auto st = faces[i].st;
        std::vector<int64_t> cut;   // the same tracks as in the plan
        for (auto& m : liveMarks(*faces[i].doc, *st)) cut.push_back(m.first);
        if (cut.empty()) cut.push_back(st->trimA);
        cut[0] = st->trimA;
        Loudness whole(f.src->rate, f.src->ch);
        std::vector<std::unique_ptr<Loudness>> tr;
        for (size_t k = 0; k < cut.size(); ++k) tr.push_back(std::make_unique<Loudness>(f.src->rate, f.src->ch));
        const bool ok = runFace(f, *st, [&](const float* x, size_t n, int64_t pos) {
            whole.add(x, n);
            for (size_t k = 0; k < cut.size(); ++k) {
                const int64_t a = std::max(cut[k], pos), b = std::min(k + 1 < cut.size() ? cut[k + 1] : st->trimB, pos + int64_t(n));
                if (b > a) tr[k]->add(x + size_t(a - pos) * size_t(f.src->ch), size_t(b - a));
            }
            done += double(n);
            return !progress || progress(done / std::max(1.0, total));
        });
        if (!ok) return false;
        blocks[i] = whole.blocks();
        g.faces.emplace_back(whole.lufs(), whole.truePeak());
        g.albumPeak = std::max(g.albumPeak, whole.truePeak());
        g.tracks.push_back({});
        for (auto& t : tr) g.tracks.back().emplace_back(t->lufs(), t->truePeak());
    }
    std::vector<const std::vector<double>*> all;
    for (auto& b : blocks) all.push_back(&b);
    g.albumLufs = Loudness::integrated(all);
    const Json& o = doc["out"];
    const double target = std::clamp(o["target"].num(-18), -40.0, -5.0), ceil = std::clamp(o["ceiling"].num(-1), -12.0, 0.0);
    g.wanted = g.albumLufs > -100 ? target - g.albumLufs : 0;
    const double room = g.albumPeak > 0 ? ceil - 20 * std::log10(g.albumPeak) : 0;
    g.gain = std::min(g.wanted, room);
    g.limited = g.wanted > room + 0.05;
    return true;
}

bool exportAlbum(const Json& doc, const std::vector<FaceRef>& faces, const std::string& dest, const std::string& cover, int cw, int chh,
                 const Progress& progress, ExportResult& res, std::string& err) {
    namespace fs = std::filesystem;
    if (faces.empty()) { err = "nothing"; return false; }
    const Json& out = doc["out"]; const Json& al = doc["album"];
    const std::string level = out["level"].str("norm");
    const bool zip = out["zip"].b();
    // 1. Measurement: always, to be sure that nothing goes above full scale.
    GainPlan g;
    if (!measureAlbum(doc, faces, g, [&](double p) { return !progress || progress(p * 0.35); })) { err = "cancelled"; return false; }
    double gain = level == "norm" ? g.gain : 0;
    if (level != "norm" && g.albumPeak > 1) { gain = -20 * std::log10(g.albumPeak) - 0.1; res.lowered = true; }   // (repaired peaks can go above)
    res.gainDb = gain;
    // Values of the tags: for the sound as written.
    GainPlan w = g;
    const double lin = std::pow(10.0, gain / 20);
    w.albumLufs += gain; w.albumPeak *= lin;
    for (auto& f : w.faces) { f.first += gain; f.second *= lin; }
    for (auto& v : w.tracks) for (auto& t : v) { t.first += gain; t.second *= lin; }
    const bool rg = level == "rg";
    const AlbumPlan plan = planAlbum(doc, faces, rg ? &w : nullptr);
    if (std::find(plan.warnings.begin(), plan.warnings.end(), "rates") != plan.warnings.end() && out["mode"].str() == "one") { err = "rates"; return false; }

    // 2. A new folder, first under a temporary name: a complete album or nothing.
    std::error_code ec;
    fs::create_directories(vcd::u8(dest), ec);
    const bool flac = out["fmt"].str() != "wav";
    std::string dir;
    for (int i = 1; i < 10000; ++i) {
        dir = dest + "/" + plan.folder + (i > 1 ? " (" + std::to_string(i) + ")" : "");
        if (!vcd::fileExists(dir) && !vcd::fileExists(dir + ".part") && !(zip && vcd::fileExists(dir + ".zip"))) break;
    }
    const std::string part = dir + ".part";
    if (!fs::create_directory(vcd::u8(part), ec)) { err = "cannot_write"; return false; }
    struct Clean { std::string p; bool on = true; ~Clean() { std::error_code e; if (on) std::filesystem::remove_all(vcd::u8(p), e); } } clean{part};
    double total = 0, done = 0;
    uint64_t bytes = 0;
    for (auto& f : faces) { const double n = double(kept(*f.st)); total += n; bytes += uint64_t(n * f.face->src->ch * 4); }
    if (vcd::freeBytes(dest) < bytes * (zip ? 2 : 1)) { err = "no_space"; return false; }

    std::vector<std::string> names;
    int trackTotal = 0;
    for (auto& f : plan.files) trackTotal += int(f.tracks.size());
    for (size_t k = 0; k < plan.files.size(); ++k) {
        const AlbumFile& af = plan.files[k];
        const Source& s0 = *faces[plan.parts[k][0]].face->src;
        int bits = int(out["bits"].num(0));
        if (bits == 0) for (size_t i : plan.parts[k]) bits = std::max(bits, faces[i].face->src->bits);   // like the original
        if (bits != 16 && bits != 24 && bits != 32) bits = 24;
        if (flac && bits == 32) bits = 24;
        Tags t;
        auto tag = [&](const char* n, const std::string& v) { if (!v.empty()) t.kv.emplace_back(n, v); };
        tag("ALBUM", al["title"].str());
        tag("ALBUMARTIST", al["artist"].str());
        // One track in the file: its own title (a player that skips the .cue still shows it).
        if (af.tracks.size() == 1) { tag("TITLE", af.tracks[0].title); tag("ARTIST", af.tracks[0].artist.empty() ? al["artist"].str() : af.tracks[0].artist); tag("TRACKNUMBER", std::to_string(af.tracks[0].number)); tag("TRACKTOTAL", std::to_string(trackTotal)); }
        else {
            std::string title = al["title"].str();
            if (plan.files.size() > 1) title += (title.empty() ? "" : " ") + std::string("(") + (*faces[plan.parts[k][0]].doc)["letter"].str() + ")";
            tag("TITLE", title);
            tag("ARTIST", al["artist"].str());
        }
        tag("DATE", al["year"].str()); tag("GENRE", al["genre"].str()); tag("LABEL", al["label"].str()); tag("CATALOGNUMBER", al["catno"].str());
        tag("MEDIA", "Vinyl");
        for (auto& r : remLines(al)) {   // the equipment and the notes go into the file too
            const size_t c = r.find(": "), d = r.find(" : ");
            if (d != std::string::npos && d < c) tag("RIP_DAY", r.substr(d + 3)); else if (c != std::string::npos) tag(r.substr(0, c).c_str(), r.substr(c + 2));
        }
        if (rg) {
            tag("REPLAYGAIN_REFERENCE_LOUDNESS", "-18.00 LUFS");
            tag("REPLAYGAIN_ALBUM_GAIN", gainText(-18 - w.albumLufs)); tag("REPLAYGAIN_ALBUM_PEAK", peakText(w.albumPeak));
            // The file as a whole: one side, or the album when everything is in one file.
            const bool whole = plan.files.size() == 1;
            const auto& f = whole ? std::make_pair(w.albumLufs, w.albumPeak) : w.faces[plan.parts[k][0]];
            tag("REPLAYGAIN_TRACK_GAIN", gainText(-18 - f.first)); tag("REPLAYGAIN_TRACK_PEAK", peakText(f.second));
        }
        t.cover = cover; t.coverMime = "image/jpeg"; t.coverW = cw; t.coverH = chh;
        uint64_t frames = 0;
        for (size_t i : plan.parts[k]) frames += uint64_t(kept(*faces[i].st));
        auto wr = Writer::create(part + "/" + af.name, flac ? "flac" : "wav", s0.rate, s0.ch, bits, frames, true, &t, err);   // (dither: only 16 bits, and only the values that changed)
        if (!wr) return false;
        std::vector<float> y;
        for (size_t i : plan.parts[k]) {
            const Face& f = *faces[i].face;
            const auto st = faces[i].st;
            bool cancelled = false;
            const bool ok = runFace(f, *st, [&](const float* x, size_t n, int64_t) {
                if (gain != 0) { y.assign(x, x + n * size_t(s0.ch)); for (auto& v : y) v = float(v * lin); x = y.data(); }
                if (!wr->write(x, n)) return false;
                done += double(n);
                if (progress && !progress(0.35 + done / total * (zip ? 0.5 : 0.64))) { cancelled = true; return false; }
                return true;
            });
            if (!ok) { err = cancelled ? "cancelled" : "no_space"; wr.reset(); return false; }
        }
        if (!wr->close()) { err = "no_space"; return false; }
        names.push_back(af.name);
    }
    auto save = [&](const std::string& name, const std::string& data) {
        FILE* f = vcd::openUtf8(part + "/" + name, "wb");
        const bool ok = f && std::fwrite(data.data(), 1, data.size(), f) == data.size();
        if (f && std::fclose(f) != 0) return false;
        names.push_back(name);
        return ok;
    };
    if (!save(plan.cueName, planCue(doc, plan, rg ? &w : nullptr)) || (!cover.empty() && !save("cover.jpg", cover))) { err = "no_space"; return false; }
    const std::string folder = dir.substr(dir.rfind('/') + 1);
    bool stopped = false;
    if (zip && !writeZip(dir + ".zip.part", part, names, folder, [&](double p) { stopped = progress && !progress(0.86 + 0.13 * p); return !stopped; })) {
        fs::remove(vcd::u8(dir + ".zip.part"), ec); err = stopped ? "cancelled" : "no_space"; return false;
    }
    fs::rename(vcd::u8(part), vcd::u8(dir), ec);
    if (ec) { fs::remove(vcd::u8(dir + ".zip.part"), ec); err = "cannot_write"; return false; }
    clean.on = false;
    if (zip) { fs::rename(vcd::u8(dir + ".zip.part"), vcd::u8(dir + ".zip"), ec); res.zip = dir + ".zip"; }
    res.dir = dir;
    res.files = names;
    return true;
}

// ---- .zip ----
static uint32_t crc32(uint32_t c, const uint8_t* p, size_t n) {
    static uint32_t t[256];
    static const bool ready = [] { for (uint32_t i = 0; i < 256; ++i) { uint32_t v = i; for (int k = 0; k < 8; ++k) v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1; t[i] = v; } return true; }();
    (void)ready;
    c = ~c;
    for (size_t i = 0; i < n; ++i) c = t[(c ^ p[i]) & 255] ^ (c >> 8);
    return ~c;
}

bool writeZip(const std::string& zipPath, const std::string& root, const std::vector<std::string>& files, const std::string& folder, const Progress& progress) {
    FILE* z = vcd::openUtf8(zipPath, "wb");
    if (!z) return false;
    uint64_t at = 0, all = 0, done = 0;
    std::error_code ec;
    for (auto& f : files) all += std::filesystem::file_size(vcd::u8(root + "/" + f), ec);
    std::string b;
    auto w = [&](uint64_t v, int n) { for (int i = 0; i < n; ++i) b += char(v >> (8 * i)); };
    auto flush = [&] { const bool ok = std::fwrite(b.data(), 1, b.size(), z) == b.size(); at += b.size(); b.clear(); return ok; };
    // Date and time of the files: now.
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    if (const std::tm* p = std::localtime(&now)) tm = *p;
    const uint32_t dt = uint32_t(tm.tm_hour << 11 | tm.tm_min << 5 | tm.tm_sec / 2) | uint32_t((std::max(0, tm.tm_year - 80) << 9 | (tm.tm_mon + 1) << 5 | tm.tm_mday)) << 16;
    struct E { std::string name; uint32_t crc; uint64_t size, off; };
    std::vector<E> es;
    bool ok = true;
    for (auto& f : files) {
        E e{folder + "/" + f, 0, std::filesystem::file_size(vcd::u8(root + "/" + f), ec), at};
        std::vector<uint8_t> buf(1 << 20);
        FILE* in = vcd::openUtf8(root + "/" + f, "rb");
        if (!in) { ok = false; break; }
        // The checksum comes before the data: the file is read twice.
        for (size_t k; (k = std::fread(buf.data(), 1, buf.size(), in)) > 0;) e.crc = crc32(e.crc, buf.data(), k);
        std::rewind(in);
        // Sizes on 64 bits (zip64) in every entry: no limit at 4 GB.
        w(0x04034b50, 4); w(45, 2); w(0x0800, 2); w(0, 2); w(dt, 4); w(e.crc, 4); w(0xFFFFFFFFu, 4); w(0xFFFFFFFFu, 4); w(e.name.size(), 2); w(20, 2); b += e.name;
        w(1, 2); w(16, 2); w(e.size, 8); w(e.size, 8);
        ok = flush();
        for (size_t k; ok && (k = std::fread(buf.data(), 1, buf.size(), in)) > 0;) {
            ok = std::fwrite(buf.data(), 1, k, z) == k;
            at += k; done += k;
            if (progress && !progress(double(done) / double(std::max<uint64_t>(all, 1)))) ok = false;
        }
        std::fclose(in);
        if (!ok) break;
        es.push_back(e);
    }
    const uint64_t cd = at;
    for (auto& e : es) {
        w(0x02014b50, 4); w(0x0314, 2); w(45, 2); w(0x0800, 2); w(0, 2); w(dt, 4); w(e.crc, 4); w(0xFFFFFFFFu, 4); w(0xFFFFFFFFu, 4); w(e.name.size(), 2); w(28, 2); w(0, 2); w(0, 2); w(0, 2);
        w(uint64_t(0100644) << 16, 4); w(0xFFFFFFFFu, 4); b += e.name;
        w(1, 2); w(24, 2); w(e.size, 8); w(e.size, 8); w(e.off, 8);
    }
    ok = ok && flush();
    const uint64_t end = at;
    w(0x06064b50, 4); w(44, 8); w(45, 2); w(45, 2); w(0, 4); w(0, 4); w(es.size(), 8); w(es.size(), 8); w(end - cd, 8); w(cd, 8);
    w(0x07064b50, 4); w(0, 4); w(end, 8); w(1, 4);
    w(0x06054b50, 4); w(0, 2); w(0, 2); w(es.size(), 2); w(es.size(), 2); w(0xFFFFFFFFu, 4); w(0xFFFFFFFFu, 4); w(0, 2);
    ok = ok && flush();
    return std::fclose(z) == 0 && ok;
}

// ---- Databases ----
// Common form: {src, id, url, title, artist, year, country, label, catno, format, cover,
//               tracks: [{pos, side, title, artist, dur}]}   dur: seconds, 0 = unknown.
static std::string mbArtist(const Json& a) { std::string s; for (size_t i = 0; i < a.size(); ++i) s += a[i]["name"].str(a[i]["artist"]["name"].str()) + a[i]["joinphrase"].str(); return s; }
// "Name (2)" → "Name", "Beatles, The" stays; ANV (name as printed) first.
static std::string dgName(const Json& a) {
    std::string n = a["anv"].str().empty() ? a["name"].str() : a["anv"].str();
    if (n.size() > 3 && n.back() == ')') { const size_t p = n.rfind(" ("); if (p != std::string::npos && p + 3 <= n.size() - 1 && std::all_of(n.begin() + std::ptrdiff_t(p) + 2, n.end() - 1, [](char c) { return c >= '0' && c <= '9'; })) n.resize(p); }
    return n;
}
static std::string dgArtists(const Json& a) {
    std::string s;
    for (size_t i = 0; i < a.size(); ++i) {
        s += dgName(a[i]);
        if (i + 1 < a.size()) { const std::string j = a[i]["join"].str(); s += j.empty() || j == "," ? ", " : " " + j + " "; }
    }
    return s;
}
// "A1" → "A", "BB2" → "BB", "1-3" → "", "C" → "C".
static std::string sideOf(const std::string& pos) {
    std::string s;
    for (char c : pos) { if (std::isalpha(static_cast<unsigned char>(c))) s += char(std::toupper(static_cast<unsigned char>(c))); else break; }
    return s.size() <= 2 ? s : "";
}
static double seconds(const std::string& d) {   // "4:35", "1:02:10"
    double t = 0, v = 0; bool any = false;
    for (char c : d) { if (c >= '0' && c <= '9') { v = v * 10 + (c - '0'); any = true; } else if (c == ':') { t = (t + v) * 60; v = 0; } else return 0; }
    return any ? t + v : 0;
}
static Json track(const std::string& pos, const std::string& title, const std::string& artist, double dur) {
    return Json::object().set("pos", pos).set("side", sideOf(pos)).set("title", title).set("artist", artist).set("dur", dur);
}

Json parseMbSearch(const Json& j) {
    Json r = Json::array();
    for (size_t i = 0; i < j["releases"].size(); ++i) {
        const Json& x = j["releases"][i];
        std::string fmt; int n = 0;
        for (size_t k = 0; k < x["media"].size(); ++k) { const std::string f = x["media"][k]["format"].str(); if (!f.empty() && fmt.find(f) == std::string::npos) fmt += (fmt.empty() ? "" : " + ") + f; n += int(x["media"][k]["track-count"].num()); }
        if (x["media"].size() > 1) fmt = std::to_string(x["media"].size()) + "× " + fmt;
        r.push(Json::object().set("src", "mb").set("id", x["id"].str()).set("title", x["title"].str()).set("artist", mbArtist(x["artist-credit"])).set("year", x["date"].str().substr(0, 4)).set("country", x["country"].str())
            .set("label", x["label-info"][0]["label"]["name"].str()).set("catno", x["label-info"][0]["catalog-number"].str()).set("format", fmt).set("count", n).set("url", "https://musicbrainz.org/release/" + x["id"].str()));
    }
    return r;
}
Json parseMbRelease(const Json& x) {
    const std::string artist = mbArtist(x["artist-credit"]), id = x["id"].str();
    Json t = Json::array();
    std::string fmt;
    for (size_t m = 0; m < x["media"].size(); ++m) {
        const std::string f = x["media"][m]["format"].str();
        if (!f.empty() && fmt.find(f) == std::string::npos) fmt += (fmt.empty() ? "" : " + ") + f;
        const Json& tr = x["media"][m]["tracks"];
        for (size_t k = 0; k < tr.size(); ++k) {
            const std::string a = mbArtist(tr[k]["artist-credit"]);
            const double ms = tr[k]["length"].num(tr[k]["recording"]["length"].num(0));
            t.push(track(tr[k]["number"].str(), tr[k]["title"].str(tr[k]["recording"]["title"].str()), a == artist ? "" : a, ms / 1000));
        }
    }
    Json r = Json::object();
    r.set("src", "mb").set("id", id).set("url", "https://musicbrainz.org/release/" + id).set("title", x["title"].str()).set("artist", artist).set("year", x["date"].str().substr(0, 4)).set("country", x["country"].str())
        .set("label", x["label-info"][0]["label"]["name"].str()).set("catno", x["label-info"][0]["catalog-number"].str()).set("format", fmt)
        .set("cover", x["cover-art-archive"]["front"].b() ? "https://coverartarchive.org/release/" + id + "/front" : "").set("tracks", t);
    return r;
}
Json parseDiscogsSearch(const Json& j) {
    Json r = Json::array();
    for (size_t i = 0; i < j["results"].size(); ++i) {
        const Json& x = j["results"][i];
        // "Artist - Title"
        const std::string full = x["title"].str();
        const size_t d = full.find(" - ");
        std::string fmt;
        for (size_t k = 0; k < x["format"].size(); ++k) fmt += (k ? ", " : "") + x["format"][k].str();
        const std::string id = std::to_string(x["id"].i64());
        r.push(Json::object().set("src", "discogs").set("id", id).set("title", d == std::string::npos ? full : full.substr(d + 3)).set("artist", d == std::string::npos ? "" : full.substr(0, d))
            .set("year", x["year"].str(x["year"].num() > 0 ? std::to_string(x["year"].i64()) : "")).set("country", x["country"].str()).set("label", x["label"][0].str()).set("catno", x["catno"].str()).set("format", fmt).set("url", "https://www.discogs.com/release/" + id));
    }
    return r;
}
Json parseDiscogsRelease(const Json& x) {
    const std::string artist = dgArtists(x["artists"]), id = std::to_string(x["id"].i64());
    Json t = Json::array();
    for (size_t i = 0; i < x["tracklist"].size(); ++i) {
        const Json& k = x["tracklist"][i];
        const std::string type = k["type_"].str("track");
        if (type == "heading") continue;
        const std::string a = dgArtists(k["artists"]);
        std::string pos = k["position"].str();
        double dur = seconds(k["duration"].str());
        if (type == "index") {   // one track in several parts: a single mark
            double sum = 0;
            for (size_t q = 0; q < k["sub_tracks"].size(); ++q) sum += seconds(k["sub_tracks"][q]["duration"].str());
            if (pos.empty()) pos = k["sub_tracks"][0]["position"].str();
            if (dur <= 0) dur = sum;
        }
        t.push(track(pos, k["title"].str(), a == artist ? "" : a, dur));
    }
    std::string fmt, cover;
    for (size_t i = 0; i < x["formats"].size(); ++i) { fmt += (i ? " + " : "") + x["formats"][i]["qty"].str() + "× " + x["formats"][i]["name"].str(); for (size_t k = 0; k < x["formats"][i]["descriptions"].size(); ++k) fmt += ", " + x["formats"][i]["descriptions"][k].str(); }
    for (size_t i = 0; i < x["images"].size(); ++i) if (cover.empty() || x["images"][i]["type"].str() == "primary") { cover = x["images"][i]["uri"].str(); if (x["images"][i]["type"].str() == "primary") break; }
    Json r = Json::object();
    r.set("src", "discogs").set("id", id).set("url", "https://www.discogs.com/release/" + id).set("title", x["title"].str()).set("artist", artist).set("year", x["year"].num() > 0 ? std::to_string(x["year"].i64()) : "").set("country", x["country"].str())
        .set("label", x["labels"][0]["name"].str()).set("catno", x["labels"][0]["catno"].str()).set("genre", x["styles"][0].str(x["genres"][0].str())).set("format", fmt).set("cover", cover).set("tracks", t);
    return r;
}
std::string releaseFromLink(const std::string& s) {
    // https://www.discogs.com/release/249504-…  /fr/release/…  [r249504]   https://musicbrainz.org/release/<uuid>
    size_t p = s.find("musicbrainz.org/release/");
    auto uuid = [](const std::string& t) {
        if (t.size() < 36) return false;
        for (size_t i = 0; i < 36; ++i) { const char c = t[i]; if (i == 8 || i == 13 || i == 18 || i == 23 ? c != '-' : !std::isxdigit(static_cast<unsigned char>(c))) return false; }
        return true;
    };
    if (p != std::string::npos && uuid(s.substr(p + 24))) return "mb:" + s.substr(p + 24, 36);
    if (s.size() == 36 && uuid(s)) return "mb:" + s;
    p = s.find("discogs.com/");
    if (p != std::string::npos) p = s.find("release/", p);
    if (p != std::string::npos && p < s.size()) p += 8;
    else if (s.compare(0, 2, "[r") == 0) p = 2;
    else return "";
    std::string id;
    while (p < s.size() && s[p] >= '0' && s[p] <= '9' && id.size() < 12) id += s[p++];
    return id.empty() ? "" : "discogs:" + id;
}

} // namespace vcs
