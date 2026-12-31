/* SPDX-License-Identifier: MIT */
/* The WiFi module (docs/WIFI.md, docs/spec/wifi.md): one operation at a time, stepped from the main
 * loop. PA14 is held only from an operation to the end of the session or a failure. */
#ifndef OK_APP_WIFI_H
#define OK_APP_WIFI_H

#include <stdbool.h>
#include <stdint.h>

#define WIFI_NETS     20u
#define WIFI_SSID_MAX 32u
#define WIFI_PWD_MAX  63u
#define WIFI_RING     3072u /* 0.26 s of bytes at 115200 */
#define WIFI_LINE     256u  /* AT+WJAP? with the longest values */
#define WIFI_IDLE_MS  30000u /* without a WiFi page */
#define WIFI_RAW_MOST 30u    /* seconds */

#define WIFI_NO_MODULE "no WiFi module"
#define WIFI_HINT      "An X100 has none unless added: docs/UPGRADES.md, section 3."

typedef enum { WIFI_UNKNOWN, WIFI_FOUND, WIFI_ABSENT } wifi_module_t;
/* WOP_OFF: the radio is being switched off */
typedef enum { WOP_NONE, WOP_OPEN, WOP_SCAN, WOP_JOIN, WOP_INFO, WOP_LEAVE, WOP_AUTO, WOP_RAW, WOP_OFF } wifi_op_t;

typedef struct {
    char ssid[WIFI_SSID_MAX + 1];
    int8_t rssi; /* -127: not told */
    bool open;
} wifi_net_t;

typedef struct {
    wifi_net_t net[WIFI_NETS]; /* strongest first */
    uint8_t count;
    bool scanned;
    bool known;      /* what follows was asked for */
    uint8_t status;  /* of AT+WJAP?, 3: joined */
    uint8_t channel;
    int8_t rssi;     /* 0: none */
    int8_t autojoin; /* -1: not known */
    char ssid[WIFI_SSID_MAX + 1], ip[16], security[24];
    char at[40], firmware[40];
    char target[WIFI_SSID_MAX + 1]; /* network chosen or being joined */
    char password[WIFI_PWD_MAX + 1];
    char line[WIFI_LINE];
    uint8_t ring[WIFI_RING];
} wifi_t;

typedef void (*wifi_print_t)(const char *line);

void wifi_init(void);
void wifi_step(uint32_t now);
/* a WiFi page is shown: true keeps the session, false ends it */
void wifi_hold(bool page);
void wifi_stop(void);  /* radio off, then PA14 given back and the session forgotten */
void wifi_abort(void); /* the same at once: for who needs the port or leaves */

wifi_t *wifi_data(void); /* NULL: no session */
/* starts one in the work area, NULL: that is taken. Whoever takes the area next ends the session */
wifi_t *wifi_take(void);

/* each NULL: started, else why not */
const char *wifi_open(void); /* presence, versions and the joined network */
const char *wifi_scan(void);
const char *wifi_join(const char *ssid, const char *password);
const char *wifi_info(void);
const char *wifi_leave(void);
const char *wifi_auto(bool on);
/* seconds: the limit of the answer, 0 for 5 s */
const char *wifi_raw(const char *command, uint32_t seconds, wifi_print_t print);

wifi_module_t wifi_module(void);
wifi_op_t wifi_op(void);      /* running or waiting to run */
bool wifi_busy(void);
const char *wifi_error(void); /* of the last operation, NULL: none */
const char *wifi_status_text(uint32_t status);

#endif
