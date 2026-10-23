/* The buttons, straight from /dev/input/event0 with Onion's key codes;
 * repeats are the kernel's autorepeat. */
#ifndef GS_INPUT_H
#define GS_INPUT_H

#include <linux/input-event-codes.h>
#include <stdbool.h>

#define GS_BTN_UP KEY_UP
#define GS_BTN_DOWN KEY_DOWN
#define GS_BTN_LEFT KEY_LEFT
#define GS_BTN_RIGHT KEY_RIGHT
#define GS_BTN_A KEY_SPACE
#define GS_BTN_B KEY_LEFTCTRL
#define GS_BTN_X KEY_LEFTSHIFT
#define GS_BTN_Y KEY_LEFTALT
#define GS_BTN_L1 KEY_E
#define GS_BTN_R1 KEY_T
#define GS_BTN_L2 KEY_TAB
#define GS_BTN_R2 KEY_BACKSPACE
#define GS_BTN_SELECT KEY_RIGHTCTRL
#define GS_BTN_START KEY_ENTER
#define GS_BTN_MENU KEY_ESC
#define GS_BTN_POWER KEY_POWER
#define GS_BTN_VOLUME_UP KEY_VOLUMEUP
#define GS_BTN_VOLUME_DOWN KEY_VOLUMEDOWN

enum { KEY_RELEASED = 0, KEY_PRESSED = 1, KEY_REPEAT = 2 };

typedef struct {
    int code;
    int value;
} gs_key;

bool input_open(void);
int input_fd(void);
/* the next key event, if one is pending */
bool input_next(gs_key *key);
/* the button's last value */
int input_state(int code);
bool input_other_held(int code);
/* a key event for the other readers of the device; it is skipped when it
 * comes back here */
void input_inject(int code, int value);
void input_close(void);

#endif
