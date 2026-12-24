/* Wi-Fi on the desktop: the top bar's icon, its menu, and the dialog that
 * asks for a password. See wifi_menu.c. desktop.c calls the first five;
 * Settings (app_settings.c) the rest. */
#ifndef NYRF_GUI_WIFI_MENU_H
#define NYRF_GUI_WIFI_MENU_H

#include "priv.h"

#include <kernel/wifi.h>

/* The icon, its right edge at right, centred on cy: the width it took (0
 * without a radio - then nothing is drawn). */
int      wifi_menu_icon(canvas_t *c, int right, int cy);
void     wifi_menu_paint(canvas_t *c);
int      wifi_menu_mouse(int x, int y, uint8_t buttons, uint8_t down, uint8_t up); /* 1 if it was the menu's */
int      wifi_menu_key(const input_event_t *ev);
uint64_t wifi_menu_tick(uint64_t now); /* ms until it wants to be asked again */
int      wifi_menu_open(void);         /* the menu, or the dialog, is up */

/* Joining a network as a click asks: at once if it is open or remembered,
 * else through the password dialog. "Other Network..." is the dialog with
 * the name to fill in too. */
void wifi_menu_choose(const wifi_network_t *n);
void wifi_menu_other(void);

/* The fan of arcs: lit of 0-3 lit, its point at (cx, bottom); a padlock
 * at (x, y), 9 by 11; the Settings sidebar's badge, size square. */
void wifi_glyph(canvas_t *c, int cx, int bottom, int size, int lit, uint32_t ink);
void wifi_lock(canvas_t *c, int x, int y, uint32_t ink);
void wifi_badge(canvas_t *c, int x, int y, int size);
/* 0-3 arcs for a signal in dBm. */
int  wifi_arcs(int rssi);

/* Settings, open at its Wi-Fi page (app_settings.c). */
void settings_open_wifi(void);

#endif /* NYRF_GUI_WIFI_MENU_H */
