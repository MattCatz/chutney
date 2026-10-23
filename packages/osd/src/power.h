/* The power button: a press sleeps or wakes (the suspend service), held
 * half a second it powers off, held five seconds it powers off regardless. */
#ifndef POWER_H
#define POWER_H

#include "input.h"

void power_event(const gs_key *key);
void power_activity(void);   /* any key: the idle timer restarts */
void power_tick(void);
bool power_suspended(void);

#endif
