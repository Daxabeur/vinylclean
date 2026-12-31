// VinylClean Studio — HTTPS requests to the music databases, with the system's own
// client: WinHTTP on Windows, libcurl if it is there on Linux. Original work.
#pragma once

#include "platform.h"

#include <cstdint>
#include <string>
#include <vector>

#ifdef _WIN32
#  include <winhttp.h>
#else
#  include <dlfcn.h>
#endif

namespace vcs {

struct HttpReply { int status = 0; std::string body, type, error; };   // status 0: no answer (error tells why)

// Only these sites, whatever the page asks for.
inline bool hostAllowed(const std::string& url) {
    if (const char* t = std::getenv("VC_STUDIO_TEST_API")) if (url.rfind(t, 0) == 0) return true;   // tests: a local copy of the answers
    if (url.rfind("https://", 0) != 0) return false;
    std::string h = url.substr(8, url.find_first_of("/?#", 8) - 8);
    for (auto& c : h) { c = char(std::tolower(static_cast<unsigned char>(c))); if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '-') return false; }   // no port, user name or trick
    auto in = [&](const std::string& d) { return h == d || (h.size() > d.size() && h.compare(h.size() - d.size() - 1, d.size() + 1, "." + d) == 0); };
    return in("musicbrainz.org") || in("coverartarchive.org") || in("archive.org") || in("discogs.com");
}

inline std::string urlEncode(const std::string& s) {
    static const char* hx = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += char(c); else { o += '%'; o += hx[c >> 4]; o += hx[c & 15]; }
    return o;
}

constexpr size_t kMaxReply = size_t(40) << 20;

