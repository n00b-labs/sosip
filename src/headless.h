#pragma once

// Headless loopback mode (--headless). Returns a process exit code:
// 0 when a call reached ESTABLISHED, non-zero otherwise, 2 on bad args.
int run_headless(int argc, char *argv[]);
