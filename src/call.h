#pragma once

// sosip --headless --call --account ID --peer sip:... [...]
// Registers first, then dials the peer. Exit 0 iff the call reached
// CALL_EVENT_ESTABLISHED, 1 on registration/call failure or timeout,
// 2 on bad args. The password is loaded via AccountStore only and is
// never printed.
int run_headless_call(int argc, char *argv[]);
