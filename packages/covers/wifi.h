/* Wi-Fi through wpa_supplicant's control socket (the s6 wpa_supplicant
 * service's, on /appconfigs/wpa_supplicant.conf) */
#ifndef WIFI_H
#define WIFI_H

#include <stdbool.h>
#include <stddef.h>

#define WIFI_MAX 24

typedef struct {
    char essid[136];       /* as wpa_supplicant prints it, escaped: how networks are matched */
    char ssid[33];         /* the raw bytes, for showing */
    int ssid_len;
    int signal;            /* dBm */
    bool secured;          /* WPA/WPA2/WPA3 personal: needs a password */
    bool supported;        /* not WEP or enterprise */
    bool saved;
} wifi_net_t;

typedef struct {
    char state[32];        /* wpa_state, "" when wpa_supplicant does not answer */
    char essid[136];
    char ip[16];
} wifi_status_t;

void wifi_status(wifi_status_t *st);
void wifi_scan(void);
/* The networks in range, strongest first, one per SSID */
int wifi_networks(wifi_net_t *out, int max);
/* password NULL: the saved entry as it is */
bool wifi_connect(const wifi_net_t *n, const char *password);
bool wifi_forget(const wifi_net_t *n);
/* wpa_supplicant gave up on the network for now: a wrong password, mostly */
bool wifi_refused(const char *essid);
/* udhcpc asks for a lease at once rather than at its next retry */
void wifi_renew(void);

#endif
