#include <sys/prctl.h>
#include <unistd.h>

// Loaded only in native cases expected to trap. Linux can pipe even a zero-limit
// core to a crash reporter. Opt out after exec, leaving signal delivery intact.
__attribute__((constructor)) static void disable_expected_core_dump() {
    if (prctl(PR_SET_DUMPABLE, 0L) != 0)
        _exit(125);
}
