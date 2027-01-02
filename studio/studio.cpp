// VinylClean Studio — restoration and preparation of vinyl recordings on a computer
// (not real time). Program: local server + page in a window. Original work.
#include "album.h"
#include "analyse.h"
#include "face.h"
#include "net.h"
#include "ops.h"
#include "platform.h"
#include "server.h"
#include "session.h"
#include "webview_gtk.h"
#ifndef _WIN32
#  include <sys/stat.h>
#endif

#include "studio_page.h"   // generated: kPage, kFont

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstring>
#include <deque>
#include <fstream>
#include <random>
#include <sstream>
#include <thread>

using namespace vcs;
using Clock = std::chrono::steady_clock;

static std::atomic<bool> gRun{true};
static void onSignal(int) { gRun = false; }

static const std::string kAgent = "VinylCleanStudio/" VC_VERSION " ( https://github.com/Daxabeur/vinylclean )";

// One long operation at a time, in its own thread; its progress goes to the page.
class Jobs {
public:
    using Fn = std::function<Json(const Progress&, std::string& err)>;
    explicit Jobs(Server& s) : srv_(s) {}
    ~Jobs() { finish(); }
    // Stops the work in progress and waits for it; nothing starts any more.
    void finish() { cancel(); std::lock_guard<std::mutex> lk(m_); ended_ = true; if (th_.joinable()) th_.join(); }
    // ctx: what the page needs to use the result, given back if it was loaded again meanwhile.
    int start(const std::string& kind, const Json& ctx, Fn fn) {
        std::lock_guard<std::mutex> lk(m_);
        if (busy_ || ended_) return 0;
        if (th_.joinable()) th_.join();
        busy_ = true; cancel_ = false;
        const int id = ++id_;
        { std::lock_guard<std::mutex> l2(r_); now_ = Json::object().set("id", id).set("kind", kind).set("ctx", ctx).set("done", false); }
        th_ = std::thread([this, id, kind, fn] {
            const auto t0 = Clock::now();
            auto last = t0 - std::chrono::seconds(1);
            const Progress p = [&](double v) {
                const auto now = Clock::now();
                if (now - last > std::chrono::milliseconds(150)) {
                    last = now;
                    const double el = std::chrono::duration<double>(now - t0).count();
                    srv_.send(Json::object().set("ev", "progress").set("job", id).set("kind", kind).set("p", v).set("eta", v > 0.03 && el > 2 ? el * (1 - v) / v : -1).dump());
                }
                return !cancel_.load();
            };
            std::string err;
            Json r;
            try { r = fn(p, err); }
            catch (const std::bad_alloc&) { err = "memory"; }
            catch (const std::exception&) { err = "internal"; }
            { std::lock_guard<std::mutex> l2(r_); now_.set("done", true).set("error", err).set("result", r); }
            busy_ = false;
            srv_.send(Json::object().set("ev", "done").set("job", id).set("kind", kind).set("error", err).set("result", r).dump());
        });
        return id;
    }
    void cancel() { cancel_ = true; }
    // The operation in progress, or the last one if no page has used its result yet.
    Json pending() { std::lock_guard<std::mutex> l2(r_); return now_; }
    void claim(int id) { std::lock_guard<std::mutex> l2(r_); if (int(now_["id"].i64()) == id && now_["done"].b()) now_ = Json(); }
    bool busy() const { return busy_; }
private:
    Server& srv_;
    std::mutex m_, r_;
    Json now_;
    std::thread th_;
    std::atomic<bool> busy_{false}, cancel_{false};
    bool ended_ = false;
    int id_ = 0;
};

// Work done after a change, in the background: drawing data, saving of the project.
class Background {
public:
    explicit Background(Server& s) : srv_(s), th_([this] { run(); }) {}
    ~Background() { { std::lock_guard<std::mutex> lk(m_); end_ = true; stop_ = true; } cv_.notify_all(); th_.join(); }
    void peaks(const std::string& id, std::shared_ptr<Face> f) {
        { std::lock_guard<std::mutex> lk(m_); if (now_ == id) stop_ = true; todo_[id] = std::move(f); }
        cv_.notify_all();
    }
    void forget() { std::lock_guard<std::mutex> lk(m_); todo_.clear(); stop_ = true; }
private:
    void run() {
        for (;;) {
            std::string id; std::shared_ptr<Face> f;
            {
                std::unique_lock<std::mutex> lk(m_);
                now_.clear();
                cv_.wait(lk, [&] { return end_ || !todo_.empty(); });
                if (end_) return;
                id = todo_.begin()->first; f = todo_.begin()->second; todo_.erase(todo_.begin());
                now_ = id; stop_ = false;
            }
            const auto st = f->state();
            try { f->computePeaks(*st, stop_); } catch (const std::bad_alloc&) { continue; }
            if (!stop_) srv_.send(Json::object().set("ev", "peaks").set("face", id).dump());
        }
    }
    Server& srv_;
    std::mutex m_;
    std::condition_variable cv_;
    std::map<std::string, std::shared_ptr<Face>> todo_;
    std::string now_;
    std::atomic<bool> stop_{false};
    bool end_ = false;
    std::thread th_;
};

static std::string readFile(const std::string& path) { std::ifstream f(vcd::u8(path), std::ios::binary); std::stringstream s; s << f.rdbuf(); return s.str(); }
static bool writeFile(const std::string& path, const std::string& data, bool mine = true) {
    const std::string tmp = path + ".tmp";
    { std::ofstream f(vcd::u8(tmp), std::ios::binary); f << data; if (!f.flush()) return false; }
#ifdef _WIN32
    (void)mine;
#else
    if (mine) ::chmod(tmp.c_str(), 0600);   // (the settings can hold a personal token)
#endif
    std::error_code ec;
    std::filesystem::rename(vcd::u8(tmp), vcd::u8(path), ec);
    return !ec;
}
static std::string lowerExt(const std::string& n) { std::string e = vcd::fromPath(vcd::u8(n).extension()); for (auto& c : e) c = char(std::tolower(static_cast<unsigned char>(c))); return e; }
static bool isAudio(const std::string& n) { const std::string e = lowerExt(n); return e == ".flac" || e == ".wav" || e == ".wave"; }
static std::string freeName(const std::string& dir, const std::string& base, const std::string& ext) {
    std::string p = dir + "/" + base + ext;
    for (int i = 2; vcd::fileExists(p) && i < 10000; ++i) p = dir + "/" + base + " (" + std::to_string(i) + ")" + ext;
    return p;
}
// "Artist - Album A", "… Side B", "… Face 1" → "Artist - Album".
static std::string albumOf(std::string n) {
    n = n.substr(0, n.rfind('.'));
    const size_t sp = n.rfind(' ');
    if (sp != std::string::npos && n.size() - sp <= 3) {
        const std::string t = n.substr(sp + 1);
        if ((t.size() == 1 && std::isalnum(static_cast<unsigned char>(t[0])))) {
            n.resize(sp);
            for (const char* w : {" side", " Side", " SIDE", " face", " Face", " FACE", " -", " _"}) { const size_t L = std::strlen(w); if (n.size() > L && n.compare(n.size() - L, L, w) == 0) n.resize(n.size() - L); }
        }
    }
    while (!n.empty() && (n.back() == ' ' || n.back() == '-' || n.back() == '_')) n.pop_back();
    return n;
}

