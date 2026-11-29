// Host test: which update archives the Switch downloader applies (retro_rewind_download.cpp).
// g++ -std=c++20 -Iruntime/include runtime/tests/retro_update_plan_tests.cpp -o /tmp/t && /tmp/t
#include "retro_update_plan.h"

#include <cstdio>
#include <string>
#include <vector>

int main() {
    // Code: A until 6.13.0/6.13.1, B in 6.13.3, C in 6.13.4, D in 6.13.5 (the full archive).
    const std::vector<RetroUpdate> builtIn{
        {"6.13.3", "B", "6.13.1", "A"},
        {"6.13.4", "C", "", "B"},
        {"6.13.5", "D", "", "C"},
    };
    // A DriftDroid Builder build made later: 6.14.0 brings new code, 6.14.1 only new files.
    std::vector<RetroUpdate> future = builtIn;
    future.push_back({"6.14.0", "E", "", "D"});
    future.push_back({"6.14.1", "E", "", "E"});

    int failures = 0;
    const auto check = [&](const std::vector<RetroUpdate>& updates, const char* code, const char* version,
                           bool partialOrNone, bool interrupted, bool wantFull, size_t wantFirst, const char* what) {
        const RetroUpdatePlan plan = PlanRetroUpdate(updates, 3, code, version, partialOrNone, interrupted);
        const bool ok = plan.fullArchive == wantFull && plan.firstUpdate == wantFirst;
        std::printf("%s  %s (full=%d first=%zu)\n", ok ? "pass" : "FAIL", what, plan.fullArchive, plan.firstUpdate);
        failures += ok ? 0 : 1;
    };
    // What 1.4.1 does with its own release (full archive is the third update's release).
    check(builtIn, "C", "6.13.4", false, false, false, 2, "6.13.4 pack gets only the 6.13.5 update");
    check(builtIn, "B", "6.13.3", false, false, false, 1, "6.13.3 pack gets 6.13.4 and 6.13.5");
    check(builtIn, "A", "6.13.1", false, false, false, 0, "6.13.1 pack gets all three updates");
    check(builtIn, "A", "6.13.0", false, false, true, 3, "6.13.0 pack downloads in full");
    check(builtIn, "D", "6.13.4", false, false, false, 2, "right code, older version number: newest update only");
    check(builtIn, "D", "6.13.5", false, false, true, 3, "download again over a current pack: full");
    check(builtIn, "", "", true, false, true, 3, "no pack: full");
    check(builtIn, "C", "6.13.4", true, false, true, 3, "an unfinished full download continues in full");
    // A later build: the full archive is still 6.13.5, so the updates after it are needed too.
    check(future, "", "", true, false, true, 3, "future, no pack: full, then the updates after 6.13.5");
    check(future, "D", "6.13.5", false, false, false, 3, "future, 6.13.5 pack: the two newer updates");
    check(future, "C", "6.13.4", false, false, false, 2, "future, 6.13.4 pack: 6.13.5 and the newer ones");
    check(future, "E", "6.14.0", false, false, false, 4, "future, 6.14.0 pack: the files-only 6.14.1");
    check(future, "E", "6.13.5", false, false, false, 3, "future code with a stale version number: from where it arrived");
    check(future, "E", "6.14.1", false, false, true, 3, "future, download again over a current pack: full");
    check(future, "E", "6.14.1", false, true, false, 4, "future, interrupted last update: that update again");
    return failures == 0 ? 0 : 1;
}
