// VinylClean Studio — local HTTP server. Original work.
#include "server.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <sstream>

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#else
#  include <arpa/inet.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <sys/socket.h>
#  include <sys/time.h>
#  include <unistd.h>
#endif

namespace vcs {

namespace {
#ifdef _WIN32
using Sock = SOCKET;
void closeSock(intptr_t s) { closesocket(SOCKET(s)); }
void cut(intptr_t s) { shutdown(SOCKET(s), SD_BOTH); }
constexpr int kNoSignal = 0;
#else
using Sock = int;
void closeSock(intptr_t s) { ::close(int(s)); }
void cut(intptr_t s) { shutdown(int(s), SHUT_RDWR); }
constexpr int kNoSignal = MSG_NOSIGNAL;
#endif
bool sendAll(intptr_t s, const char* p, size_t n) {
    while (n > 0) { const int k = int(::send(Sock(s), p, int(std::min<size_t>(n, 1 << 20)), kNoSignal)); if (k <= 0) return false; p += k; n -= size_t(k); }
    return true;
}
bool sendAll(intptr_t s, const std::string& t) { return sendAll(s, t.data(), t.size()); }

std::string decode(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1])) && std::isxdigit(static_cast<unsigned char>(s[i + 2]))) { o += char(std::strtol(s.substr(i + 1, 2).c_str(), nullptr, 16)); i += 2; }
        else o += s[i] == '+' ? ' ' : s[i];
    }
    return o;
}
std::string head(int status, const std::string& type, size_t len) {
    const char* t = status == 200 ? "OK" : status == 403 ? "Forbidden" : status == 404 ? "Not Found" : status == 409 ? "Conflict" : status == 500 ? "Internal Server Error" : "Bad Request";
    std::ostringstream o;
    o << "HTTP/1.1 " << status << ' ' << t << "\r\nContent-Type: " << type << "\r\nContent-Length: " << len
      << "\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\nX-Frame-Options: DENY\r\n";
    return o.str();
}
} // namespace

bool localPing(int port) {
#ifdef _WIN32
    WSADATA wd; WSAStartup(MAKEWORD(2, 2), &wd);
    DWORD tv = 500;
#else
    timeval tv{0, 500000};
#endif
    const Sock s = ::socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof tv);
    sockaddr_in a{};
    a.sin_family = AF_INET; a.sin_port = htons(uint16_t(port)); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    std::string r;
    char b[1024];
    if (::connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && sendAll(intptr_t(s), "GET /ping HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n"))
        for (int k; (k = int(::recv(s, b, sizeof b, 0))) > 0 && r.size() < 4096;) r.append(b, size_t(k));
    closeSock(intptr_t(s));
    return r.find("vinylclean-studio") != std::string::npos;
}

std::string Request::param(const char* k, const std::string& def) const {
    size_t i = 0;
    while (i < query.size()) {
        size_t e = query.find('&', i); if (e == std::string::npos) e = query.size();
        const size_t q = query.find('=', i);
        if (query.compare(i, std::min(q, e) - i, k) == 0) return q == std::string::npos || q > e ? "" : decode(query.substr(q + 1, e - q - 1));
        i = e + 1;
    }
    return def;
}
double Request::num(const char* k, double def) const {
    const std::string s = param(k);
    char* e = nullptr;
    const double v = std::strtod(s.c_str(), &e);
    return e != s.c_str() && std::abs(v) < 1e15 ? v : def;
}
std::string Request::body(size_t max) const {
    std::string b;
    if (length > max) return b;
    b.resize(size_t(length));
    size_t at = 0;
    while (at < b.size()) { const size_t k = read(&b[at], b.size() - at); if (!k) return ""; at += k; }
    return b;
}

bool Server::start(int port, const std::string& key, std::function<Reply(const Request&)> h) {
#ifdef _WIN32
    WSADATA wd; WSAStartup(MAKEWORD(2, 2), &wd);
#endif
    handler_ = std::move(h);
    key_ = key;
    for (int p = port; p < port + 20; ++p) {
        const Sock s = ::socket(AF_INET, SOCK_STREAM, 0);
#ifdef _WIN32
        BOOL one = TRUE; setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&one), sizeof one);
#else
        int one = 1; setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#endif
        sockaddr_in a{};
        a.sin_family = AF_INET; a.sin_port = htons(uint16_t(p)); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && ::listen(s, 32) == 0) {
            listen_ = intptr_t(s); port_ = p; run_ = true;
            th_ = std::thread([this] {
                while (run_) {
                    const Sock c = ::accept(Sock(listen_), nullptr, nullptr);
#ifdef _WIN32
                    const bool bad = c == INVALID_SOCKET;
#else
                    const bool bad = c < 0;
#endif
                    if (bad) { if (run_) std::this_thread::sleep_for(std::chrono::milliseconds(30)); continue; }
                    int nd = 1; setsockopt(c, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nd), sizeof nd);
                    ++active_;
                    std::thread([this, c] { try { serve(intptr_t(c)); } catch (...) {} closeSock(intptr_t(c)); --active_; }).detach();
                }
            });
            return true;
        }
        closeSock(intptr_t(s));
    }
    return false;
}

