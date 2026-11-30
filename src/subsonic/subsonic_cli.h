/**
 * @file subsonic_cli.h
 * @brief Non-interactive `kew subsonic ...` commands (no UI, no pid file).
 */
#ifndef SUBSONIC_CLI_H
#define SUBSONIC_CLI_H

// Returns -1 if argv is not a subsonic command, else the process exit code.
// Caller should exit(process) when return != -1.
int subsonic_cli_main(int argc, char *argv[]);

#endif
