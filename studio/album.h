// VinylClean Studio — the album: loudness, names, .cue, tags, export, .zip, and
// what the online databases answer. Original work.
#pragma once

#include "face.h"
#include "ops.h"

#include <string>
#include <vector>

namespace vcs {

// ITU-R BS.1770-4 / EBU R128: integrated loudness and true peak (4× oversampling).
class Loudness {
public:
    Loudness(unsigned rate, int ch);
    void add(const float* x, size_t frames);
    double lufs() const { return integrated({&blocks_}); }
    double truePeak() const { return peak_; }                      // linear
    const std::vector<double>& blocks() const { return blocks_; }  // energy of each 100 ms
    static double integrated(const std::vector<const std::vector<double>*>& parts);
private:
    int ch_;
    size_t len_, n_ = 0;
    Biquad64 f_[2];
    double z_[2][2][2] = {}, acc_ = 0;
    std::vector<double> blocks_;
    double peak_ = 0;
    std::vector<float> hist_;                    // last samples (for the oversampling)
    std::vector<double> fir_;
};

struct AlbumTrack { int number = 1; std::string title, artist; int64_t at = 0; double gain = 0, peak = 0; bool hasGain = false; };   // at: frames from the start of its file
struct AlbumFile { std::string name; std::string type = "FLAC"; unsigned rate = 44100; std::vector<AlbumTrack> tracks; };

// "DD Month YYYY" from "YYYY-MM-DD".
std::string rippedOn(const std::string& iso);
// MM:SS:FF, 75 frames per second (minutes can go above 99).
std::string cueTime(int64_t frames, unsigned rate);
// Name of a file or folder: letters (accents too), digits, spaces, . _ - only.
std::string safeName(const std::string& s);
// Text of the .cue: UTF-8 with BOM, CRLF. rem: "KEY: value" lines, in order.
std::string cueSheet(const std::vector<std::string>& rem, const std::string& artist, const std::string& title, const std::vector<AlbumFile>& files);
std::vector<std::string> remLines(const Json& album);

// Names and .cue of an album document. faces: in the order of the document.
// st: what is applied to the sound at this moment (a change made during an export does not disturb it).
struct FaceRef { const Json* doc; std::shared_ptr<Face> face; std::shared_ptr<const FaceState> st; };
struct AlbumPlan {
    std::string folder;                  // name of the folder
    std::vector<AlbumFile> files;
    std::vector<std::vector<size_t>> parts;   // faces in each file
    std::string cueName;
    std::vector<std::string> warnings;   // keys: "no_marks:A", "single_track:A", "rates", "no_title"…
};
struct GainPlan { double albumLufs = -120, albumPeak = 0, wanted = 0, gain = 0; bool limited = false; std::vector<std::vector<std::pair<double, double>>> tracks; std::vector<std::pair<double, double>> faces; };   // (LUFS, peak)
AlbumPlan planAlbum(const Json& doc, const std::vector<FaceRef>& faces, const GainPlan* gains = nullptr);
// The same for a .cue alone, over the recordings themselves: their own names, nothing cut at the start.
AlbumPlan planOriginals(const Json& doc, const std::vector<FaceRef>& faces);
std::string planCue(const Json& doc, const AlbumPlan& p, const GainPlan* gains);

// Loudness of the album (cleaned sound, trimmed), of each side and of each track.
bool measureAlbum(const Json& doc, const std::vector<FaceRef>& faces, GainPlan& g, const Progress& progress);

struct ExportResult { std::string dir, zip; std::vector<std::string> files; double gainDb = 0; bool lowered = false; };
// Writes the folder "Artist - Album" in `dest` (never over an existing one). cover: bytes of a JPEG.
bool exportAlbum(const Json& doc, const std::vector<FaceRef>& faces, const std::string& dest, const std::string& cover, int coverW, int coverH,
                 const Progress& progress, ExportResult& res, std::string& err);

// .zip without compression (the music does not shrink), UTF-8 names, any size.
bool writeZip(const std::string& zipPath, const std::string& root, const std::vector<std::string>& files, const std::string& folder, const Progress& progress);

// Answers of the databases → one common form (see album.cpp).
Json parseMbSearch(const Json& j);
Json parseMbRelease(const Json& j);
Json parseDiscogsSearch(const Json& j);
Json parseDiscogsRelease(const Json& j);
// Link or number of a release: "mb:<id>", "discogs:<id>" or "".
std::string releaseFromLink(const std::string& s);

} // namespace vcs
