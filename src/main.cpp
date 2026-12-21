#include <cstdio>
#include <cstring>

#include <re.h>
#include "baresip.h"
#include "headless.h"
#include "support/version.h"

int main(int argc, char *argv[]) {
    if (argc > 1 && std::strcmp(argv[1], "--headless") == 0)
        return run_headless(argc - 2, argv + 2);

    if (argc > 1 && std::strcmp(argv[1], "--version") != 0) {
        std::fprintf(stderr, "error: unknown argument: %s\n", argv[1]);
        std::fprintf(stderr,
            "usage: sosip [--version | --headless ...]\n");
        return 2;
    }
    // baresip_version() returns the BARESIP_VERSION macro and needs no
    // baresip/re initialisation, so the no-argument / --version path only
    // proves build and linking. No SIP, no devices, no listeners.
    std::printf("sosip %s\nbaresip %s\n", SOSIP_VERSION, baresip_version());
    return 0;
}
