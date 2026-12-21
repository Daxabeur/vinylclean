// vinylclean — the "Check" of the page (tools/syscheck.h): runs, gives sane values,
// and its self-test of the cleaning gives the reference value on this machine.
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
    std::printf(fails ? "\n%d FAILURE(S)\n" : "\nAll check tests passed.\n", fails);
    return fails ? 1 : 0;
}
