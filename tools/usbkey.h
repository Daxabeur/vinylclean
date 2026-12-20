// vinylclean — USB key on the Raspberry Pi: found, mounted, recordings copied
// onto it, written to it, ejected.
//
// Raspberry Pi OS Lite does not mount USB keys: when a USB disk appears in
// /sys/block, the root helper /usr/local/lib/vinylclean/vc-usb mounts it on
// /media/vinylclean (through "sudo -n", allowed for that script only). A key
// already mounted by the system (desktop) is used where it is. The recordings go
// into a "vinylclean" folder of the key.
//
// Nothing here runs in the sound thread. Mounting and ejecting run in a thread of
// their own (a few seconds); copies run in another thread at low priority
// (processor and disk), so the sound and the page never wait for the key.
// Original work.
#pragma once

#include "recorder.h"   // validRecFile, listRecordings, freeBytes

#include <dirent.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace vc {

class UsbKey {
public:
    enum State { None, Mounting, Ready, Failed, Ejecting, Ejected };

    UsbKey() = default;
    ~UsbKey() {
        stop_ = true;
        if (copyTh_.joinable()) copyTh_.join();
        if (cmdTh_.joinable()) cmdTh_.join();
    }

    // Path of the root helper (tests: another script).
    std::string helper = "/usr/local/lib/vinylclean/vc-usb";
    // Where the system blocks are listed (tests: a fake tree).
    std::string sysBlock = "/sys/block", procMounts = "/proc/mounts";

    // Every 2 s or so, from the main loop. Returns true if the state changed.
    bool poll() {
        cmdDone();
        const std::string dev = findDevice();
        std::lock_guard<std::mutex> lk(m_);
        const State before = state_;
        // A key pulled out without "Eject" leaves its mount behind: forgotten first.
        const std::string own = ownMountDev();
        if (!own.empty() && own != dev && !cmdBusy_ && state_ != Mounting && state_ != Ejecting) {
            runHelper("forget", Ejecting);
            return true;
        }
        if (dev.empty()) {                                   // key removed
            if (state_ != Mounting && state_ != Ejecting) { state_ = None; dev_.clear(); path_.clear(); label_.clear(); err_.clear(); }
            return state_ != before;
        }
        if (dev != dev_) { dev_ = dev; state_ = None; err_.clear(); }
        if (state_ == Mounting || state_ == Ejecting || state_ == Ejected || state_ == Failed) return state_ != before;
        const std::string mp = mountPointOf(dev_);
        if (!mp.empty()) {
            if (state_ != Ready || path_ != mp) { path_ = mp; label_ = labelOf(dev_); state_ = Ready; ::mkdir(dir().c_str(), 0755); }
        } else if (state_ == Ready) {                         // unmounted behind our back
            state_ = None; path_.clear();
        } else {
            runHelper("mount " + dev_, Mounting);
        }
        return state_ != before;
    }

    // Eject (unmount after writing everything). False if busy (copy in progress).
    bool eject() {
        std::lock_guard<std::mutex> lk(m_);
        if (state_ != Ready || copying_) return false;
        if (path_ != kOwnMount) { state_ = Ejected; return true; }   // mounted by the system: just stop using it
        runHelper("umount", Ejecting);
        return true;
    }
    // Try again after an error (button).
    void retry() { std::lock_guard<std::mutex> lk(m_); if (state_ == Failed) state_ = None; }

    bool ready() const { std::lock_guard<std::mutex> lk(m_); return state_ == Ready; }
    // Folder of the recordings on the key ("" if no key ready).
    std::string readyDir() const { std::lock_guard<std::mutex> lk(m_); return state_ == Ready ? dir() : std::string(); }

    // ---- Copies (SD card → key), one file after the other ----
    void copy(const std::string& srcDir, const std::string& name) {
        std::lock_guard<std::mutex> lk(m_);
        if (state_ != Ready || !validRecFile(srcDir, name)) return;
        for (const auto& q : queue_) if (q == name) return;
        if (copying_ && curFile_ == name) return;
        queue_.push_back(name); queueBytes_ += fileSize(srcDir + "/" + name);
        srcDir_ = srcDir;
        if (!copying_) {
            if (copyTh_.joinable()) copyTh_.join();
            copying_ = true; cancel_ = false; done_ = 0; total_ = 0; copied_ = 0; skipped_ = 0; copyErr_.clear();
            copyTh_ = std::thread([this] { copyLoop(); });
        }
    }
    void cancelCopies() { std::lock_guard<std::mutex> lk(m_); queue_.clear(); queueBytes_ = 0; cancel_ = true; }
    bool copying() const { std::lock_guard<std::mutex> lk(m_); return copying_; }

