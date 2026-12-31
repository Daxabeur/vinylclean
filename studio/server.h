// VinylClean Studio — local HTTP server of the page (this computer only). Original work.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace vcs {

struct Request {
    std::string method, path, query, type;
    uint64_t length = 0;
    std::function<size_t(char*, size_t)> read;              // body
    std::string param(const char* k, const std::string& def = "") const;
    double num(const char* k, double def = 0) const;
    std::string body(size_t max = size_t(64) << 20) const;   // whole body (empty if larger)
};
struct Reply {
    int status = 200;
    std::string type = "application/json; charset=utf-8", body;
    static Reply json(const std::string& s) { Reply r; r.body = s; return r; }
    static Reply bytes(std::string s) { Reply r; r.type = "application/octet-stream"; r.body = std::move(s); return r; }
    static Reply error(const std::string& key, int st = 400) { Reply r; r.status = st; r.body = "{\"error\":\"" + key + "\"}"; return r; }
};

class Server {
public:
    ~Server() { stop(); }
    // First free port in [port, port + 20), 127.0.0.1 only. key: secret of this session, needed by every
    // request ("k=" in the address): another program or web site cannot use the server.
    bool start(int port, const std::string& key, std::function<Reply(const Request&)> handler);
    void stop();
    int port() const { return port_; }
    int listeners() const { return listeners_.load(); }     // pages open (event streams)
    void send(const std::string& json);                      // event for every page
private:
    void serve(intptr_t s);
    std::function<Reply(const Request&)> handler_;
    std::string key_;
    intptr_t listen_ = -1;
    int port_ = 0;
    std::atomic<bool> run_{false};
    std::atomic<int> listeners_{0}, active_{0};
    std::thread th_;
    std::mutex m_;
    std::set<intptr_t> streams_;
};

// Is a Studio answering on this port?
bool localPing(int port);

} // namespace vcs
