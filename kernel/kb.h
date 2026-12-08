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

// 2.2: keys for the File Explorer and the web renderer. They live at
// 0x80 and up (negative as a char), so text apps that only take
// 32..126 never type them by accident.
#define KEY_CTRL(ch) ((char)(0x80 + ((ch) - 'a')))  // ctrl+a .. ctrl+z
#define KEY_DEL    ((char)0xA0)
#define KEY_F2     ((char)0xA1)  // rename
#define KEY_F5     ((char)0xA2)  // refresh
#define KEY_HOME   ((char)0xA3)
#define KEY_END    ((char)0xA4)
#define KEY_PGUP   ((char)0xA5)
#define KEY_PGDN   ((char)0xA6)

#define KB_SHIFT 1
#define KB_CTRL  2
int kb_mods(void);             // modifier keys held right now (KB_*)

// games: is this key down right now? Set-1 scancodes; arrows and other
// E0 keys are 0x80 + their code.
#define SC_W 0x11
#define SC_A 0x1E
#define SC_S 0x1F
#define SC_D 0x20
#define SC_Q 0x10
#define SC_E 0x12
#define SC_SPACE 0x39
#define SC_SHIFT 0x2A
#define SC_UP    (0x80 | 0x48)
#define SC_DOWN  (0x80 | 0x50)
#define SC_LEFT  (0x80 | 0x4B)
#define SC_RIGHT (0x80 | 0x4D)
int kb_held(int key);

#endif
