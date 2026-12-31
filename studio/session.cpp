// VinylClean Studio — project. Original work.
#include "session.h"
#include "platform.h"

#include <algorithm>
#include <cstring>
#include <ctime>

namespace vcs {

static const char kMagic[] = "VCSTUDIO1\n";

Json Session::importFace(const std::string& path, const Progress& p, std::string& err, const std::string& wantId) {
    auto src = Source::open(path, cache_, p, err);
    if (!src) return Json();
    const TrimInfo t = findTrim(*src);
    std::error_code ec;
    Json s = Json::object();
    s.set("path", path).set("name", vcd::fromPath(vcd::u8(path).filename())).set("rate", src->rate).set("ch", src->ch).set("bits", src->bits).set("frames", src->frames).set("hash", src->hash).set("damaged", src->damaged);
    const std::time_t when = vcd::fileTime(path);
    char day[16] = "";
    if (when) if (const std::tm* tm = std::localtime(&when)) std::strftime(day, sizeof day, "%Y-%m-%d", tm);
    s.set("day", day);
    Json j = Json::object();
    std::lock_guard<std::mutex> lk(m_);
    const std::string id = wantId.empty() ? "f" + std::to_string(nextFace_++) : wantId;
    faces_[id] = std::make_shared<Face>(src);
    soundKey_.erase(id);
    j.set("id", id).set("src", s).set("trim", Json::object().set("a", t.a).set("b", t.b).set("fi", int64_t(src->rate / 20)).set("fo", int64_t(src->rate)));
    return j;
}

std::vector<std::string> Session::setDoc(const Json& d) {
    std::vector<std::string> changed;
    std::lock_guard<std::mutex> lk(m_);
    doc_ = d;
    for (size_t i = 0; i < d["faces"].size(); ++i) {
        const Json& f = d["faces"][i];
        const std::string id = f["id"].str();
        const auto it = faces_.find(id);
        if (it == faces_.end()) continue;
        // Only what changes the sound.
        std::string key;
        for (const char* k : {"layers", "protect", "trim", "hum", "rumble", "balance"}) key += f[k].dump() + "|";
        std::string& old = soundKey_[id];
        if (old == key) continue;
        old = key;
        it->second->setState(it->second->build(f, layers_));
        changed.push_back(id);
    }
    return changed;
}

int Session::addLayer(std::shared_ptr<Layer> l) {
    std::lock_guard<std::mutex> lk(m_);
    l->id = nextLayer_++;
    layers_[l->id] = l;
    return l->id;
}

bool Session::faces(const Json& d, std::vector<FaceRef>& out) const {
    std::lock_guard<std::mutex> lk(m_);
    out.clear();
    for (size_t i = 0; i < d["faces"].size(); ++i) {
        const auto it = faces_.find(d["faces"][i]["id"].str());
        if (it == faces_.end()) return false;
        out.push_back({&d["faces"][i], it->second, it->second->state()});
    }
    return true;
}

bool Session::save(const std::string& path) const {
    std::string s = kMagic;
    {
        std::lock_guard<std::mutex> lk(m_);
        const std::string j = doc_.dump();
        auto n64 = [&](uint64_t v) { s.append(reinterpret_cast<const char*>(&v), 8); };
        n64(j.size()); s += j;
        // Only the repairs still used by the document.
        std::vector<int> ids;
        for (size_t i = 0; i < doc_["faces"].size(); ++i) for (size_t k = 0; k < doc_["faces"][i]["layers"].size(); ++k) ids.push_back(int(doc_["faces"][i]["layers"][k]["id"].i64()));
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        ids.erase(std::remove_if(ids.begin(), ids.end(), [&](int i) { return !layers_.count(i); }), ids.end());
        n64(ids.size());
        for (int i : ids) s += layers_.at(i)->pack();
        int w = 0, h = 0;
        const std::string c = coverOf(doc_["cover"]["rev"].i64(), &w, &h);
        n64(uint64_t(w)); n64(uint64_t(h)); n64(c.size()); s += c;
    }
    // Written next to it, then put in its place: a power cut never destroys the project.
    const std::string tmp = path + ".tmp";
    FILE* f = vcd::openUtf8(tmp, "wb");
    if (!f) return false;
    bool ok = std::fwrite(s.data(), 1, s.size(), f) == s.size();
    ok = std::fclose(f) == 0 && ok;
    std::error_code ec;
    if (ok) std::filesystem::rename(vcd::u8(tmp), vcd::u8(path), ec);
    if (!ok || ec) { std::filesystem::remove(vcd::u8(tmp), ec); return false; }
    return true;
}

bool Session::load(const std::string& path, const Progress& p, std::vector<std::pair<std::string, std::string>>& missing, std::string& err) {
    std::string s;
    {
        FILE* f = vcd::openUtf8(path, "rb");
        if (!f) { err = "unreadable"; return false; }
        std::vector<char> b(1 << 20);
        for (size_t k; (k = std::fread(b.data(), 1, b.size(), f)) > 0 && s.size() < (size_t(3) << 30);) s.append(b.data(), k);
        std::fclose(f);
    }
    size_t i = sizeof kMagic - 1;
    auto n64 = [&](uint64_t& v) { if (i + 8 > s.size()) return false; std::memcpy(&v, s.data() + i, 8); i += 8; return true; };
    uint64_t n = 0, w = 0, h = 0;
    Json d;
    if (s.compare(0, i, kMagic) != 0 || !n64(n) || n > s.size() - i || !Json::parse(s.substr(i, size_t(n)), d) || !d.isObject()) { err = "not_a_project"; return false; }
    i += size_t(n);
    std::map<int, std::shared_ptr<Layer>> layers;
    if (!n64(n)) { err = "not_a_project"; return false; }
    for (uint64_t k = 0; k < n; ++k) { auto l = Layer::unpack(s, i); if (!l) { err = "not_a_project"; return false; } layers[l->id] = l; }
    if (!n64(w) || !n64(h) || !n64(n) || n > s.size() - i) { err = "not_a_project"; return false; }
    {
        std::lock_guard<std::mutex> lk(m_);
        covers_.clear(); why_.clear();
        if (n) covers_[d["cover"]["rev"].i64()] = {s.substr(i, size_t(n)), int(w), int(h)};
        layers_ = layers;
        nextLayer_ = layers.empty() ? 1 : layers.rbegin()->first + 1;
        faces_.clear(); soundKey_.clear();
    }
    const size_t F = d["faces"].size();
    int top = 0;
    const std::string dir = vcd::fromPath(vcd::u8(path).parent_path());
    for (size_t k = 0; k < F; ++k) {
        const Json f = d["faces"][k];
        const std::string id = f["id"].str(), name = f["src"]["name"].str();
        if (id.size() > 1) top = std::max(top, std::atoi(id.c_str() + 1));
        // Same place, else next to the project (folder moved).
        std::string src = f["src"]["path"].str();
        if (!vcd::fileExists(src) && vcd::fileExists(dir + "/" + name)) src = dir + "/" + name;
        std::string e;
        const Json got = vcd::fileExists(src) ? importFace(src, [&](double q) { return !p || p((double(k) + q) / double(F)); }, e, id) : Json();
        if (got.isNull()) {
            if (e == "cancelled") { err = e; return false; }
            missing.emplace_back(id, e.empty() ? "not_found" : e);
        } else if (got["src"]["hash"].str() != f["src"]["hash"].str()) {   // another sound: the repairs would fall in the wrong place
            missing.emplace_back(id, "changed");
            std::lock_guard<std::mutex> lk(m_);
            faces_.erase(id);
        } else d.at("faces").at(k).at("src").set("path", src);
    }
    { std::lock_guard<std::mutex> lk(m_); nextFace_ = top + 1; for (auto& m : missing) why_[m.first] = m.second; }
    setDoc(d);
    return true;
}

std::vector<std::pair<std::string, std::string>> Session::missing() const {
    std::lock_guard<std::mutex> lk(m_);
    std::vector<std::pair<std::string, std::string>> r;
    for (size_t i = 0; i < doc_["faces"].size(); ++i) {
        const std::string id = doc_["faces"][i]["id"].str();
        if (faces_.count(id)) continue;
        const auto w = why_.find(id);
        r.emplace_back(id, w == why_.end() ? "not_found" : w->second);
    }
    return r;
}

bool batchAlbum(Session& s, const BatchClean& c, const std::string& dest, const Progress& p, ExportResult& r, bool& changed, std::string& err) {
    Json d = s.doc();
    std::vector<FaceRef> fs;
    changed = false;
    if (!s.faces(d, fs)) { err = "missing"; return false; }
    const size_t F = fs.size();
    if (c.on)
        for (size_t i = 0; i < F; ++i) {
            bool has = false;
            for (size_t k = 0; k < d["faces"][i]["layers"].size(); ++k) has = has || d["faces"][i]["layers"][k]["kind"].str() == "clean";
            if (has) continue;   // already cleaned by hand: left as it is
            const auto f = fs[i].face;
            const auto st = f->state();
            auto l = cleanFace(*f, *st, 0, f->src->frames, c.o, [&](double q) { return !p || p(0.8 * (double(i) + q) / double(F)); }, err);
            if (!l) return false;
            const int id = s.addLayer(l);
            Json& ls = d.at("faces").at(i).at("layers");
            if (!ls.isArray()) ls = Json::array();
            ls.push(Json::object().set("id", id).set("kind", "clean").set("strength", c.o.strength).set("protect", c.o.protect).set("off", Json::array()).set("cuts", Json::array()));
            changed = true;
        }
    if (changed && d["album"]["procAuto"].b() && !c.text.empty()) d.at("album").set("processing", c.text);
    s.setDoc(d);
    if (!s.faces(d, fs)) { err = "missing"; return false; }
    int w = 0, h = 0;
    const std::string cover = s.cover(d["cover"]["rev"].i64(), &w, &h);
    return exportAlbum(d, fs, dest, cover, w, h, [&](double q) { return !p || p(c.on ? 0.8 + 0.2 * q : q); }, r, err);
}

} // namespace vcs
