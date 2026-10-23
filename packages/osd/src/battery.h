/* batmon: the level every 30 s, /tmp/percBat for MainUI and the apps, the
 * battery log for the activity tracker, the low-battery warning. */
#ifndef BATTERY_H
#define BATTERY_H

#include <stdbool.h>

void battery_init(void);
void battery_tick(void);
void battery_reload(void);   /* warnAt changed */
int battery_level(void);     /* percent; 500 while charging, as Onion reports it */
bool battery_charging(void);

#endif
