// vinylclean — the "Check" of the page (tools/syscheck.h): runs, gives sane values,
// and its self-test of the cleaning gives the reference value on this machine.
#include "sha1.h"
#include "syscheck.h"
#include <cstdio>
using namespace vc;

int main() {
    int fails = 0;
    auto check = [&](bool ok, const char* what) { std::printf("  [%s] %s\n", ok ? " OK " : "FAIL", what); if (!ok) ++fails; };
    CheckInput in;
    in.rate = 48000;
    in.prm = defaultChainParams();
    in.engineOpen = true; in.outState = "RUNNING"; in.format = "S32_LE"; in.inDev = in.outDev = "hw:1,0";
    in.recDir = "/tmp";
    const std::string j = runChecks(in);
    std::printf("%s\n", j.c_str());
    check(j.front() == '[' && j.back() == ']', "JSON array");
    for (const char* id : {"\"model\"", "\"card\"", "\"bench\"", "\"quality\"", "\"bench96\"", "\"disk\"", "\"helpers\""})
        check(j.find(std::string("\"id\":") + id) != std::string::npos, id);
    const size_t q = j.find("\"id\":\"quality\",\"lvl\":\"");
    check(q != std::string::npos && j.compare(q + 22, 2, "ok") == 0, "self-test of the cleaning: reference value");
    // Requests made by another web site are refused (see originAllowed).
    check(originAllowed("", "pi:8080") && originAllowed("http://192.168.1.5:8080", "192.168.1.5:8080") &&
          originAllowed("http://MyPi.local", "mypi.local:80"), "control page: its own origin accepted");
    check(!originAllowed("http://evil.example", "192.168.1.5:8080") && !originAllowed("null", "192.168.1.5:8080") &&
          !originAllowed("http://192.168.1.5:8080.evil.example", "192.168.1.5:8080"), "control page: other web sites refused");
    std::printf(fails ? "\n%d FAILURE(S)\n" : "\nAll check tests passed.\n", fails);
    return fails ? 1 : 0;
}