// Same words as the page (autoText in app.js).
static std::string processingText(int strength, int protect) {
    static const char* n[] = {"no", "normal", "maximum"};
    return "VinylClean Studio " VC_VERSION " (declick strength " + std::to_string(strength) + ", " + n[protect] + " protection)";
}

// Excerpts of the last analysis, cleaned at the five strengths, to listen to them.
class Excerpts {
public:
    struct One { AnalysedFace f; Excerpt e; };
    void clear() { std::lock_guard<std::mutex> lk(m_); all_.clear(); }
    void add(const std::string& id, const AnalysedFace& f, const Excerpt& e) {
        std::lock_guard<std::mutex> lk(m_);
        if (all_.size() > 200) all_.clear();
        all_[key(id + "/" + f.face->src->hash, e.a, e.b)] = std::make_shared<const One>(One{f, e});
    }
    std::shared_ptr<const One> get(const std::string& id, int64_t a, int64_t b) const { std::lock_guard<std::mutex> lk(m_); const auto i = all_.find(key(id, a, b)); return i == all_.end() ? nullptr : i->second; }
private:
    static std::string key(const std::string& id, int64_t a, int64_t b) { return id + "/" + std::to_string(a) + "/" + std::to_string(b); }
    mutable std::mutex m_;
    std::map<std::string, std::shared_ptr<const One>> all_;
};

static Json toJson(const Analysis& r, const std::vector<std::string>& ids, double took) {
    const auto five = [](const std::array<Range, 5>& v) { Json a = Json::array(); for (auto& x : v) a.push(Json::array().push(x.v).push(x.lo).push(x.hi)); return a; };
    Json ex = Json::array(), sides = Json::array(), judge = Json::array();
    for (auto& e : r.ex) {
        Json at = Json::array();
        for (auto& x : e.at) at.push(Json::array().push(x.clicks + x.crackles).push(x.added));
        ex.push(Json::object().set("face", ids[size_t(e.face)]).set("a", e.a).set("b", e.b).set("third", e.third).set("kind", e.kind).set("w", e.weight).set("at", at));
    }
    for (size_t i = 0; i < ids.size(); ++i) sides.push(Json::object().set("id", ids[i]).set("sec", r.faces[i].sec).set("clicks", r.faces[i].clicks));
    for (auto& x : toJudge(r.ex, 10, 3, 21)) judge.push(Json::object().set("i", x.first).set("random", x.second));
    const Advice& a = r.advice;
    Json risk = Json::array();
    for (int x : a.risk) risk.push(x);
    Json cost = Json::array();
    for (double x : a.cost) cost.push(x);
    return Json::object().set("v", 1).set("sides", sides).set("strength", a.strength).set("protect", a.protect).set("confidence", a.confidence).set("risk", risk).set("cost", cost).set("stable", a.stable)
        .set("clicks", five(a.clicks)).set("crackles", five(a.crackles)).set("changed", five(a.changed)).set("harm", five(a.harm))
        .set("heard", r.heard).set("damage", r.clicksPerMin).set("groove", r.grooveClicks).set("grooveSec", r.grooveSec).set("ex", ex).set("judge", judge).set("stop", r.stop).set("took", took);
}

int main(int argc, char** argv) {
    int port = 8130;
    bool noWindow = false, browserOnly = false;
    std::vector<std::string> toOpen;
#ifdef _WIN32
    // Names of files with accents: the command line as Windows gives it.
    std::vector<std::string> args;
    { int n = 0; if (LPWSTR* w = CommandLineToArgvW(GetCommandLineW(), &n)) { for (int i = 0; i < n; ++i) args.push_back(vcd::narrow(w[i])); LocalFree(w); } }
    (void)argc; (void)argv;
#else
    std::vector<std::string> args(argv, argv + argc);
    std::signal(SIGPIPE, SIG_IGN);
#endif
    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "--port" && i + 1 < args.size()) port = std::atoi(args[++i].c_str());
        else if (a == "--no-window") noWindow = true;
        else if (a == "--browser") browserOnly = true;
        else if (a == "--version") { std::printf("vinylclean-studio " VC_VERSION "\n"); return 0; }
        else if (a.rfind("--", 0) == 0) { std::printf("vinylclean-studio " VC_VERSION " — restoration of vinyl recordings\nUsage: vinylclean-studio [--port N] [--browser] [--no-window] [FILE…]\n"); return a == "--help" ? 0 : 1; }
        else { std::error_code ec; toOpen.push_back(vcd::fromPath(std::filesystem::absolute(vcd::u8(a), ec))); }
    }
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    const std::string cfg = vcd::configDir(), settingsPath = cfg + "/studio-settings.json", runPath = cfg + "/studio-running";
    const std::string home = vcd::musicDir() + "/studio";
    const std::string projects = home + "/projects", originals = home + "/originals", albums = home + "/albums";
    std::error_code ec;
    for (auto& d : {projects, albums}) std::filesystem::create_directories(vcd::u8(d), ec);

    Server srv;
#ifndef _WIN32
    static vcd::GtkWindow win;
