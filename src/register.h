#pragma once

// sosip --headless --register ...  Exit 0 on BEVENT_REGISTER_OK, 1 on
// first BEVENT_REGISTER_FAIL / timeout / init error, 2 on bad args.
// Passwords are read from stdin only (or from a DPAPI-protected store).
int run_register(int argc, char *argv[]);
