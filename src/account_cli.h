#pragma once

// sosip --account add|list|remove. Exit 0 on success, 1 on store/IO
// errors, 2 on bad arguments. Passwords are read from stdin only.
int run_account_cli(int argc, char *argv[]);