    // State for the page: {"state":…,"label":…,"free":…,"total":…,"err":…,"copy":{…}}
    std::string json() const {
        std::lock_guard<std::mutex> lk(m_);
        static const char* names[] = {"none", "mounting", "ready", "failed", "ejecting", "ejected"};
        uint64_t fr = 0, tot = 0;
        if (state_ == Ready) {
            struct statvfs s;
            if (statvfs(path_.c_str(), &s) == 0) { fr = uint64_t(s.f_bavail) * s.f_frsize; tot = uint64_t(s.f_blocks) * s.f_frsize; }
        }
        char b[256];
        std::snprintf(b, sizeof b, "{\"state\":\"%s\",\"free\":%llu,\"total\":%llu,", names[state_],
                      (unsigned long long)fr, (unsigned long long)tot);
        std::string j = b;
        j += "\"label\":\"" + esc(label_) + "\",\"err\":\"" + esc(err_) + "\",\"copy\":{";
        std::snprintf(b, sizeof b, "\"on\":%s,\"done\":%llu,\"total\":%llu,\"left\":%zu,\"copied\":%d,\"skipped\":%d,",
                      copying_ ? "true" : "false", (unsigned long long)done_.load(), (unsigned long long)(total_ + queueBytes_),
                      queue_.size() + (copying_ && !curFile_.empty() ? 1 : 0), copied_, skipped_);
        j += b;
        j += "\"file\":\"" + esc(curFile_) + "\",\"err\":\"" + esc(copyErr_) + "\"}}";
        return j;
    }
    // Something changed in the copies since the last call (finished file, end).
    bool copyChanged() { return copyChanged_.exchange(false); }

    static constexpr const char* kOwnMount = "/media/vinylclean";

private:
    mutable std::mutex m_;
    State state_ = None;
    std::string dev_, path_, label_, err_;
    std::thread cmdTh_, copyTh_;
    std::atomic<bool> cmdBusy_{false}, stop_{false}, cancel_{false}, copyChanged_{false};
    std::string cmdOut_; int cmdRc_ = 0; State cmdKind_ = None;
    std::deque<std::string> queue_;
    std::string srcDir_, curFile_, copyErr_;
    bool copying_ = false;
    std::atomic<uint64_t> done_{0};
    uint64_t total_ = 0, queueBytes_ = 0;
    int copied_ = 0, skipped_ = 0;

    std::string dir() const { return path_.empty() ? std::string() : path_ + "/vinylclean"; }   // m_ held
    static std::string esc(const std::string& s) {
        std::string o;
        for (unsigned char c : s) {
            if (c == '"' || c == '\\') { o += '\\'; o += char(c); }
            else if (c < 0x20) o += ' ';
            else o += char(c);
        }
        return o;
    }
    static uint64_t fileSize(const std::string& p) { struct stat st; return ::stat(p.c_str(), &st) == 0 ? uint64_t(st.st_size) : 0; }
    static std::string readFile(const std::string& p) {
        std::ifstream f(p); std::string s; std::getline(f, s); return s;
    }

