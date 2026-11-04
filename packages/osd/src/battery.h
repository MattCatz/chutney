/* batmon: the level every 30 s, /tmp/percBat for MainUI and the apps, the
/* batmon: /tmp/percBat for covers and the apps, the low-battery warning, and
 * the power log, summed per activity into Saves/Common/battery_logs/power.sqlite. */
#ifndef BATTERY_H
#define BATTERY_H

#include <stdbool.h>

void battery_init(void);
void battery_tick(void);
void battery_close(void);    /* writes the open activity's row */
void battery_reload(void);   /* warnAt changed */
int battery_level(void);     /* percent; 500 while charging, as Onion reports it */
bool battery_charging(void);

#endif
