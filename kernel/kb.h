#ifndef OPENOS_KB_H
#define OPENOS_KB_H

#include <stdint.h>

void kb_on_scancode(uint8_t sc);
char kb_getchar(void);
int kb_haschar(void);

// arrow keys arrive as these codes (E0-prefixed scancodes)
#define KEY_UP    1
#define KEY_DOWN  2
#define KEY_LEFT  3
#define KEY_RIGHT 4
// shift variants for the terminal scrollback (E0 + shift). These must never
// collide with real characters: 8 = backspace, 9 = tab, 10 = enter (1.7.2
// used 5..10 and Enter/Backspace/Tab stopped reaching the Shell).
#define KEY_SUP    14   // shift+up:   one line back
#define KEY_SDOWN  15   // shift+down: one line forward
#define KEY_SPGUP  16   // shift+pgup: half a page back
#define KEY_SPGDN  17   // shift+pgdn: half a page forward
#define KEY_SHOME  18   // shift+home: jump to the top
#define KEY_SEND  19   // shift+end:  back to live
#define KEY_START 20   // the Windows/Super key: VXOS Start menu
#define KEY_SWITCH 21  // alt+tab: next window
#define KEY_CLOSE  22  // alt+f4: close the window
#define KEY_PRINT  23  // print screen: save a screenshot

#endif