    // First partition of the first USB disk ("sda1"), or the disk itself if it has no partition table.
    std::string findDevice() const {
        std::vector<std::string> disks;
        if (DIR* d = opendir(sysBlock.c_str())) {
            while (dirent* e = readdir(d)) {
                const std::string n = e->d_name;
                if (n.compare(0, 2, "sd") != 0) continue;
                char real[4096];
                const std::string link = sysBlock + "/" + n;
                const ssize_t k = ::readlink(link.c_str(), real, sizeof real - 1);
                std::string target = k > 0 ? std::string(real, size_t(k)) : std::string();
                if (target.find("/usb") == std::string::npos) continue;
                if (readFile(link + "/size") == "0") continue;          // card reader without card
                disks.push_back(n);
            }
            closedir(d);
        }
        std::sort(disks.begin(), disks.end());
        for (const auto& disk : disks) {
            std::vector<std::string> parts;
            if (DIR* d = opendir((sysBlock + "/" + disk).c_str())) {
                while (dirent* e = readdir(d)) {
                    const std::string n = e->d_name;
                    if (n.size() > disk.size() && n.compare(0, disk.size(), disk) == 0 && std::isdigit((unsigned char)n[disk.size()])) parts.push_back(n);
                }
                closedir(d);
            }
            std::sort(parts.begin(), parts.end(), [](const std::string& a, const std::string& b) {
                return a.size() != b.size() ? a.size() < b.size() : a < b; });
            // A partition already mounted (by the system) wins; otherwise the largest one.
            for (const auto& p : parts) if (!mountPointOf(p).empty()) return p;
            std::string best; uint64_t bestSize = 0;
            for (const auto& p : parts) {
                const uint64_t sz = std::strtoull(readFile(sysBlock + "/" + disk + "/" + p + "/size").c_str(), nullptr, 10);
                if (sz > bestSize) { bestSize = sz; best = p; }
            }
            return best.empty() ? disk : best;
        }
        return {};
    }
    // Device mounted on /media/vinylclean ("sda1"), or "".
    std::string ownMountDev() const {
        std::ifstream f(procMounts);
        std::string line;
        const std::string mp = std::string(" ") + kOwnMount + " ";
        while (std::getline(f, line)) {
            const size_t k = line.find(mp);
            if (k != std::string::npos && line.compare(0, 5, "/dev/") == 0) return line.substr(5, k - 5);
        }
        return {};
    }
    std::string mountPointOf(const std::string& dev) const {
        std::ifstream f(procMounts);
        std::string line;
        const std::string key = "/dev/" + dev + " ";
        while (std::getline(f, line)) {
            if (line.compare(0, key.size(), key) != 0) continue;
            size_t a = key.size(), b = line.find(' ', a);
            std::string mp = line.substr(a, b - a), out;
            for (size_t i = 0; i < mp.size(); ++i) {        // "\040" = space in /proc/mounts
                if (mp[i] == '\\' && i + 3 < mp.size()) { out += char(std::strtol(mp.substr(i + 1, 3).c_str(), nullptr, 8)); i += 3; }
                else out += mp[i];
            }
            return out;
        }
        return {};
    }
    static std::string labelOf(const std::string& dev) {
        std::string label;
        if (DIR* d = opendir("/dev/disk/by-label")) {
            while (dirent* e = readdir(d)) {
                if (e->d_name[0] == '.') continue;
                char real[512];
                const std::string link = std::string("/dev/disk/by-label/") + e->d_name;
                const ssize_t k = ::readlink(link.c_str(), real, sizeof real - 1);
                if (k <= 0) continue;
                std::string t(real, size_t(k));
                if (t.size() >= dev.size() && t.compare(t.size() - dev.size(), dev.size(), dev) == 0 &&
                    (t.size() == dev.size() || t[t.size() - dev.size() - 1] == '/')) {
                    const std::string n = e->d_name;               // "\x20" = space
                    for (size_t i = 0; i < n.size(); ++i) {
                        if (n[i] == '\\' && i + 3 < n.size() && n[i + 1] == 'x') { label += char(std::strtol(n.substr(i + 2, 2).c_str(), nullptr, 16)); i += 3; }
                        else label += n[i];
                    }
                    break;
                }
            }
            closedir(d);
        }
        return label;
    }

    // Root helper in a thread (m_ held by the caller).
    void runHelper(const std::string& args, State kind) {
        if (cmdBusy_) return;
        if (cmdTh_.joinable()) cmdTh_.join();
        state_ = kind; cmdKind_ = kind; cmdBusy_ = true;
        const std::string cmd = "sudo -n " + helper + " " + args + " 2>&1";
        cmdTh_ = std::thread([this, cmd] {
            std::string out;
            int rc = -1;
            if (FILE* p = ::popen(cmd.c_str(), "r")) {
                char b[256];
                while (std::fgets(b, sizeof b, p)) out += b;
                rc = ::pclose(p);
            }
            while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
            std::lock_guard<std::mutex> lk(m_);
            cmdOut_ = out; cmdRc_ = rc;
            cmdBusy_ = false;
        });
    }
    void cmdDone() {
        std::lock_guard<std::mutex> lk(m_);
        if (cmdBusy_ || cmdKind_ == None) return;
        if (cmdTh_.joinable()) cmdTh_.join();
        if (cmdKind_ == Mounting) {
            const std::string mp = dev_.empty() ? std::string() : mountPointOf(dev_);
            if (!mp.empty()) { path_ = mp; label_ = labelOf(dev_); state_ = Ready; err_.clear(); ::mkdir(dir().c_str(), 0755); }
            else { state_ = Failed; err_ = cmdOut_.empty() ? "mount failed" : cmdOut_; }
        } else if (cmdKind_ == Ejecting) {
            if (cmdRc_ == 0) { state_ = Ejected; path_.clear(); }
            else { state_ = Ready; err_ = cmdOut_.empty() ? "busy" : cmdOut_; }
        }
        cmdKind_ = None;
    }

