/* The Realtek RTL8852BE's Wi-Fi driver: what the rest of the kernel sees.
 *
 * The RTL8852BE is a PCI Express 802.11ax card with a Bluetooth half on
 * USB (which this driver leaves alone). This driver brings the Wi-Fi half
 * up and gives the 802.11 station (kernel/net/wifi/, see wifi.h) a radio:
 * a channel to tune, frames to send at a basic rate, and every frame the
 * chip receives, with its signal strength. It knows nothing of networks.
 *
 * It is a port of Linux's rtw89 driver at v6.12, the 8852B's PCI Express
 * paths alone: the chip's power sequences, its efuse, the MAC's set-up
 * and the firmware's download (mac.c, fw.c, pci.c), the baseband and
 * radio tables and the transmit power (phy.c, table.c), the chip's own
 * code (rtw8852b.c: Linux's rtw8852b.c and rtw8852b_common.c) and its
 * calibrations (rfk.c, rfk_table.c), the address tables (cam.c) and the
 * descriptors (core.c). Realtek's functions are kept as they wrote them,
 * through a small layer of Linux's vocabulary (compat.h); where this
 * driver does something differently it says so where it does. What
 * replaces mac80211, Linux's 802.11 layer - the order the chip is
 * brought up in, the station's calls, the task that polls the chip -
 * is main.c, nyrf's own.
 *
 * Left out of the port: power saving, wake-on-WLAN, firmware scan
 * offload, multiple interfaces and channels, block acknowledgement
 * agreements, hardware encryption (the station encrypts), the
 * coexistence engine's dealings with Bluetooth (the antenna stays
 * Wi-Fi's), the dynamic gain, frequency offset and rate tracking that
 * Linux runs every two seconds except the thermal tracking, 40 MHz and
 * wider channels, the regulatory domains other than the world-wide one,
 * and error recovery (a firmware crash stops the radio, logged).
 *
 * The firmware is rtw89/rtw8852b_fw-1.bin from linux-firmware, read from
 * /lib/firmware/rtw89/ at bring-up; its licence is beside it, in
 * LICENCE.rtlwifi-firmware.txt.
 *
 * Copyright(c) 2019-2024  Realtek Corporation
 *
 * Realtek's rtw89 driver is dual-licensed GPL-2.0 OR BSD-3-Clause. The
 * files of this directory that are ported from it (each says so) are used
 * under the BSD-3-Clause terms:
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met:
 *
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of the copyright holder nor the names of its
 *    contributors may be used to endorse or promote products derived from
 *    this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS
 * IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
 * LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
 * NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE. */
#ifndef NYRF_RTW89_H
#define NYRF_RTW89_H

/* Looks for the chip (10ec:b852) and, if it is there, starts the task that
 * brings it up and returns at once: 1 if there is a chip, 0 if not -
 * nothing at all is touched then. Called by the station's wifi_init(). */
int rtw89_probe(void);

/* The shell's wifihw: how far the bring-up got, and the radio's counters. */
int rtw89_cmd_wifihw(int argc, char **argv);

#endif /* NYRF_RTW89_H */