#endif
    auto show = [&](const std::string& u) {
        if (noWindow) return;
        // A Chromium-based browser first: the drawings and the sound are faster there.
#ifndef _WIN32
        bool chromium = false;
        if (!browserOnly) {
            const std::string path = vcd::envStr("PATH");
            for (const char* b : {"chromium", "chromium-browser", "google-chrome", "google-chrome-stable", "microsoft-edge", "brave-browser", "vivaldi"})
                for (size_t i = 0; i <= path.size() && !chromium;) { size_t e = path.find(':', i); if (e == std::string::npos) e = path.size(); chromium = access((path.substr(i, e - i) + "/" + b).c_str(), X_OK) == 0; i = e + 1; }
            if (!chromium) {
                setenv("WEBKIT_DISABLE_DMABUF_RENDERER", "1", 0);
                const std::string app = vcd::envStr("APPDIR");
                if (win.open(u, "VinylClean Studio", app.empty() ? "" : app + "/vinylclean-studio.png", 1480, 960)) return;
            }
        }
#endif
        if (!vcd::openWindow(u, cfg + "/studio-window", browserOnly, "1480,960")) std::printf("Open this address in a browser: %s\n", u.c_str());
    };

    // Already open: its window again.
    {
        Json r;
        if (Json::parse(readFile(runPath), r) && vcd::fileExists(runPath)) {
            const std::string u = r["url"].str();
            const int p = int(r["port"].num());
            if (p > 0 && localPing(p)) { std::printf("VinylClean Studio is already open.\n"); if (!noWindow) vcd::openWindow(u, cfg + "/studio-window", browserOnly, "1480,960"); return 0; }
        }
    }

    // Cache: decoded recordings. In the user's cache folder (/tmp is sometimes in memory).
#ifdef _WIN32
    std::string cacheRoot = vcd::knownFolder(FOLDERID_LocalAppData);
    if (cacheRoot.empty()) cacheRoot = cfg;
    cacheRoot += "/vinylclean/studio-cache";
#else
    std::string cacheRoot = vcd::envStr("XDG_CACHE_HOME");
    if (cacheRoot.empty()) cacheRoot = vcd::envStr("HOME") + "/.cache";
    cacheRoot += "/vinylclean-studio";