void Server::stop() {
    if (!run_.exchange(false)) return;
    cut(listen_);
    closeSock(listen_);
    { std::lock_guard<std::mutex> lk(m_); for (intptr_t s : streams_) cut(s); }
    if (th_.joinable()) th_.join();
    for (int i = 0; i < 150 && active_ > 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
}

void Server::send(const std::string& json) {
    std::lock_guard<std::mutex> lk(m_);
    for (intptr_t s : streams_) if (!sendAll(s, "data: " + json + "\n\n")) cut(s);
}

void Server::serve(intptr_t s) {
    std::string h;
    char buf[8192];
    size_t he;
    while ((he = h.find("\r\n\r\n")) == std::string::npos) {
        const int k = int(::recv(Sock(s), buf, sizeof buf, 0));
        if (k <= 0 || h.size() > 32768) return;
        h.append(buf, size_t(k));
    }
    std::string extra = h.substr(he + 4);
    h.resize(he);
    std::istringstream is(h);
    std::string target, line;
    Request rq;
    is >> rq.method >> target;
    std::getline(is, line);
    std::map<std::string, std::string> hd;
    while (std::getline(is, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t c = line.find(':');
        if (c == std::string::npos) continue;
        std::string k = line.substr(0, c);
        for (auto& x : k) x = char(std::tolower(static_cast<unsigned char>(x)));
        size_t v = c + 1; while (v < line.size() && line[v] == ' ') ++v;
        hd[k] = line.substr(v);
    }
    const size_t q = target.find('?');
    rq.path = decode(target.substr(0, q));
    rq.query = q == std::string::npos ? "" : target.substr(q + 1);
    rq.type = hd["content-type"];
    rq.length = std::strtoull(hd["content-length"].c_str(), nullptr, 10);
    uint64_t left = rq.length;
    size_t xi = 0;
    rq.read = [&](char* p, size_t n) -> size_t {
        n = size_t(std::min<uint64_t>(n, left));
        if (!n) return 0;
        size_t got = 0;
        if (xi < extra.size()) { got = std::min(n, extra.size() - xi); std::memcpy(p, extra.data() + xi, got); xi += got; }
        else { const int k = int(::recv(Sock(s), p, int(std::min<size_t>(n, 1 << 20)), 0)); if (k <= 0) return 0; got = size_t(k); }
        left -= got;
        return got;
    };
    auto answer = [&](const Reply& r) {
        for (std::vector<char> rest(1 << 16); left > 0 && rq.read(rest.data(), rest.size()) > 0;) {}   // (an unread body would hide the answer)
        if (sendAll(s, head(r.status, r.type, r.body.size()) + "Connection: close\r\n\r\n")) sendAll(s, r.body);
    };
    if (rq.path == "/ping") { answer(Reply::json("\"vinylclean-studio\"")); return; }
    // Only this page: the right name of the computer (no other site pointing here) and the secret.
    const std::string host = hd["host"], port = ":" + std::to_string(port_);
    const std::string origin = hd["origin"];
    bool ok = (host == "127.0.0.1" + port || host == "localhost" + port) && (origin.empty() || origin == "http://" + host) && key_.size() >= 16;
    const std::string k = rq.param("k");
    unsigned diff = k.size() == key_.size() ? 0 : 1;
    for (size_t i = 0; i < k.size() && i < key_.size(); ++i) diff |= unsigned(k[i] ^ key_[i]);
    if (!ok || (diff && rq.path != "/font.woff2")) { answer(Reply::error("forbidden", 403)); return; }
    if (rq.path == "/api/events") {
        if (!sendAll(s, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-store\r\nConnection: close\r\n\r\nretry: 1000\n\ndata: {\"ev\":\"hello\"}\n\n")) return;
        { std::lock_guard<std::mutex> lk(m_); streams_.insert(s); }
        ++listeners_;
        // Nothing comes this way; the end of the connection means that the page is closed.
        while (run_ && ::recv(Sock(s), buf, sizeof buf, 0) > 0) {}
        { std::lock_guard<std::mutex> lk(m_); streams_.erase(s); }
        --listeners_;
        return;
    }
    Reply r;
    try { r = handler_(rq); }
    catch (const std::bad_alloc&) { r = Reply::error("memory", 500); }
    catch (const std::exception&) { r = Reply::error("internal", 500); }
    answer(r);
}

} // namespace vcs
