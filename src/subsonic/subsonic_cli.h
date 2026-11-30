/**
 * @file subsonic_cli.h
 * @brief Non-interactive `kew subsonic ...` commands (no UI, no pid file).
 * play rewrites argv to `play <cached-file>` and returns -1 so normal
 * startup plays it.
 */
#ifndef SUBSONIC_CLI_H
#define SUBSONIC_CLI_H

// Returns -1 if argv is not a subsonic command OR if play/album succeeded and
// argv was rewritten to `play <cached...>` (caller continues normal startup
// with the new argv). Else the exit code.
int subsonic_cli_main(int *argc, char ***argv);

#endif