// One request. next: address given by a redirection (not followed here).
inline HttpReply httpsGetOnce(const std::string& url, const std::string& agent, const std::vector<std::string>& headers, std::string& next) {
    HttpReply r;
    if (!hostAllowed(url)) { r.error = "host"; return r; }
#ifdef _WIN32
    const std::wstring w = vcd::widen(url);
    URL_COMPONENTS u{};
    wchar_t host[256] = L"";
    u.dwStructSize = sizeof u; u.lpszHostName = host; u.dwHostNameLength = 256; u.dwUrlPathLength = DWORD(-1); u.dwExtraInfoLength = DWORD(-1);
    if (!WinHttpCrackUrl(w.c_str(), 0, 0, &u)) { r.error = "url"; return r; }
    const std::wstring path = std::wstring(u.lpszUrlPath, u.dwUrlPathLength) + std::wstring(u.lpszExtraInfo ? u.lpszExtraInfo : L"", u.lpszExtraInfo ? u.dwExtraInfoLength : 0);
    struct H { HINTERNET h = nullptr; ~H() { if (h) WinHttpCloseHandle(h); } } s, c, q;
    s.h = WinHttpOpen(vcd::widen(agent).c_str(), 4 /* automatic proxy */, nullptr, nullptr, 0);
    if (!s.h) s.h = WinHttpOpen(vcd::widen(agent).c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, 0);
    if (!s.h) { r.error = "network"; return r; }
    WinHttpSetTimeouts(s.h, 10000, 10000, 20000, 30000);
    c.h = WinHttpConnect(s.h, host, u.nPort, 0);
    if (c.h) q.h = WinHttpOpenRequest(c.h, L"GET", path.c_str(), nullptr, nullptr, nullptr, u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (!q.h) { r.error = "network"; return r; }
    DWORD noRedirect = WINHTTP_DISABLE_REDIRECTS;
    WinHttpSetOption(q.h, WINHTTP_OPTION_DISABLE_FEATURE, &noRedirect, sizeof noRedirect);
    for (auto& h : headers) WinHttpAddRequestHeaders(q.h, vcd::widen(h).c_str(), DWORD(-1), WINHTTP_ADDREQ_FLAG_ADD);
    if (!WinHttpSendRequest(q.h, nullptr, 0, nullptr, 0, 0, 0) || !WinHttpReceiveResponse(q.h, nullptr)) { r.error = "network"; return r; }
    DWORD st = 0, n = sizeof st;
    WinHttpQueryHeaders(q.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &st, &n, nullptr);
    std::wstring loc(4096, L'\0'); n = DWORD(loc.size() * sizeof(wchar_t));
    if (st >= 300 && st < 400 && WinHttpQueryHeaders(q.h, WINHTTP_QUERY_LOCATION, nullptr, &loc[0], &n, nullptr)) next = vcd::narrow(loc.c_str());
    wchar_t ty[128] = L""; n = sizeof ty;
    if (WinHttpQueryHeaders(q.h, WINHTTP_QUERY_CONTENT_TYPE, nullptr, ty, &n, nullptr)) r.type = vcd::narrow(ty);
    for (;;) {
        DWORD av = 0, got = 0;
        if (!WinHttpQueryDataAvailable(q.h, &av)) { r.error = "network"; return r; }
        if (!av) break;
        const size_t at = r.body.size();
        if (at + av > kMaxReply) { r.error = "size"; return r; }
        r.body.resize(at + av);
        if (!WinHttpReadData(q.h, &r.body[at], av, &got)) { r.error = "network"; return r; }
        r.body.resize(at + got);
    }
    r.status = int(st);
#else
    // Declared here so that nothing is needed to build (stable interface of libcurl).
    struct List;
    using Curl = void;
    struct Api {
        Curl* (*init)() = nullptr; int (*setopt)(Curl*, int, ...) = nullptr; int (*perform)(Curl*) = nullptr; int (*getinfo)(Curl*, int, ...) = nullptr;
        void (*cleanup)(Curl*) = nullptr; List* (*append)(List*, const char*) = nullptr; void (*freeAll)(List*) = nullptr;
        bool ok = false;
        Api() {
            void* l = nullptr;
            for (const char* n : {"libcurl.so.4", "libcurl-gnutls.so.4", "libcurl-nss.so.4", "libcurl.so"}) if ((l = dlopen(n, RTLD_NOW | RTLD_LOCAL))) break;
            if (!l) return;
            auto s = [&](const char* n, auto& f) { f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(dlsym(l, n)); return f != nullptr; };
            ok = s("curl_easy_init", init) && s("curl_easy_setopt", setopt) && s("curl_easy_perform", perform) && s("curl_easy_getinfo", getinfo) && s("curl_easy_cleanup", cleanup) && s("curl_slist_append", append) && s("curl_slist_free_all", freeAll);
        }
    };
    static const Api api;
    if (!api.ok) { r.error = "no_curl"; return r; }
    Curl* c = api.init();
    if (!c) { r.error = "network"; return r; }
    List* l = nullptr;
    for (auto& h : headers) l = api.append(l, h.c_str());
    size_t (*write)(char*, size_t, size_t, void*) = [](char* p, size_t a, size_t b, void* o) -> size_t {
        auto* s = static_cast<std::string*>(o);
        if (s->size() + a * b > kMaxReply) return 0;
        s->append(p, a * b);
        return a * b;
    };
    api.setopt(c, 10002, url.c_str());          // CURLOPT_URL
    api.setopt(c, 10018, agent.c_str());        // USERAGENT
    api.setopt(c, 10023, l);                    // HTTPHEADER
    api.setopt(c, 20011, write);                // WRITEFUNCTION
    api.setopt(c, 10001, &r.body);              // WRITEDATA
    api.setopt(c, 52, 0L);                      // FOLLOWLOCATION: checked one by one below
    api.setopt(c, 78, 15L);                     // CONNECTTIMEOUT
    api.setopt(c, 13, 60L);                     // TIMEOUT
    api.setopt(c, 99, 1L);                      // NOSIGNAL
    api.setopt(c, 10102, "");                   // ACCEPT_ENCODING: every one supported
    // An AppImage runs on any distribution: the certificates are not always in the same place.
    for (const char* ca : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt", "/etc/ssl/ca-bundle.pem", "/etc/ssl/cert.pem"})
        if (access(ca, R_OK) == 0) { api.setopt(c, 10065, ca); break; }   // CAINFO
    if (const char* ca = std::getenv("SSL_CERT_FILE")) api.setopt(c, 10065, ca);
    const int e = api.perform(c);
    long code = 0;
    const char* ty = nullptr;
    api.getinfo(c, 0x200000 + 2, &code);        // RESPONSE_CODE
    api.getinfo(c, 0x100000 + 18, &ty);         // CONTENT_TYPE
    if (ty) r.type = ty;
    const char* to = nullptr;
    api.getinfo(c, 0x100000 + 31, &to);         // REDIRECT_URL
    if (to && code >= 300 && code < 400) next = to;
    if (e == 0) r.status = int(code); else { r.error = e == 23 ? "size" : "network"; r.body.clear(); }
    if (l) api.freeAll(l);
    api.cleanup(c);
#endif
    return r;
}

// Redirections (the covers have some): only to the same list of sites, always in https, and
// without the personal token once the site has changed.
inline HttpReply httpsGet(std::string url, const std::string& agent, std::vector<std::string> headers) {
    HttpReply r;
    for (int i = 0; i < 6; ++i) {
        std::string next;
        r = httpsGetOnce(url, agent, headers, next);
        if (next.empty()) return r;
        if (next.rfind("http://", 0) == 0 && !hostAllowed(next)) next = "https://" + next.substr(7);
        const size_t slash = url.find('/', 8);
        if (next[0] == '/') next = url.substr(0, slash) + next;
        if (next.compare(0, std::min(slash, next.size()), url, 0, slash) != 0)
            for (size_t k = headers.size(); k-- > 0;) { if (headers[k].rfind("Authorization:", 0) == 0) headers.erase(headers.begin() + std::ptrdiff_t(k)); }
        url = next;
    }
    r = HttpReply(); r.error = "network";
    return r;
}

} // namespace vcs
