#include <cstdio>
#include <cstring>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <re.h>
#include "baresip.h"
#include "account_cli.h"
#include "audio/devices.h"
#include "call.h"
#include "headless.h"
#include "register.h"
#include "support/version.h"
#include "ui/window.h"

int main(int argc, char *argv[]) {
    if (argc > 1 && std::strcmp(argv[1], "--headless") == 0) {
        if (argc > 2 && std::strcmp(argv[2], "--register") == 0)
            return run_register(argc - 3, argv + 3);
        if (argc > 2 && std::strcmp(argv[2], "--call") == 0)
            return run_headless_call(argc - 3, argv + 3);
        return run_headless(argc - 2, argv + 2);
    }
    if (argc > 1 && std::strcmp(argv[1], "--account") == 0)
        return run_account_cli(argc - 2, argv + 2);
    if (argc > 1 && std::strcmp(argv[1], "--list-devices") == 0)
        return sosip::run_list_devices(argc - 2, argv + 2);

    if (argc == 1) {
        // sosip.exe is a console program so the CLI modes print normally.
        // Started from Explorer it gets a console of its own: hide it (the
        // window logs to %APPDATA%\sosip\sosip.log). Started from a
        // terminal, the console is shared and stays.
        DWORD processes[2];
        if (GetConsoleProcessList(processes, 2) == 1)
            FreeConsole();
        return run_window();
    }
    if (std::strcmp(argv[1], "--version") != 0) {
        std::fprintf(stderr, "error: unknown argument: %s\n", argv[1]);
        std::fprintf(stderr,
            "usage: sosip [--version | --list-devices | --headless ... | --account ...]\n");
        return 2;
    }
    // baresip_version() returns the BARESIP_VERSION macro and needs no
    // baresip/re initialisation, so the --version path only proves build
    // and linking. No SIP, no devices, no listeners.
    std::printf("sosip %s\nbaresip %s\n", SOSIP_VERSION_LINE, baresip_version());
    return 0;
}