    void copyLoop() {
        // Low priority: processor (nice 10) and disk (idle class) of this thread only.
        ::setpriority(PRIO_PROCESS, pid_t(::syscall(SYS_gettid)), 10);
#ifdef SYS_ioprio_set
        ::syscall(SYS_ioprio_set, 1 /* IOPRIO_WHO_PROCESS */, int(::syscall(SYS_gettid)), (3 << 13) /* IDLE */);
#endif
        std::vector<char> buf(1 << 20);
        for (;;) {
            std::string name, src, dst;
            {
                std::lock_guard<std::mutex> lk(m_);
                if (queue_.empty() || cancel_ || stop_ || state_ != Ready) {
                    queue_.clear(); queueBytes_ = 0; curFile_.clear(); copying_ = false; copyChanged_ = true;
                    return;
                }
                name = queue_.front(); queue_.pop_front();
                src = srcDir_ + "/" + name; dst = dir();
                const uint64_t sz = fileSize(src);
                queueBytes_ -= std::min(queueBytes_, sz);
                total_ += sz; curFile_ = name;
            }
            std::string err;
            const int r = copyOne(src, dst, name, buf, err);
            std::lock_guard<std::mutex> lk(m_);
            if (r > 0) ++copied_;
            else if (r == 0) ++skipped_;
            else if (err != "cancelled") { copyErr_ = err + "|" + name; queue_.clear(); queueBytes_ = 0; }
            curFile_.clear();
            copyChanged_ = true;
        }
    }
    // 1 copied, 0 already on the key (same name, same size), −1 error.
    int copyOne(const std::string& src, const std::string& dir, const std::string& name, std::vector<char>& buf, std::string& err) {
        const uint64_t sz = fileSize(src);
        std::string target = dir + "/" + name;
        struct stat st;
        if (::stat(target.c_str(), &st) == 0) {
            if (uint64_t(st.st_size) == sz) { done_ += sz; return 0; }
            const size_t dot = name.rfind('.');
            for (int k = 2; k < 1000; ++k) {
                target = dir + "/" + name.substr(0, dot) + " (" + std::to_string(k) + ")" + name.substr(dot);
                if (::stat(target.c_str(), &st) != 0) break;
            }
        }
        const std::string tmp = dir + "/.vinylclean-copy.part";
        const int in = ::open(src.c_str(), O_RDONLY | O_CLOEXEC);
        if (in < 0) { err = "read"; return -1; }
        const int out = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (out < 0) { ::close(in); err = "write"; return -1; }
        bool ok = true;
        for (;;) {
            if (cancel_ || stop_) { ok = false; err = "cancelled"; break; }
            const ssize_t n = ::read(in, buf.data(), buf.size());
            if (n == 0) break;
            if (n < 0) { ok = false; err = "read"; break; }
            for (ssize_t w = 0; w < n;) {
                const ssize_t k = ::write(out, buf.data() + w, size_t(n - w));
                if (k <= 0) { ok = false; err = errno == ENOSPC ? "full" : "write"; break; }
                w += k;
            }
            if (!ok) break;
            done_ += uint64_t(n);
        }
        if (ok && ::fsync(out) != 0) { ok = false; err = "write"; }
        ::close(out); ::close(in);
        if (ok && ::rename(tmp.c_str(), target.c_str()) != 0) { ok = false; err = "write"; }
        if (!ok) { ::unlink(tmp.c_str()); return -1; }
        return 1;
    }
};

} // namespace vc
