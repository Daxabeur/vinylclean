// VinylClean Studio — the open project: its document (written by the page), its
// sides, its layers of repairs, its file on the disk. Original work.
#pragma once

#include "album.h"
#include "face.h"
#include "ops.h"

#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace vcs {

class Session {
public:
    explicit Session(std::string cacheDir) : cache_(std::move(cacheDir)) {}

    // Opens a recording: a new side, not in the document yet. Returns its description.
    Json importFace(const std::string& path, const Progress& p, std::string& err, const std::string& id = std::string());
    // Replaces the document. Returns the sides whose sound changed.
    std::vector<std::string> setDoc(const Json& d);
    Json doc() const { std::lock_guard<std::mutex> lk(m_); return doc_; }
    std::shared_ptr<Face> face(const std::string& id) const { std::lock_guard<std::mutex> lk(m_); const auto i = faces_.find(id); return i == faces_.end() ? nullptr : i->second; }
    std::shared_ptr<Layer> layer(int id) const { std::lock_guard<std::mutex> lk(m_); const auto i = layers_.find(id); return i == layers_.end() ? nullptr : i->second; }
    void drop(const std::string& id) { std::lock_guard<std::mutex> lk(m_); faces_.erase(id); }
    int addLayer(std::shared_ptr<Layer> l);
    // Sides of the document that are really open, in order. false: one of them is missing.
    bool faces(const Json& d, std::vector<FaceRef>& out) const;
    // Sides of the document whose recording is not open: id and reason.
    std::vector<std::pair<std::string, std::string>> missing() const;
    // Covers: every picture chosen is kept while the project is open (undo); the document says which one is used.
    void setCover(int64_t rev, const std::string& b, int w, int h) { std::lock_guard<std::mutex> lk(m_); covers_[rev] = {b, w, h}; }
    std::string cover(int64_t rev, int* w = nullptr, int* h = nullptr) const { std::lock_guard<std::mutex> lk(m_); return coverOf(rev, w, h); }

    // Project file: document + repairs + cover (never the recordings themselves).
    bool save(const std::string& path) const;
    // The recordings are decoded again; those not found (or changed) are listed in `missing`.
    bool load(const std::string& path, const Progress& p, std::vector<std::pair<std::string, std::string>>& missing, std::string& err);

private:
    std::string cache_;
    mutable std::mutex m_;
    Json doc_ = Json::object();
    std::map<std::string, std::shared_ptr<Face>> faces_;
    std::map<std::string, std::string> soundKey_;
    std::map<int, std::shared_ptr<Layer>> layers_;
    struct Cover { std::string bytes; int w = 0, h = 0; };
    std::string coverOf(int64_t rev, int* w, int* h) const { const auto i = covers_.find(rev); if (i == covers_.end()) return ""; if (w) *w = i->second.w; if (h) *h = i->second.h; return i->second.bytes; }
    std::map<int64_t, Cover> covers_;
    std::map<std::string, std::string> why_;   // reason of each missing recording
    int nextLayer_ = 1, nextFace_ = 1;
};

// Cleans (if asked) and exports an album without the page: batch processing.
struct BatchClean { bool on = false; CleanOptions o; std::string text; };   // text: "processing" line of the .cue
bool batchAlbum(Session& s, const BatchClean& c, const std::string& dest, const Progress& p, ExportResult& r, bool& changed, std::string& err);

} // namespace vcs