#endif
    std::filesystem::remove_all(vcd::u8(cacheRoot), ec);   // left by a run that ended badly
    std::filesystem::create_directories(vcd::u8(cacheRoot), ec);

    Json settings;
    if (!Json::parse(readFile(settingsPath), settings) || !settings.isObject()) settings = Json::object();
    std::mutex sm;   // settings, current session, project path
    auto session = std::make_shared<Session>(cacheRoot);
    std::string projectPath;
    std::atomic<int64_t> dirtyAt{0};
    int64_t seq = 0, sessionNo = 1, pageNo = 0;   // sessionNo: changes with the project; pageNo: with the window (the last one opened holds the document)
    std::mutex docM;                  // one document at a time, and none while the project changes
    const auto ms = [] { return int64_t(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count()); };
    auto cur = [&] { std::lock_guard<std::mutex> lk(sm); return session; };
    auto projPath = [&] { std::lock_guard<std::mutex> lk(sm); return projectPath; };
    std::mutex saveM;
    auto saveNow = [&](bool force) {
        std::lock_guard<std::mutex> lk(saveM);
        if (!force && !dirtyAt) return true;
        std::string p;
        std::shared_ptr<Session> s;
        { std::lock_guard<std::mutex> lk(sm); p = projectPath; s = session; }
        if (p.empty()) return true;
        dirtyAt = 0;
        const bool ok = s->save(p);
        srv.send(Json::object().set("ev", ok ? "saved" : "save_failed").set("path", p).dump());
        return ok;
    };

    std::string key;
    { std::random_device rd; static const char* hx = "0123456789abcdef"; for (int i = 0; i < 32; ++i) key += hx[rd() & 15]; }
    Background back(srv);
    Excerpts excerpts;
    Jobs jobs(srv);   // after them: stopped first
    std::mutex netM;
    Clock::time_point lastMb = Clock::now() - std::chrono::seconds(5);

    // ---- Playback and drawing: positions of the filters between two reads ----
    std::mutex strM;
    std::map<std::string, std::shared_ptr<std::pair<std::mutex, Stream>>> streams;

    auto viewOf = [](const std::string& v) { return v == "before" ? View::Before : v == "removed" ? View::Removed : View::After; };
    auto jobReply = [](int id) { return id ? Reply::json(Json::object().set("job", id).dump()) : Reply::error("busy", 409); };
    auto applyDoc = [&](const Json& d) {
        auto s = cur();
        for (auto& id : s->setDoc(d)) if (auto f = s->face(id)) back.peaks(id, f);
        dirtyAt = ms();
    };
    auto publicSettings = [&] {
        std::lock_guard<std::mutex> lk(sm);
        Json s = settings;
        s.set("hasToken", !settings["discogsToken"].str().empty());
        s.set("discogsToken", Json());   // never sent back to the page
        return s;
    };
    // GET through the databases' own rules (identification, one request per second for MusicBrainz).
    auto fetch = [&](const std::string& url) {
        std::lock_guard<std::mutex> lk(netM);
        std::vector<std::string> h{"Accept: application/json"};
        const char* test = std::getenv("VC_STUDIO_TEST_API");
        if (url.find("musicbrainz.org") != std::string::npos) {
            const auto wait = std::chrono::milliseconds(1100) - (Clock::now() - lastMb);
            if (wait.count() > 0) std::this_thread::sleep_for(wait);
        }
        if (url.rfind("https://api.discogs.com/", 0) == 0 || test) { std::lock_guard<std::mutex> l2(sm); const std::string t = settings["discogsToken"].str(); if (!t.empty()) h.push_back("Authorization: Discogs token=" + t); }
        const HttpReply r = httpsGet(test && url.rfind("https://", 0) == 0 ? std::string(test) + url.substr(8) : url, kAgent, h);
        lastMb = Clock::now();
        return r;
    };
    auto netError = [](const HttpReply& r) { return Reply::error(r.status == 0 ? r.error : r.status == 401 || r.status == 403 ? "auth" : r.status == 404 ? "not_found" : r.status == 429 || r.status == 503 ? "slow_down" : "network", 200); };

    auto handler = [&](const Request& q) -> Reply {
        const std::string& p = q.path;
        const bool post = q.method == "POST";
        if (!post && p == "/") { Reply r; r.type = "text/html; charset=utf-8"; r.body = kPage; return r; }
        if (!post && p == "/font.woff2") { Reply r; r.type = "font/woff2"; r.body.assign(reinterpret_cast<const char*>(kFont), sizeof kFont); return r; }

        // ---- Drawing and sound ----
        if (p == "/api/wave" || p == "/api/spec" || p == "/api/pcm") {
            const auto f = cur()->face(q.param("face"));
            if (!f) return Reply::error("no_face", 404);
            const View v = viewOf(q.param("view"));
            if (p == "/api/pcm") {
                const int64_t pos = int64_t(q.num("pos")), n = std::clamp<int64_t>(int64_t(q.num("n")), 1, 1 << 20);
                std::string out(size_t(n) * size_t(f->src->ch) * 4, '\0');
                const std::string sid = q.param("s");
                const auto st = f->state();
                if (q.param("view") == "repaired") f->patched(*st, pos, n, reinterpret_cast<float*>(&out[0]));   // repairs without the filters (drawing of a repair)
                else if (sid.empty()) f->render(*st, v, pos, n, reinterpret_cast<float*>(&out[0]));
                else {
                    std::shared_ptr<std::pair<std::mutex, Stream>> s;
                    { std::lock_guard<std::mutex> lk(strM); if (streams.size() > 16) streams.clear(); auto& r = streams[sid + q.param("face") + q.param("view")]; if (!r) r = std::make_shared<std::pair<std::mutex, Stream>>(); s = r; }
                    std::lock_guard<std::mutex> lk(s->first);
                    f->render(*st, v, pos, n, reinterpret_cast<float*>(&out[0]), &s->second);
                }
                return Reply::bytes(std::move(out));
            }
            const double a = q.num("a"), b = q.num("b");
            const int w = int(std::clamp(q.num("w"), 1.0, 4096.0)), h = int(std::clamp(q.num("h", 100), 8.0, 1200.0));
            if (!(b > a) || b - a > 1e12) return Reply::error("range");
            if (p == "/api/wave") { const auto o = f->wave(v, a, b, w); return Reply::bytes(std::string(reinterpret_cast<const char*>(o.data()), o.size() * 4)); }
            const auto o = f->spectrogram(v, a, b, w, h, q.num("f0", 30), q.num("f1", 22000));
            return Reply::bytes(std::string(reinterpret_cast<const char*>(o.data()), o.size()));
        }
        if (p == "/api/reps") {   // repairs of a layer: start, length, channels, dB
            const auto l = cur()->layer(int(q.num("layer")));
            if (!l) return Reply::error("no_layer", 404);
            std::string s = "[";
            char b[80];
            for (size_t i = 0; i < l->reps.size(); ++i) { std::snprintf(b, sizeof b, "%s%lld,%d,%d,%.1f", i ? "," : "", (long long)l->reps[i].start, l->reps[i].len, l->reps[i].chans, double(l->reps[i].db)); s += b; }
            return Reply::json(s + "]");
        }
        if (p == "/api/excerpt" && !post) {   // v: 0 original, 1 to 5 cleaned at this strength
            const auto now = cur()->face(q.param("face"));
            const auto x = now ? excerpts.get(q.param("face") + "/" + now->src->hash, int64_t(q.num("a")), int64_t(q.num("b"))) : nullptr;
            if (!x) return Reply::error("no_excerpt", 200);
            const int v = int(std::clamp(q.num("v"), 0.0, 5.0));
            const size_t C = size_t(x->f.face->src->ch);
            const std::pair<int64_t, int64_t> all(0, x->f.face->src->frames);
            std::string out(size_t(x->e.b - x->e.a) * C * 4, '\0');
            float* o = reinterpret_cast<float*>(&out[0]);
            x->f.face->patched(*x->f.st, x->e.a, x->e.b - x->e.a, o, &all);
            if (v) for (auto& r : x->e.cleaned[size_t(v - 1)]->reps) for (int64_t i = 0; i < r.len; ++i) {
                const int64_t t = r.start + i - x->e.a;
                if (t >= 0 && t < x->e.b - x->e.a) std::memcpy(o + size_t(t) * C, &x->e.cleaned[size_t(v - 1)]->data[r.at + size_t(i) * C], C * 4);
            }
            return Reply::bytes(std::move(out));
        }
        if (p == "/api/cover" && !post) { Reply r; r.type = "image/jpeg"; r.body = cur()->cover(int64_t(q.num("r"))); if (r.body.empty()) r.status = 404; return r; }

        // ---- Start, settings, folders ----
        if (p == "/api/boot") {
            Json j = Json::object();
            std::lock_guard<std::mutex> one(docM);
            j.set("version", VC_VERSION).set("settings", publicSettings()).set("doc", cur()->doc()).set("project", projPath()).set("albums", albums).set("projects", projects).set("session", sessionNo).set("page", ++pageNo).set("job", jobs.pending());
            Json m = Json::array();
            for (auto& x : cur()->missing()) m.push(Json::object().set("face", x.first).set("why", x.second));
            j.set("missing", m);
            Json o = Json::array();
            { std::lock_guard<std::mutex> lk(sm); for (auto& f : toOpen) o.push(f); toOpen.clear(); }
            j.set("open", o);
            return Reply::json(j.dump());
        }
        if (p == "/api/ls") {
            Json d = Json::array(), f = Json::array(), roots = Json::array();
            auto root = [&](const std::string& n, const std::string& d2) { if (!d2.empty() && vcd::fileExists(d2)) roots.push(Json::object().set("name", n).set("path", d2)); };
            root("recordings", vcd::musicDir()); root("projects", projects); root("albums", albums);
#ifdef _WIN32
            root("music", vcd::knownFolder(FOLDERID_Music)); root("downloads", vcd::knownFolder(FOLDERID_Downloads)); root("desktop", vcd::knownFolder(FOLDERID_Desktop)); root("home", vcd::knownFolder(FOLDERID_Profile));
            const DWORD dr = GetLogicalDrives();
            for (int i = 0; i < 26; ++i) if (dr >> i & 1) { const std::string s = std::string(1, char('A' + i)) + ":/"; roots.push(Json::object().set("name", s).set("path", s)); }
#else
            const std::string hm = vcd::envStr("HOME");
            root("music", vcd::fromPath(vcd::u8(vcd::musicDir()).parent_path())); root("home", hm); root("downloads", hm + "/Downloads"); root("downloads", hm + "/Téléchargements"); root("/", "/"); root("/media", "/media"); root("/mnt", "/mnt");
#endif
            std::string dir = q.param("path");
            if (dir.empty()) { std::lock_guard<std::mutex> lk(sm); dir = settings["lastDir"].str(); }
            if (dir.empty() || !std::filesystem::is_directory(vcd::u8(dir), ec)) dir = vcd::musicDir();
            std::error_code e2;
            std::vector<std::pair<std::string, uint64_t>> ds, fl;
            for (auto it = std::filesystem::directory_iterator(vcd::u8(dir), std::filesystem::directory_options::skip_permission_denied, e2); !e2 && it != std::filesystem::directory_iterator(); it.increment(e2)) {
                std::error_code e3;
                const std::string n = vcd::fromPath(it->path().filename());
                if (n.empty() || n[0] == '.' || n[0] == '$') continue;
                if (it->is_directory(e3)) ds.emplace_back(n, 0);
                else if (it->is_regular_file(e3)) { const std::string x = lowerExt(n); if (isAudio(n) || x == ".vcstudio" || x == ".jpg" || x == ".jpeg" || x == ".png") fl.emplace_back(n, uint64_t(it->file_size(e3))); }
            }
            const auto less = [](const std::pair<std::string, uint64_t>& a, const std::pair<std::string, uint64_t>& b) { return std::lexicographical_compare(a.first.begin(), a.first.end(), b.first.begin(), b.first.end(), [](char x, char y) { return std::tolower(static_cast<unsigned char>(x)) < std::tolower(static_cast<unsigned char>(y)); }); };
            std::sort(ds.begin(), ds.end(), less); std::sort(fl.begin(), fl.end(), less);
            for (auto& x : ds) d.push(x.first);
            for (auto& x : fl) f.push(Json::object().set("name", x.first).set("size", x.second));
            const auto up = vcd::u8(dir).parent_path();
            return Reply::json(Json::object().set("path", dir).set("up", up == vcd::u8(dir) ? "" : vcd::fromPath(up)).set("dirs", d).set("files", f).set("roots", roots).dump());
        }
        if (!post) return Reply::error("not_found", 404);

        // ---- Bodies that are not JSON ----
        if (p == "/api/upload") {   // file dropped on the window: a copy is kept with the projects
            const auto given = vcd::u8(q.param("name")).filename();
            if (!isAudio(vcd::fromPath(given))) return Reply::error("unreadable");
            std::string stem = safeName(vcd::fromPath(given.stem()));
            const std::string name = (stem.empty() ? "side" : stem) + lowerExt(vcd::fromPath(given));
            std::filesystem::create_directories(vcd::u8(originals), ec);
            if (vcd::freeBytes(originals) < q.length + (uint64_t(200) << 20)) return Reply::error("no_space");
            const size_t dot = name.rfind('.');
            // The same file dropped twice is not copied twice.
            const std::string same = originals + "/" + name;
            const std::string path = freeName(originals, name.substr(0, dot), name.substr(dot));
            FILE* f = vcd::openUtf8(path + ".part", "wb");
            if (!f) return Reply::error("cannot_write");
            std::vector<char> b(1 << 18);
            uint64_t n = 0; bool ok = true;
            for (size_t k; ok && (k = q.read(b.data(), b.size())) > 0; n += k) ok = std::fwrite(b.data(), 1, k, f) == k;
            ok = std::fclose(f) == 0 && ok && n == q.length;
            if (ok && path != same && std::filesystem::file_size(vcd::u8(same), ec) == n) {
                std::ifstream x(vcd::u8(same), std::ios::binary), y(vcd::u8(path + ".part"), std::ios::binary);
                std::vector<char> bx(1 << 18), by(1 << 18);
                bool eq = true;
                while (eq && x && y) { x.read(bx.data(), std::streamsize(bx.size())); y.read(by.data(), std::streamsize(by.size())); eq = x.gcount() == y.gcount() && std::equal(bx.begin(), bx.begin() + x.gcount(), by.begin()); }
                if (eq) { y.close(); std::filesystem::remove(vcd::u8(path + ".part"), ec); return Reply::json(Json::object().set("path", same).dump()); }
            }
            if (ok) { std::filesystem::rename(vcd::u8(path + ".part"), vcd::u8(path), ec); ok = !ec; }
            if (!ok) { std::filesystem::remove(vcd::u8(path + ".part"), ec); return Reply::error("no_space"); }
            return Reply::json(Json::object().set("path", path).dump());
        }
        if (p == "/api/cover") {
            const std::string b = q.body(size_t(16) << 20);
            if (!b.empty() && b.compare(0, 2, "\xFF\xD8") != 0) return Reply::error("image");
            cur()->setCover(int64_t(q.num("r")), b, int(q.num("w")), int(q.num("h")));
            return Reply::json("{}");
        }

        Json j;
        if (!Json::parse(q.body(), j)) return Reply::error("json");
        const Json ctx = j["ctx"];
        if (p == "/api/doc") {
            // For the project it was written for, and never an older one after a newer one.
            std::lock_guard<std::mutex> one(docM);
            { std::lock_guard<std::mutex> lk(sm); if (j["session"].i64() != sessionNo || j["page"].i64() != pageNo || j["seq"].i64() < seq) return Reply::error("stale", 200); seq = j["seq"].i64(); }
            applyDoc(j["doc"]);
            return Reply::json("{}");
        }
        if (p == "/api/claim") { jobs.claim(int(j["job"].i64())); return Reply::json("{}"); }
        if (p == "/api/settings") {
            std::lock_guard<std::mutex> lk(sm);
            for (size_t i = 0; i < j.size(); ++i) if (j.key(i) != "hasToken" && !(j.key(i) == "discogsToken" && j.at(i).isNull())) settings.set(j.key(i), j.at(i));
            return writeFile(settingsPath, settings.dump()) ? Reply::json("{}") : Reply::error("cannot_write");
        }
        if (p == "/api/cancel") { jobs.cancel(); return Reply::json("{}"); }
        if (p == "/api/quit") { gRun = false; return Reply::json("{}"); }
        if (p == "/api/reveal") {
            const std::string d = j["path"].str();
            if (!std::filesystem::is_directory(vcd::u8(d), ec)) return Reply::error("not_found");
            vcd::openWindow(vcd::fromPath(vcd::u8(d).make_preferred()), "", true);   // (Windows wants its own slashes)
            return Reply::json("{}");
        }
        if (p == "/api/new") {
            if (jobs.busy()) return Reply::error("busy", 409);
            std::lock_guard<std::mutex> one(docM);
            saveNow(false);
            back.forget();
            std::lock_guard<std::mutex> lk(sm);
            excerpts.clear();
            session = std::make_shared<Session>(cacheRoot); projectPath.clear(); seq = 0; dirtyAt = 0;
            return Reply::json(Json::object().set("session", ++sessionNo).set("page", ++pageNo).dump());
        }
        if (p == "/api/import") {
            const std::string path = j["path"].str(), id = j["face"].str(), hash = j["hash"].str();
            auto s = cur();
            return jobReply(jobs.start("import", ctx, [=, &sm, &settings, &projectPath, &settingsPath](const Progress& pr, std::string& err) {
                Json f = s->importFace(path, pr, err, id);
                if (f.isNull()) return f;
                if (!hash.empty() && f["src"]["hash"].str() != hash) { s->drop(id); err = "changed"; return Json(); }   // file found again: the same sound?
                std::lock_guard<std::mutex> lk(sm);
                settings.set("lastDir", vcd::fromPath(vcd::u8(path).parent_path()));
                writeFile(settingsPath, settings.dump());
                if (projectPath.empty()) {
                    std::string n = safeName(albumOf(vcd::fromPath(vcd::u8(path).filename())));
                    if (n.empty()) n = "Album";
                    projectPath = freeName(projects, n, ".vcstudio");
                }
                f.set("project", projectPath).set("album", albumOf(vcd::fromPath(vcd::u8(path).filename())));
                return f;
            }));
        }
        if (p == "/api/open") {   // a project
            const std::string path = j["path"].str();
            return jobReply(jobs.start("open", ctx, [=, &sm, &docM, &saveNow, &session, &sessionNo, &pageNo, &projectPath, &seq, &back, &dirtyAt, &excerpts](const Progress& pr, std::string& err) {
                auto s = std::make_shared<Session>(cacheRoot);
                std::vector<std::pair<std::string, std::string>> miss;
                if (!s->load(path, pr, miss, err)) return Json();
                int64_t no = 0, pg = 0;
                {   // the project that was open is saved one last time, with all that was sent
                    std::lock_guard<std::mutex> one(docM);
                    saveNow(false);
                    back.forget();
                    std::lock_guard<std::mutex> lk(sm);
                    excerpts.clear();
                    session = s; projectPath = path; seq = 0; dirtyAt = 0; no = ++sessionNo; pg = ++pageNo;
                }
                const Json d = s->doc();
                for (size_t i = 0; i < d["faces"].size(); ++i) { const std::string id = d["faces"][i]["id"].str(); if (auto f = s->face(id)) back.peaks(id, f); }
                Json m = Json::array();
                for (auto& x : miss) m.push(Json::object().set("face", x.first).set("why", x.second));
                return Json::object().set("doc", d).set("project", path).set("missing", m).set("session", no).set("page", pg);
            }));
        }
        if (p == "/api/save_as") {
            std::string path = j["path"].str();
            if (lowerExt(path) != ".vcstudio") path += ".vcstudio";
            if (vcd::fileExists(path) && !j["over"].b()) return Reply::error("exists");
            {
                std::lock_guard<std::mutex> one(saveM);
                if (!cur()->save(path)) return Reply::error("cannot_write");   // (the project stays where it was)
                std::lock_guard<std::mutex> lk(sm);
                projectPath = path; dirtyAt = 0;
            }
            srv.send(Json::object().set("ev", "saved").set("path", path).dump());
            return Reply::json(Json::object().set("path", path).dump());
        }

        // ---- Album ----
        if (p == "/api/plan") {
            auto s = cur();
            std::vector<FaceRef> fs;
            const Json d = s->doc();
            if (!s->faces(d, fs)) return Reply::error("missing");
            const AlbumPlan a = planAlbum(d, fs);
            Json fl = Json::array(), w = Json::array();
            for (auto& f : a.files) fl.push(f.name);
            for (auto& x : a.warnings) w.push(x);
            return Reply::json(Json::object().set("cue", planCue(d, a, nullptr).substr(3)).set("folder", a.folder).set("files", fl).set("name", a.cueName).set("warnings", w).dump());
        }
        if (p == "/api/cue") {   // the .cue alone. look: only shows what it would be
            auto s = cur();
            std::vector<FaceRef> fs;
            Json d = s->doc();
            if (!s->faces(d, fs)) return Reply::error("missing");
            if (fs.empty()) return Reply::error("no_face");
            const bool own = j["originals"].b(true);
            if (own && d["album"]["procAuto"].b(true)) d.at("album").set("processing", "");   // (not the work of this program)
            const AlbumPlan a = own ? planOriginals(d, fs) : planAlbum(d, fs);
            const std::string text = planCue(d, a, nullptr);
            std::string dir = j["dir"].str();
            if (dir.empty() && own) dir = vcd::fromPath(vcd::u8((*fs[0].doc)["src"]["path"].str()).parent_path());
            if (dir.empty()) {
                dir = d["out"]["dir"].str().empty() ? albums : d["out"]["dir"].str();
                if (std::filesystem::is_directory(vcd::u8(dir + "/" + a.folder), ec)) dir += "/" + a.folder;
            }
            const auto to = vcd::u8(dir) / vcd::u8(a.cueName);
            const bool there = std::filesystem::exists(to, ec);
            if (j["look"].b()) {
                Json w = Json::array();
                for (auto& x : a.warnings) w.push(x);
                return Reply::json(Json::object().set("cue", text.substr(3)).set("dir", dir).set("name", a.cueName).set("exists", there).set("warnings", w).dump());
            }
            if (there && !j["replace"].b()) return Reply::error("exists", 200);
            std::filesystem::create_directories(vcd::u8(dir), ec);
            if (!std::filesystem::is_directory(vcd::u8(dir), ec) || !writeFile(vcd::fromPath(to), text, false)) return Reply::error("cannot_write");
            return Reply::json(Json::object().set("dir", dir).set("name", a.cueName).dump());
        }
        if (p == "/api/search") {
            const std::string ar = j["artist"].str(), al = j["title"].str();
            if (j["src"].str() == "discogs") {
                const HttpReply r = fetch("https://api.discogs.com/database/search?type=release&per_page=50&artist=" + urlEncode(ar) + "&release_title=" + urlEncode(al) + (j["vinyl"].b(true) ? "&format=Vinyl" : ""));
                Json x;
                if (r.status != 200 || !Json::parse(r.body, x)) return netError(r);
                return Reply::json(Json::object().set("results", parseDiscogsSearch(x)).dump());
            }
            auto esc = [](const std::string& t) { std::string o; for (char c : t) { if (c == '"' || c == '\\') o += '\\'; o += c; } return o; };
            std::string qu;
            if (!ar.empty()) qu += "artist:\"" + esc(ar) + "\"";
            if (!al.empty()) qu += (qu.empty() ? "" : " AND ") + std::string("release:\"") + esc(al) + "\"";
            if (j["vinyl"].b(true)) qu += " AND (format:\"12\\\" Vinyl\" OR format:\"10\\\" Vinyl\" OR format:\"7\\\" Vinyl\" OR format:Vinyl)";
            const HttpReply r = fetch("https://musicbrainz.org/ws/2/release?fmt=json&limit=50&query=" + urlEncode(qu));
            Json x;
            if (r.status != 200 || !Json::parse(r.body, x)) return netError(r);
            return Reply::json(Json::object().set("results", parseMbSearch(x)).dump());
        }
        if (p == "/api/release") {
            const std::string id = j["link"].str().empty() ? j["src"].str() + ":" + j["id"].str() : releaseFromLink(j["link"].str());
            const bool mb = id.compare(0, 3, "mb:") == 0;
            if (id.empty() || (!mb && id.compare(0, 8, "discogs:") != 0)) return Reply::error("link", 200);
            const std::string n = urlEncode(id.substr(id.find(':') + 1));
            const HttpReply r = fetch(mb ? "https://musicbrainz.org/ws/2/release/" + n + "?fmt=json&inc=recordings+artist-credits+labels" : "https://api.discogs.com/releases/" + n);
            Json x;
            if (r.status != 200 || !Json::parse(r.body, x)) return netError(r);
            return Reply::json(Json::object().set("release", mb ? parseMbRelease(x) : parseDiscogsRelease(x)).dump());
        }
        if (p == "/api/fetch_cover") {
            const std::string u = j["url"].str();
            HttpReply r = fetch(u.find("coverartarchive.org") != std::string::npos ? u + "-1200" : u);
            if (r.status != 200 && u.find("coverartarchive.org") != std::string::npos) r = fetch(u);
            if (r.status != 200 || r.body.size() < 100) return netError(r);
            Reply o; o.type = "application/octet-stream"; o.body = r.body;
            return o;
        }
        if (p == "/api/image") {   // cover chosen on this computer
            const std::string x = lowerExt(j["path"].str());
            if (x != ".jpg" && x != ".jpeg" && x != ".png") return Reply::error("image");
            Reply o; o.type = "application/octet-stream"; o.body = readFile(j["path"].str());
            return o;
        }
        if (p == "/api/measure") {
            auto s = cur();
            const Json d = s->doc();
            return jobReply(jobs.start("measure", ctx, [s, d](const Progress& pr, std::string& err) {
                std::vector<FaceRef> fs;
                GainPlan g;
                if (!s->faces(d, fs)) { err = "missing"; return Json(); }
                if (!measureAlbum(d, fs, g, pr)) { err = "cancelled"; return Json(); }
                Json f = Json::array();
                for (auto& x : g.faces) f.push(Json::object().set("lufs", x.first).set("peak", 20 * std::log10(std::max(1e-6, x.second))));
                return Json::object().set("lufs", g.albumLufs).set("peak", 20 * std::log10(std::max(1e-6, g.albumPeak))).set("gain", g.gain).set("wanted", g.wanted).set("limited", g.limited).set("faces", f);
            }));
        }
        if (p == "/api/export") {
            auto s = cur();
            const Json d = s->doc();
            const std::string dest = d["out"]["dir"].str().empty() ? albums : d["out"]["dir"].str();
            return jobReply(jobs.start("export", ctx, [s, d, dest](const Progress& pr, std::string& err) {
                std::vector<FaceRef> fs;
                if (!s->faces(d, fs)) { err = "missing"; return Json(); }
                int w = 0, h = 0;
                const std::string c = s->cover(d["cover"]["rev"].i64(), &w, &h);
                ExportResult r;
                if (!exportAlbum(d, fs, dest, c, w, h, pr, r, err)) return Json();
                Json f = Json::array();
                for (auto& x : r.files) f.push(x);
                return Json::object().set("dir", r.dir).set("zip", r.zip).set("files", f).set("gain", r.gainDb).set("lowered", r.lowered);
            }));
        }
        if (p == "/api/batch") {   // several albums in a row
            saveNow(false);
            const std::string open = projPath();
            return jobReply(jobs.start("batch", ctx, [=, &srv](const Progress& pr, std::string& err) {
                Json out = Json::array();
                const size_t n = j["items"].size();
                BatchClean c;
                c.on = j["clean"].b(); c.o.strength = int(std::clamp(j["strength"].num(3), 1.0, 5.0)); c.o.protect = int(std::clamp(j["protect"].num(1), 0.0, 2.0));
                c.text = processingText(c.o.strength, c.o.protect);
                for (size_t i = 0; i < n; ++i) {
                    const std::string path = j["items"][i].str();
                    std::string e;
                    ExportResult r;
                    bool changed = false, stop = false;
                    const Progress q = [&](double v) { stop = !pr((double(i) + v) / double(n)); return !stop; };
                    std::vector<std::pair<std::string, std::string>> miss;
                    // The open album is processed from a copy: the page stays in charge of its document.
                    auto x = std::make_shared<Session>(cacheRoot);
                    bool ok = x->load(path, [&](double v) { return q(0.1 * v); }, miss, e);
                    if (ok && !miss.empty()) { ok = false; e = "missing"; }
                    const Json d = ok ? x->doc() : Json();
                    if (ok) ok = batchAlbum(*x, c, d["out"]["dir"].str().empty() ? albums : d["out"]["dir"].str(), [&](double v) { return q(0.1 + 0.9 * v); }, r, changed, e);
                    if (ok && changed && path != open) x->save(path);
                    out.push(Json::object().set("path", path).set("error", ok ? "" : e).set("dir", r.dir));
                    srv.send(Json::object().set("ev", "batch").set("i", int64_t(i)).set("error", ok ? "" : e).set("dir", r.dir).dump());
                    if (stop) { err = "cancelled"; break; }
                }
                return out;
            }));
        }

        // ---- Which strength? (nothing is changed) ----
        if (p == "/api/analyse") {
            auto s = cur();
            std::vector<AnalysedFace> f;
            std::vector<std::string> ids;
            for (size_t i = 0; i < j["faces"].size(); ++i) {
                const std::string id = j["faces"][i].str();
                const auto x = s->face(id);
                if (!x) return Reply::error("no_face", 404);
                f.push_back({x, x->state()}); ids.push_back(id);
            }
            if (f.empty()) return Reply::error("no_face", 404);
            return jobReply(jobs.start("analyse", ctx, [f, ids, &excerpts](const Progress& pr, std::string& err) {
                const auto t0 = Clock::now();
                Analysis r;
                if (!analyse(f, CleanOptions(), r, pr, err)) return Json();
                excerpts.clear();
                for (auto& e : r.ex) excerpts.add(ids[size_t(e.face)], f[size_t(e.face)], e);
                return toJson(r, ids, std::chrono::duration<double>(Clock::now() - t0).count());
            }));
        }

        // ---- Operations on a side ----
        const std::string id = j["face"].str();
        auto s = cur();
        const auto f = s->face(id);
        if (!f) return Reply::error("no_face", 404);
        const auto st = f->state();
        const auto addLayer = [s](std::shared_ptr<Layer> l) { const int n = int(l->reps.size()); return Json::object().set("layer", s->addLayer(l)).set("kind", l->kind).set("count", n); };
        if (p == "/api/excerpt") {   // cleaned again (project opened since the analysis)
            Excerpt e;
            e.a = std::clamp<int64_t>(j["a"].i64(), 0, f->src->frames); e.b = std::clamp<int64_t>(j["b"].i64(), e.a, std::min(f->src->frames, e.a + 30 * int64_t(f->src->rate)));
            if (e.b <= e.a) return Reply::error("range");
            e.sec = double(e.b - e.a) / f->src->rate;
            return jobReply(jobs.start("excerpt", ctx, [=, &excerpts](const Progress& pr, std::string& err) {
                Excerpt x = e;
                const AnalysedFace a{f, st};
                if (!cleanExcerpt(a, CleanOptions(), x, pr)) { err = "cancelled"; return Json(); }
                excerpts.add(id, a, x);
                return Json::object();
            }));
        }
        if (p == "/api/clean") {
            CleanOptions o;
            o.strength = int(std::clamp(j["strength"].num(3), 1.0, 5.0)); o.protect = int(std::clamp(j["protect"].num(1), 0.0, 2.0));
            o.shortOnly = j["shortOnly"].b(); o.maxClickMs = float(std::clamp(j["maxclick"].num(2.5), 0.5, 5.0));
            const int64_t a = j["a"].i64(0), b = j["b"].i64(f->src->frames);
            return jobReply(jobs.start("clean", ctx, [=](const Progress& pr, std::string& err) { auto l = cleanFace(*f, *st, a, b, o, pr, err); return l ? addLayer(l) : Json(); }));
        }
        if (p == "/api/hand" || p == "/api/retouch") {
            std::string err;
            auto l = p == "/api/hand" ? handRepair(*f, *st, j["a"].i64(), j["b"].i64(), int(j["chans"].num(3)), err)
                                      : retouch(*f, *st, j["a"].i64(), j["b"].i64(), j["f0"].num(), j["f1"].num(), std::clamp(j["strength"].num(1), 0.0, 1.0), err);
            return l ? Reply::json(addLayer(l).dump()) : Reply::error(err, 200);
        }
        if (p == "/api/clip_info") {
            const double r = std::clamp(j["ratio"].num(0.995), 0.5, 1.0);
            return jobReply(jobs.start("clip_info", ctx, [=](const Progress& pr, std::string&) { const ClipInfo c = findClipping(*f, *st, r, pr); return Json::object().set("peaks", c.peaks).set("level", 20 * std::log10(std::max(1e-6f, std::max(c.level[0], c.level[1])))); }));
        }
        if (p == "/api/declip") {
            const double r = std::clamp(j["ratio"].num(0.995), 0.5, 1.0);
            return jobReply(jobs.start("declip", ctx, [=](const Progress& pr, std::string& err) { auto l = declip(*f, *st, r, pr, err); return l ? addLayer(l) : Json(); }));
        }
        if (p == "/api/hum") return jobReply(jobs.start("hum", ctx, [=](const Progress& pr, std::string&) {
            const HumInfo h = findHum(*f, pr);
            Json a = Json::array();
            for (auto& x : h.h) a.push(Json::object().set("f", x.f).set("over", x.over));
            return Json::object().set("base", h.base).set("h", a);
        }));
        if (p == "/api/levels") return jobReply(jobs.start("levels", ctx, [=](const Progress& pr, std::string&) { const LevelInfo l = measureLevels(*f, pr); return Json::object().set("left", l.left).set("right", l.right).set("rumble", l.rumble); }));
        if (p == "/api/trim") { const TrimInfo t = findTrim(*f->src); return Reply::json(Json::object().set("a", t.a).set("b", t.b).dump()); }
        if (p == "/api/tracks") {
            std::vector<double> d;
            std::set<size_t> br;
            for (size_t i = 0; i < j["breaks"].size(); ++i) br.insert(size_t(j["breaks"][i].i64()));
            for (size_t i = 0; i < j["durations"].size(); ++i) d.push_back(j["durations"][i].num());
            Json a = Json::array();
            for (auto& m : findTracks(*f->src, st->trimA, st->trimB, d, br)) a.push(Json::object().set("t", m.t).set("doubt", m.doubt));
            return Reply::json(Json::object().set("marks", a).dump());
        }
        return Reply::error("not_found", 404);
    };

    if (!srv.start(port, key, handler)) {
        std::fprintf(stderr, "VinylClean Studio: no free port from %d\n", port);
#ifdef _WIN32
        MessageBoxW(nullptr, L"VinylClean Studio: no free port", L"VinylClean Studio", MB_ICONERROR);
#endif
        return 1;
    }
    const std::string url = "http://127.0.0.1:" + std::to_string(srv.port()) + "/?k=" + key;
    writeFile(runPath, Json::object().set("url", url).set("port", srv.port()).dump());
    std::printf("VinylClean Studio " VC_VERSION ": %s\n", url.c_str());
    std::fflush(stdout);
    show(url);

    // The program ends when its window is closed (once the work in progress is finished).
    auto last = Clock::now();
    bool seen = false;
    while (gRun) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const auto now = Clock::now();
        if (srv.listeners() > 0) { seen = true; last = now; }
        if (jobs.busy()) last = now;
        const int64_t d = dirtyAt;
        if (d && ms() - d > 1500) saveNow(false);
        if (!noWindow && now - last > (seen ? std::chrono::seconds(6) : std::chrono::seconds(180))) break;
#ifndef _WIN32
        if (win.isOpen() && win.closed() && !jobs.busy()) break;
#endif
    }
    srv.stop();      // no new request…
    jobs.finish();   // … nor operation, then a last save
    saveNow(false);
#ifndef _WIN32
    win.close();
#endif
    { std::lock_guard<std::mutex> lk(sm); session.reset(); }
    std::filesystem::remove(vcd::u8(runPath), ec);
    std::filesystem::remove_all(vcd::u8(cacheRoot), ec);
    return 0;
}
