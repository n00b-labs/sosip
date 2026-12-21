#include <cstdio>

#include <re.h>
#include "baresip.h"
#include "support/version.h"

int main() {
    // baresip_version() returns the BARESIP_VERSION macro and needs no
    // baresip/re initialisation, so this program only proves build and
    // linking. No SIP, no devices, no listeners.
    std::printf("sosip %s\nbaresip %s\n", SOSIP_VERSION, baresip_version());
    return 0;
}
