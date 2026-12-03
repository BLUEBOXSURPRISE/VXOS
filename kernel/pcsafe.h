#ifndef VXOS_PCSAFE_H
#define VXOS_PCSAFE_H

#include <stdint.h>
#include "term.h"

// PCsafe, the built-in antivirus. It works by RULES, not by hunting:
// every official VXOS program's SHA-256 fingerprint is baked into the
// kernel at build time (tools/mkrules.py). A program (.js / .app) whose
// fingerprint matches no rule is not official -- PCsafe kills it: the
// file is zeroed, deleted and the deletion saved to the drive.
//
// PCsafe checks a program every time it is about to run, right after
// anything is downloaded, and sweeps the whole disk at boot.

int  pcsafe_is_program(const char *path);  // .js or .app
int  pcsafe_guard(const char *path);       // 1 = official, may run;
                                           // 0 = killed (or missing)
int  pcsafe_scan(void);                    // sweep every file: kills
int  pcsafe_rule_count(void);
int  pcsafe_take_alert(void);              // 1 once after a kill (desktop
                                           // pops the PCsafe window)

void pcsafe_app_open(struct console *con);
void pcsafe_app_input(struct console *con, char c);
void pcsafe_app_repaint(struct console *con);

#endif
