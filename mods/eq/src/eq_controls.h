#ifndef EQ_CONTROLS_H
#define EQ_CONTROLS_H

#include <windows.h>

#define EQ_MOD_PATH L"\\Flash2\\automation\\mods\\eq\\"

int eq_mod_removed(void);
void eq_controls_start(void);
void eq_controls_service(void);
void eq_controls_flush(void);
void eq_controls_wait(DWORD milliseconds);
void eq_controls_set_idle(int idle);
void eq_controls_mode(int attached);
unsigned eq_controls_snapshot(void);
int eq_controls_enabled(void);

#endif
