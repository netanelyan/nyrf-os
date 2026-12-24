/* The RTL8852BE's driver: the bring-up, the station's radio, and the task
 * that polls the chip.
 *
 * This is the part of the driver that is not Realtek's. Linux brings an
 * rtw89 chip up in two halves - the PCI probe (rtw89_pci_probe: the rings,
 * then rtw89_chip_info_setup's chip version, firmware, efuse and power
 * tables) and, when the interface comes up, mac80211's calls (start:
 * rtw89_core_start; add_interface; configure_filter; the channel) - and
 * that is the order here, each step a call into the ported code, each
 * step a line in the log. Then the station's calls (wifi.h) become what
 * mac80211 does for a station in Linux:
 *
 *   set_channel  rtw89_set_channel() for a 20 MHz channel; the first one
 *                while not joined is the start of a scan, for which
 *                Linux's sw_scan_start notifies the calibrations.
 *   set_bssid    a BSSID: the end of the scan, the BSSID into the address
 *                tables, the peer added - rtw89_core_sta_add(), whose
 *                calibrations on the channel (RX DCK, IQK, TSSI, DPK) run
 *                here - and the receive filter narrowed to it. An AID:
 *                rtw89_core_sta_assoc(), with rate adaptation for the
 *                legacy rates. All zeros: rtw89_core_sta_disconnect(), and
 *                the filter open again.
 *   tx           a frame as mac80211's rtw89_core_tx_update_desc_info()
 *                describes it: management frames (and null data) on the
 *                management queue at the lowest rate of the band, with the
 *                chip's sequence numbers; data on its access category's
 *                queue, at the rates the firmware's rate adaptation picks.
 *   power        rtw89_core_stop() and start, the interface with it.
 *
 * No interrupts: one task polls the receive ring, the release reports and
 * the chip's error status every millisecond, does Linux's two-second
 * thermal tracking, and hands received frames to the station outside the
 * driver's lock (the station may well send from inside wifi_rx()).
 *
 * Before attaching, the driver listens for two seconds each on channels
 * 1, 6 and 11 (sending one probe request on each, which any scan would)
 * and on 36, and logs what it heard: one boot log says whether the radio
 * receives, whether it sends (the probe request's release report, and the
 * probe responses addressed to it, which the chip acknowledged), and how
 * strong the networks around are.
 *
 * If any step fails it says which and why, and the chip is stopped: its
 * DMA off, its power off, bus mastering off, its memory freed, and the
 * station never told of it.
 *
 * Original code: Copyright(c) 2019-2024 Realtek Corporation, whose order
 * of calls this follows (core.c, mac80211.c, pci.c of Linux v6.12), under
 * the BSD-3-Clause terms in rtw89.h. This file itself is nyrf's. */

#include <kernel/bootlog.h>
#include <kernel/cpu.h>
#include <kernel/disk.h>
#include <kernel/fmt.h>
#include <kernel/heap.h>
#include <kernel/nysh.h>
#include <kernel/pci.h>
#include <kernel/sched.h>
#include <kernel/string.h>
#include <kernel/terminal.h>
#include <kernel/timer.h>
#include <kernel/vfs.h>
#include <kernel/vmm.h>
#include <kernel/wifi.h>

#include "core.h"
#include "rtw89.h"

#define RTW89_FW_PATH  "/lib/firmware/rtw89/rtw8852b_fw-1.bin"
#define RTW89_BAR      2
#define RTW89_BAR_MAP  0x100000 /* BAR2's size on the RTL8852BE */

struct rtw89_dev rtw89_the_dev;
u32 rtw89_debug_mask;

/* -- the Linux vocabulary's runtime (compat.h) ---------------------------------------------- */

void *rtw89_kmalloc(size_t size, int zero)
{
    /* (the parentheses: heap.h's functions, not compat.h's macros) */
    return zero ? (kzalloc)(size) : (kmalloc)(size);
}

void rtw89_kfree(const void *p)
{
    if (p)
        (kfree)((void *)p);
}

u64 rtw89_now_ns(void)
{
    return timer_now_ns();
}

u64 rtw89_now_us(void)
{
    return timer_now_ns() / 1000;
}

u32 rtw89_now_ms(void)
{
    return (u32)(timer_now_ns() / 1000000);
}

void rtw89_udelay(u32 us)
{
    const u64 until = timer_now_ns() + (u64)us * 1000;

    while (timer_now_ns() < until)
        cpu_relax();
}

void rtw89_msleep(u32 ms)
{
    /* one tick more than asked: a sleep may start just before a tick */
    sched_sleep(timer_ms_to_ticks(ms) + 1);
}

void rtw89_fsleep(u32 us)
{
    if (us < 1000)
        rtw89_udelay(us);
    else
        rtw89_msleep((us + 999) / 1000);
}

/* Linux's socket buffer, for the firmware's commands: one allocation,
 * the buffer just after the header. */
struct sk_buff *dev_alloc_skb(u32 size)
{
    struct sk_buff *skb = kzalloc(sizeof(*skb) + size + 64, GFP_KERNEL);

    if (!skb)
        return NULL;
    skb->head = (u8 *)(skb + 1);
    skb->data = skb->head;
    skb->len = 0;
    skb->size = size + 64;
    return skb;
}

void dev_kfree_skb_any(struct sk_buff *skb)
{
    kfree(skb);
}

static u8  skb_spill[4096];
static int skb_spill_logged;

/* Where Linux would stop the kernel (skb_over_panic), this logs once and
 * hands out a buffer that goes nowhere: the command is wrong, but nothing
 * is written past the end of the buffer. */
void *skb_put(struct sk_buff *skb, u32 len)
{
    u8 *tail = skb->data + skb->len;

    if (tail + len > skb->head + skb->size) {
        if (!skb_spill_logged++)
            klog("[rtw89] error: a firmware command overran its buffer (%u + %u bytes)\n", skb->len, len);
        return skb_spill;
    }
    skb->len += len;
    return tail;
}

void *skb_push(struct sk_buff *skb, u32 len)
{
    if (skb->data - len < skb->head) {
        if (!skb_spill_logged++)
            klog("[rtw89] error: a firmware command's header did not fit in front of it\n");
        return skb_spill;
    }
    skb->data -= len;
    skb->len += len;
    return skb->data;
}

void *skb_pull(struct sk_buff *skb, u32 len)
{
    if (len > skb->len)
        len = skb->len;
    skb->data += len;
    skb->len -= len;
    return skb->data;
}

void skb_reserve(struct sk_buff *skb, u32 len)
{
    if (skb->data + len <= skb->head + skb->size)
        skb->data += len;
}

void skb_trim(struct sk_buff *skb, u32 len)
{
    if (len < skb->len)
        skb->len = len;
}

/* -- the state, for the log and for wifihw ------------------------------------------------ */

enum nyrf_stage {
    STAGE_NONE,     /* no chip */
    STAGE_PCI,      /* found, being woken */
    STAGE_RINGS,
    STAGE_CHIP,     /* chip version */
    STAGE_FIRMWARE, /* the file */
    STAGE_EFUSE,    /* first power on and firmware download; the efuse */
    STAGE_MAC,      /* the second, and the MAC */
    STAGE_BB_RF,
    STAGE_CAL,
    STAGE_VIF,
    STAGE_CHANNEL,
    STAGE_LISTEN,
    STAGE_ATTACHED,
};

static const char *const stage_names[] = {
    "no chip", "PCI", "DMA rings", "chip version", "firmware file", "efuse", "MAC", "baseband and radio",
    "calibration", "interface", "channel", "listening", "attached",
};

static const pci_dev_t *pdev;
static u64      bar_phys;
static int      stage;
static int      failed;          /* bring-up stopped, or the chip stopped later */
static char     fail_why[120];
static int      radio_on;        /* the MAC is up and the rings running */
static int      attached;
static wifi_radio_t radio;
static u8      *fw_file;
static u64      fw_file_len;
static u64      attached_at_ns;

/* the peer: none, joining (a BSSID), associated (an AID) */
static int      have_bssid;
static int      sta_added;
static int      associated;
static u8       home_band, home_ch; /* the joined BSS's channel */
static u16      tx_seq; /* for data frames that come without one */

static struct {
    u64 frames, mgmt, beacons, probe_resp, data, ctrl;
    u64 crc, icv, runt, queued_drop, nomem, delivered;
    int strongest;
} rxs;

static struct {
    u64 sent, refused;
    u32 logged, status_logged;
    u16 fc[RTW89_TXCH_NUM][RTW89_NYRF_TXWD_NUM];
} txs;

/* What one listening window heard. */
#define LISTEN_BSSIDS 32
static struct {
    int on;
    u32 frames, beacons, probe_resp_to_us, probe_resp_retry, crc, ppdu;
    int strongest;
    u8  strongest_bssid[ETH_ALEN];
    u8  bssid[LISTEN_BSSIDS][ETH_ALEN];
    int n_bssid;
} listen;

/* -- the lock: the chip is the poll task's and the station's ---------------------------- */

static volatile u32 lock_owner; /* a task id + 1 */
static int      lock_depth;
static waitq_t  lock_wq;

static void rtw_lock(void)
{
    const u32 me = sched_current_id() + 1;
    const u64 flags = irq_save();

    while (lock_depth > 0 && lock_owner != me)
        sched_wait(&lock_wq, 0);
    lock_owner = me;
    lock_depth++;
    irq_restore(flags);
}

static void rtw_unlock(void)
{
    const u64 flags = irq_save();
    const int free = --lock_depth == 0;

    if (free)
        lock_owner = 0;
    irq_restore(flags);
    if (free)
        sched_wake_all(&lock_wq);
}

/* -- received frames, to the station ------------------------------------------------------ */

#define RXQ_NUM 128

struct rx_item {
    u32 len;
    int rssi;
    u8  band;
    u8  channel;
    u8  data[];
};

static struct rx_item *rxq[RXQ_NUM];
static u32 rxq_head, rxq_tail; /* under the lock */

static const char *mgmt_name(u16 fc)
{
    static const char *const names[16] = {
        "association request", "association response", "reassociation request", "reassociation response",
        "probe request", "probe response", "timing advertisement", "management 7",
        "beacon", "ATIM", "disassociation", "authentication",
        "deauthentication", "action", "action (no ack)", "management 15",
    };
    const u8 type = (fc >> 2) & 3;

    if (type == 0)
        return names[(fc >> 4) & 0xf];
    if (type == 1)
        return "control";
    if (type == 2)
        return ((fc >> 4) & 0xf) == 4 || ((fc >> 4) & 0xf) == 12 ? "null data" : "data";
    return "extension";
}

/* From core.c, for every frame the chip received (its FCS still on), with
 * the signal strength of its PPDU when that came. Counted; handed on when
 * the station is there. */
void rtw89_nyrf_rx_frame(struct rtw89_dev *rtwdev, const struct rtw89_rx_desc_info *desc, const u8 *data,
                         u32 len, int rssi)
{
    struct rx_item *it;
    u16 fc;
    u8 type, subtype;

    if (desc->crc32_err) {
        rxs.crc++;
        listen.crc++;
        return;
    }
    if (desc->icv_err) {
        rxs.icv++;
        return;
    }
    if (len < 10 + 4) {
        rxs.runt++;
        return;
    }
    len -= 4; /* the FCS: the chip appends it (B_AX_APPEND_FCS) */

    fc = data[0] | data[1] << 8;
    type = (fc >> 2) & 3;
    subtype = (fc >> 4) & 0xf;
    if (!rxs.frames)
        klog("[rtw89] first frame received: %s, %u bytes, %d dBm, on channel %u\n", mgmt_name(fc), len, rssi,
             rtwdev->chan.channel);
    rxs.frames++;
    if (type == 0) {
        rxs.mgmt++;
        rxs.beacons += subtype == 8;
        rxs.probe_resp += subtype == 5;
    } else if (type == 1) {
        rxs.ctrl++;
    } else if (type == 2) {
        rxs.data++;
    }
    if (rssi && (rxs.strongest == 0 || rssi > rxs.strongest))
        rxs.strongest = rssi;

    if (listen.on) {
        listen.frames++;
        if (type == 0 && (subtype == 8 || subtype == 5) && len >= 24) {
            const u8 *bssid = data + 16;
            int i;

            listen.beacons += subtype == 8;
            if (subtype == 5 && ether_addr_equal(data + 4, rtwdev->vif.mac_addr)) {
                listen.probe_resp_to_us++;
                listen.probe_resp_retry += !!(fc & 0x0800);
            }
            for (i = 0; i < listen.n_bssid; i++)
                if (ether_addr_equal(listen.bssid[i], bssid))
                    break;
            if (i == listen.n_bssid && i < LISTEN_BSSIDS)
                ether_addr_copy(listen.bssid[listen.n_bssid++], bssid);
            if (rssi && (listen.strongest == 0 || rssi > listen.strongest)) {
                listen.strongest = rssi;
                ether_addr_copy(listen.strongest_bssid, bssid);
            }
        }
    }

    if (!attached)
        return;
    if ((rxq_head + 1) % RXQ_NUM == rxq_tail) {
        rxs.queued_drop++;
        return;
    }
    it = kmalloc(sizeof(*it) + len, GFP_KERNEL);
    if (!it) {
        rxs.nomem++;
        return;
    }
    it->len = len;
    it->rssi = rssi;
    it->band = rtwdev->chan.band_type == RTW89_BAND_5G ? WIFI_BAND_5G : WIFI_BAND_2G;
    it->channel = rtwdev->chan.channel;
    memcpy(it->data, data, len);
    rxq[rxq_head] = it;
    rxq_head = (rxq_head + 1) % RXQ_NUM;
}

/* The queue to the station, outside the lock. */
static void rx_deliver(void)
{
    for (;;) {
        struct rx_item *it = NULL;

        rtw_lock();
        if (rxq_tail != rxq_head) {
            it = rxq[rxq_tail];
            rxq[rxq_tail] = NULL;
            rxq_tail = (rxq_tail + 1) % RXQ_NUM;
        }
        rtw_unlock();
        if (!it)
            return;
        if (attached)
            wifi_rx(&radio, it->data, it->len, it->rssi, it->band, it->channel);
        rxs.delivered++;
        kfree(it);
    }
}

static void rx_drop_queue(void)
{
    while (rxq_tail != rxq_head) {
        kfree(rxq[rxq_tail]);
        rxq[rxq_tail] = NULL;
        rxq_tail = (rxq_tail + 1) % RXQ_NUM;
    }
}

/* From pci.c, for each frame's release report. The first few are logged. */
void rtw89_nyrf_tx_status(struct rtw89_dev *rtwdev, u32 txch, u16 seq, u8 tx_status)
{
    static const char *const names[] = {"done", "retry limit reached", "lifetime expired", "MAC ID dropped"};

    (void)rtwdev;
    if (txs.status_logged < 8) {
        txs.status_logged++;
        klog("[rtw89] tx status: %s on queue %u, page %u: %s\n",
             txch < RTW89_TXCH_NUM && seq < RTW89_NYRF_TXWD_NUM ? mgmt_name(txs.fc[txch][seq]) : "?", txch, seq,
             tx_status < 4 ? names[tx_status] : "unknown");
    }
}

/* -- calibrations' lines in the log (from rtw8852b.c) ---------------------------------------- */

void rtw89_nyrf_rfk_done(struct rtw89_dev *rtwdev, enum rtw89_nyrf_rfk which, u64 start_us)
{
    const u64 ms = (rtw89_now_us() - start_us) / 1000;
    const struct rtw89_dack_info *dack = &rtwdev->dack;
    const struct rtw89_iqk_info *iqk = &rtwdev->iqk;
    const struct rtw89_dpk_info *dpk = &rtwdev->dpk;
    u8 a, b;

    switch (which) {
    case RTW89_NYRF_RFK_RCK:
        klog("[rtw89] calibration RCK (resistor-capacitor): %llu ms\n", ms);
        break;
    case RTW89_NYRF_RFK_DACK:
        klog("[rtw89] calibration DACK (transmit DACs): %s in %llu ms; timeouts ADDCK %u/%u, DADCK %u/%u, "
             "MSBK %u/%u\n",
             dack->dack_done ? "done" : "NOT done", ms, dack->addck_timeout[0], dack->addck_timeout[1],
             dack->dadck_timeout[0], dack->dadck_timeout[1], dack->msbk_timeout[0], dack->msbk_timeout[1]);
        break;
    case RTW89_NYRF_RFK_RX_DCK:
        klog("[rtw89] calibration RX DCK (receive DC offset): %llu ms, on channel %u\n", ms,
             rtwdev->chan.channel);
        break;
    case RTW89_NYRF_RFK_IQK:
        a = iqk->iqk_table_idx[RF_PATH_A];
        b = iqk->iqk_table_idx[RF_PATH_B];
        klog("[rtw89] calibration IQK (I/Q imbalance): %llu ms; failures so far %u; path A: LOK %s, TX %s, RX %s; "
             "path B: LOK %s, TX %s, RX %s\n",
             ms, iqk->iqk_fail_cnt, iqk->lok_cor_fail[a][RF_PATH_A] || iqk->lok_fin_fail[a][RF_PATH_A] ? "fail" : "ok",
             iqk->iqk_tx_fail[a][RF_PATH_A] ? "fail" : "ok", iqk->iqk_rx_fail[a][RF_PATH_A] ? "fail" : "ok",
             iqk->lok_cor_fail[b][RF_PATH_B] || iqk->lok_fin_fail[b][RF_PATH_B] ? "fail" : "ok",
             iqk->iqk_tx_fail[b][RF_PATH_B] ? "fail" : "ok", iqk->iqk_rx_fail[b][RF_PATH_B] ? "fail" : "ok");
        break;
    case RTW89_NYRF_RFK_TSSI:
        klog("[rtw89] calibration TSSI (transmit power loop): %llu ms; TSSI mode A %u, B %u\n", ms,
             rtwdev->is_tssi_mode[RF_PATH_A], rtwdev->is_tssi_mode[RF_PATH_B]);
        break;
    case RTW89_NYRF_RFK_DPK:
        a = dpk->cur_idx[RF_PATH_A];
        b = dpk->cur_idx[RF_PATH_B];
        klog("[rtw89] calibration DPK (predistortion): %llu ms; path A %s, path B %s\n", ms,
             dpk->bp[RF_PATH_A][a].path_ok ? "ok" : "not ok", dpk->bp[RF_PATH_B][b].path_ok ? "ok" : "not ok");
        break;
    }
}

/* -- bring-up, after Linux's probe ------------------------------------------------------------ */

static int fail(const char *why, int err)
{
    ksnprintf(fail_why, sizeof(fail_why), "%s (%d)", why, err);
    klog("[rtw89] bring-up stopped at %s: %s (error %d)\n", stage_names[stage], why, err);
    failed = 1;
    return err ? err : -EIO;
}

/* Linux's rtw89_read_chip_ver(). */
static void read_chip_ver(struct rtw89_dev *rtwdev)
{
    u8 val = 0;
    int ret;

    rtwdev->hal.cv = rtw89_read32_mask(rtwdev, R_AX_SYS_CFG1, B_AX_CHIP_VER_MASK);
    ret = rtw89_mac_read_xtal_si(rtwdev, XTAL_SI_CV, &val);
    if (!ret)
        rtwdev->hal.acv = u8_get_bits(val, XTAL_SI_ACV_MASK);
    klog("[rtw89] chip: RTL8852B, version %u (cut %c), analogue version %u%s\n", rtwdev->hal.cv,
         'A' + rtwdev->hal.cv, rtwdev->hal.acv, ret ? " (crystal SI not answering)" : "");
}

/* Linux's rtw89_chip_efuse_info_setup(), with rtw89_core_setup_phycap():
 * the first power-on, which loads the firmware, and the chip's efuse. */
static int efuse_info_setup(struct rtw89_dev *rtwdev)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    struct rtw89_efuse *efuse = &rtwdev->efuse;
    int ret;

    ret = rtw89_mac_partial_init(rtwdev, false);
    if (ret)
        return fail("first power-on and firmware download failed", ret);

    ret = mac->parse_efuse_map(rtwdev);
    if (ret)
        return fail("the efuse could not be read", ret);
    ret = mac->parse_phycap_map(rtwdev);
    if (ret)
        return fail("the efuse's PHY capabilities could not be read", ret);
    ret = rtw89_mac_setup_phycap(rtwdev);
    if (ret)
        return fail("the firmware did not report the PHY capabilities", ret);

    rtwdev->hal.support_cckpd = !(rtwdev->hal.cv <= CHIP_CAV);
    rtwdev->hal.support_igi = false;

    klog("[rtw89] efuse: MAC %02x:%02x:%02x:%02x:%02x:%02x, RFE type %u, crystal cap %02x, country %c%c, %s\n",
         efuse->addr[0], efuse->addr[1], efuse->addr[2], efuse->addr[3], efuse->addr[4], efuse->addr[5],
         efuse->rfe_type, efuse->xtal_cap, efuse->country_code[0] ? efuse->country_code[0] : '-',
         efuse->country_code[1] ? efuse->country_code[1] : '-',
         efuse->valid ? "valid" : "NOT valid");
    klog("[rtw89] power calibration in efuse: %s; thermal trim %s, PA bias trim %s; antennas TX %u RX %u\n",
         efuse->power_k_valid ? "yes" : "no", rtwdev->pwr_trim.pg_thermal_trim ? "yes" : "no",
         rtwdev->pwr_trim.pg_pa_bias_trim ? "yes" : "no", rtwdev->hal.tx_nss, rtwdev->hal.rx_nss);

    rtw89_mac_pwr_off(rtwdev);
    return 0;
}

/* Linux's rfkill: GPIO 9, which a laptop may wire to a switch. Logged; a
 * blocked radio is still brought up, since some machines leave the line
 * floating, and the log is then the place to look. */
static void rfkill_check(struct rtw89_dev *rtwdev)
{
    const struct rtw89_rfkill_regs *regs = rtwdev->chip->rfkill_init;
    const struct rtw89_reg_def *reg = &rtwdev->chip->rfkill_get;
    bool blocked;

    rtw89_write16_mask(rtwdev, regs->pinmux.addr, regs->pinmux.mask, regs->pinmux.data);
    rtw89_write16_mask(rtwdev, regs->mode.addr, regs->mode.mask, regs->mode.data);
    blocked = !rtw89_read8_mask(rtwdev, reg->addr, reg->mask);
    klog("[rtw89] rfkill (GPIO 9): %s\n", blocked ? "BLOCKED - the radio switch may be off" : "not blocked");
}

/* Linux's rtw89_chip_reset_bb_rf(). */
static int reset_bb_rf(struct rtw89_dev *rtwdev)
{
    int ret;

    ret = rtwdev->chip->ops->disable_bb_rf(rtwdev);
    if (ret)
        return ret;
    return rtwdev->chip->ops->enable_bb_rf(rtwdev);
}

/* Linux's rtw89_core_start(), less what it starts that this driver does
 * not have (interrupts, power saving's work, coexistence's messages). */
static int core_start(struct rtw89_dev *rtwdev)
{
    u64 t;
    int ret;

    stage = STAGE_MAC;
    t = rtw89_now_us();
    ret = rtw89_mac_init(rtwdev);
    if (ret)
        return fail("MAC init failed", ret);
    rtw89_pci_disable_intr_nyrf(rtwdev);
    klog("[rtw89] MAC initialised in %llu ms\n", (rtw89_now_us() - t) / 1000);

    stage = STAGE_BB_RF;
    t = rtw89_now_us();
    ret = reset_bb_rf(rtwdev);
    if (ret)
        return fail("the baseband and radio would not reset", ret);
    rtw89_phy_init_bb_reg(rtwdev);
    rtw89_phy_init_rf_reg(rtwdev, false);
    klog("[rtw89] baseband and radio tables written in %llu ms: %u BB, %u BB gain, %u + %u RF, %u NCTL entries\n",
         (rtw89_now_us() - t) / 1000, rtwdev->chip->bb_table->n_regs, rtwdev->chip->bb_gain_table->n_regs,
         rtwdev->chip->rf_table[RF_PATH_A]->n_regs, rtwdev->chip->rf_table[RF_PATH_B]->n_regs,
         rtwdev->chip->nctl_table->n_regs);

    rtw89_btc_nyrf_init(rtwdev);

    stage = STAGE_CAL;
    t = rtw89_now_us();
    rtw89_phy_dm_init_nyrf(rtwdev);
    klog("[rtw89] baseband set up, calibrations at start done, in %llu ms\n", (rtw89_now_us() - t) / 1000);

    rtw89_mac_cfg_ppdu_status(rtwdev, RTW89_MAC_0, true);
    rtw89_mac_update_rts_threshold(rtwdev, RTW89_MAC_0);
    set_bit(RTW89_FLAG_RUNNING, rtwdev->flags);
    rtw89_fw_h2c_fw_log(rtwdev, false);
    return 0;
}

/* Linux's rtw89_core_stop(): DMA stopped, then the power. */
static void core_stop(struct rtw89_dev *rtwdev)
{
    clear_bit(RTW89_FLAG_RUNNING, rtwdev->flags);
    if (test_bit(RTW89_FLAG_POWERON, rtwdev->flags)) {
        rtw89_pci_ops_deinit(rtwdev);
        rtw89_mac_pwr_off(rtwdev);
    }
    rtwdev->entity_active = false;
    rtwdev->scanning = false;
    have_bssid = sta_added = associated = 0;
}

/* Linux's rtw89_ops_add_interface() for a station, with
 * rtw89_vif_type_mapping() and rtw89_mac_add_vif(). */
static int vif_add(struct rtw89_dev *rtwdev)
{
    struct rtw89_vif *rtwvif = &rtwdev->vif;
    int ret;

    memset(&rtwdev->cam_info, 0, sizeof(rtwdev->cam_info));
    memset(rtwvif, 0, sizeof(*rtwvif));
    memset(&rtwdev->sta, 0, sizeof(rtwdev->sta));
    rtwvif->port = RTW89_PORT_0;
    rtwvif->mac_idx = RTW89_MAC_0;
    rtwvif->phy_idx = RTW89_PHY_0;
    rtwvif->chanctx_idx = RTW89_CHANCTX_0;
    rtwvif->bcn_hit_cond = 0;
    rtwvif->hit_rule = 0;
    ether_addr_copy(rtwvif->mac_addr, rtwdev->efuse.addr);
    rtwvif->wifi_role = RTW89_WIFI_ROLE_STATION;
    rtwvif->net_type = RTW89_NET_TYPE_NO_LINK;
    rtwvif->self_role = RTW89_SELF_ROLE_CLIENT;
    rtwvif->trigger = false;
    rtwvif->addr_cam.sec_ent_mode = RTW89_ADDR_CAM_SEC_NORMAL;
    rtwvif->mac_id = 0; /* rtw89_acquire_mac_id(): the first */

    ret = rtw89_mac_vif_init(rtwdev, rtwvif);
    if (ret)
        return ret;
    return 0;
}

/* Linux's receive filter (rtw89_ops_configure_filter): the default once
 * joined; while not, open to every BSS, as for a scan (no beacon check,
 * no broadcast or address 1 match). */
static void set_rx_filter(struct rtw89_dev *rtwdev, bool any_bss)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    u32 rx_fltr = rtwdev->hal.rx_fltr;

    if (any_bss)
        rx_fltr &= ~(B_AX_A_BCN_CHK_EN | B_AX_A_BC | B_AX_A_A1_MATCH);
    rtw89_write32_mask(rtwdev, rtw89_mac_reg_by_idx(rtwdev, mac->rx_fltr, RTW89_MAC_0), B_AX_RX_FLTR_CFG_MASK,
               rx_fltr);
}

/* Linux's rtw89_core_scan_start() and _complete(), as far as they reach
 * the chip here: the calibrations are told (the 8852B's TSSI, which a
 * scan uses at its default gain until a channel is calibrated). */
static void scan_start(struct rtw89_dev *rtwdev)
{
    u64 t;

    if (rtwdev->scanning)
        return;
    rtwdev->scanning = true;
    t = rtw89_now_us();
    rtwdev->chip->ops->rfk_scan(rtwdev, &rtwdev->vif, true);
    klog("[rtw89] scan start: transmit power loop set up in %llu ms (TSSI mode A %u, B %u)\n",
         (rtw89_now_us() - t) / 1000, rtwdev->is_tssi_mode[RF_PATH_A], rtwdev->is_tssi_mode[RF_PATH_B]);
}

static void scan_complete(struct rtw89_dev *rtwdev)
{
    if (!rtwdev->scanning)
        return;
    rtwdev->chip->ops->rfk_scan(rtwdev, &rtwdev->vif, false);
    rtwdev->scanning = false;
}

static bool channel_valid(u8 band, u8 ch)
{
    if (band == RTW89_BAND_2G)
        return ch >= 1 && ch <= 14;
    return (ch >= 36 && ch <= 64 && ch % 4 == 0) || (ch >= 100 && ch <= 144 && ch % 4 == 0) ||
           (ch >= 149 && ch <= 177 && ch % 4 == 1);
}

/* Linux's rtw89_chan_create() for a 20 MHz channel. */
static void chan_create(struct rtw89_chan *chan, u8 ch, u8 band)
{
    memset(chan, 0, sizeof(*chan));
    chan->channel = ch;
    chan->primary_channel = ch;
    chan->band_type = band;
    chan->band_width = RTW89_CHANNEL_WIDTH_20;
    if (band == RTW89_BAND_2G) {
        chan->freq = ch == 14 ? 2484 : 2407 + 5 * ch;
        chan->subband_type = RTW89_CH_2G;
    } else {
        chan->freq = 5000 + 5 * ch;
        chan->subband_type = ch <= 64 ? RTW89_CH_5G_BAND_1 : ch <= 144 ? RTW89_CH_5G_BAND_3 : RTW89_CH_5G_BAND_4;
    }
    chan->pri_ch_idx = RTW89_SC_DONT_CARE;
    chan->pri_sb_idx = 0; /* rtw89_get_primary_sb_idx() for 20 MHz */
}

/* Linux's rtw89_set_channel(), after rtw89_assign_entity_chan(). */
static int set_channel(struct rtw89_dev *rtwdev, u8 band, u8 ch)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    struct rtw89_chan_rcd *rcd = &rtwdev->chan_rcd;
    struct rtw89_channel_help_params bak;
    const bool entity_active = rtwdev->entity_active;
    struct rtw89_chan chan;

    if (!channel_valid(band, ch))
        return -EINVAL;
    chan_create(&chan, ch, band);
    rcd->prev_primary_channel = rtwdev->chan.primary_channel;
    rcd->prev_band_type = rtwdev->chan.band_type;
    rcd->band_changed = chan.band_type != rtwdev->chan.band_type;
    rtwdev->chan = chan;

    chip->ops->set_channel_help(rtwdev, true, &bak, &rtwdev->chan, RTW89_MAC_0, RTW89_PHY_0);
    chip->ops->set_channel(rtwdev, &rtwdev->chan, RTW89_MAC_0, RTW89_PHY_0);
    chip->ops->set_txpwr(rtwdev, &rtwdev->chan, RTW89_PHY_0);
    chip->ops->set_channel_help(rtwdev, false, &bak, &rtwdev->chan, RTW89_MAC_0, RTW89_PHY_0);

    if (!entity_active || rcd->band_changed)
        chip->ops->rfk_band_changed(rtwdev, RTW89_PHY_0, &rtwdev->chan);

    rtwdev->entity_active = true;
    return 0;
}

/* -- sending --------------------------------------------------------------------------------- */

static u32 hdrlen(const u8 *f, u32 len)
{
    const u16 fc = f[0] | f[1] << 8;
    u32 n = 24;

    if (((fc >> 2) & 3) == 2) {
        if ((fc & 0x0300) == 0x0300)
            n += 6;
        if (fc & 0x0080) {
            n += 2;
            if (fc & 0x8000)
                n += 4;
        }
    } else if (((fc >> 2) & 3) == 0 && (fc & 0x8000)) {
        n += 4;
    }
    return n <= len ? n : len;
}

/* Linux's rtw89_core_tx_update_desc_info() and its mgmt and data parts,
 * then the frame onto its ring. */
static int tx_frame(struct rtw89_dev *rtwdev, const u8 *f, u32 len)
{
    struct rtw89_tx_desc_info desc = {0};
    const u16 fc = f[0] | f[1] << 8;
    const u8 type = (fc >> 2) & 3, subtype = (fc >> 4) & 0xf;
    const bool mgmt = type != 2 || subtype == 4 || subtype == 12;
    const bool band2g = rtwdev->chan.band_type == RTW89_BAND_2G;
    static u8 buf[RTW89_NYRF_TXBUF]; /* under the lock */
    int ret;

    if (len < 24 || len > RTW89_NYRF_TXBUF)
        return -EINVAL;

    desc.seq = ((f[22] | f[23] << 8) >> 4) & 0xfff;
    desc.pkt_size = len;
    desc.is_bmc = is_multicast_ether_addr(f + 4);
    desc.wd_page = true;
    desc.port = 0;
    desc.mac_id = sta_added ? rtwdev->sta.mac_id : rtwdev->vif.mac_id;
    desc.en_wd_info = true;

    if (mgmt) {
        desc.qsel = RTW89_TX_QSEL_B0_MGMT;
        desc.ch_dma = rtw89_core_get_ch_dma(rtwdev, desc.qsel);
        desc.hw_ssn_sel = RTW89_MGMT_HW_SSN_SEL;
        desc.hw_seq_mode = RTW89_MGMT_HW_SEQ_MODE;
        /* fixed data rate for mgmt frames: the band's lowest
         * (rtw89_core_get_mgmt_rate() without a BSS's basic rates) */
        desc.use_rate = true;
        desc.dis_data_fb = true;
        desc.data_rate = band2g ? RTW89_HW_RATE_CCK1 : RTW89_HW_RATE_OFDM6;
    } else {
        const u32 h = hdrlen(f, len);
        u8 tid = 0;

        if ((fc & 0x0080) && h >= 26)
            tid = f[h - ((fc & 0x8000) ? 6 : 2)] & 7;
        desc.tid_indicate = rtw89_core_get_tid_indicate(rtwdev, tid);
        desc.qsel = rtw89_core_get_qsel(rtwdev, tid);
        desc.ch_dma = rtw89_core_get_ch_dma(rtwdev, desc.qsel);
        desc.data_retry_lowest_rate = band2g ? RTW89_HW_RATE_CCK1 : RTW89_HW_RATE_OFDM6;
        desc.hdr_llc_len = h >> 1; /* in unit of 2 bytes */

        /* mac80211 numbers data frames; a station that leaves it to the
         * driver gets numbers from here (the CCMP header does not
         * cover the sequence number, so this is safe after encryption) */
        if (desc.seq == 0 && !(f[22] & 0x0f)) {
            memcpy(buf, f, len);
            tx_seq = (tx_seq + 1) & 0xfff;
            desc.seq = tx_seq;
            buf[22] = (u8)(tx_seq << 4);
            buf[23] = (u8)(tx_seq >> 4);
            f = buf;
        }
    }

    ret = rtw89_pci_tx_frame(rtwdev, &desc, f, len);
    if (ret) {
        txs.refused++;
        return ret;
    }
    {
        const u32 page = (rtwdev->pci.tx_rings[desc.ch_dma].wd_next + RTW89_NYRF_TXWD_NUM - 1) % RTW89_NYRF_TXWD_NUM;

        txs.fc[desc.ch_dma][page] = fc;
        if (txs.logged < 8) {
            txs.logged++;
            klog("[rtw89] tx %u: %s, %u bytes, queue %u page %u, %s, on channel %u\n", txs.logged,
                 mgmt_name(fc), len, desc.ch_dma, page,
                 mgmt ? (band2g ? "at 1 Mb/s" : "at 6 Mb/s") : "at the rate adaptation's rate",
                 rtwdev->chan.channel);
        }
    }
    txs.sent++;
    return 0;
}

/* A probe request for any network, from this radio, at the band's lowest
 * rate: what a scan sends first. */
static void send_probe_request(struct rtw89_dev *rtwdev)
{
    static const u8 rates[] = {1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24,
                               50, 4, 0x30, 0x48, 0x60, 0x6c};
    u8 f[24 + 2 + sizeof(rates)];

    memset(f, 0, sizeof(f));
    f[0] = 0x40; /* management, probe request */
    memset(f + 4, 0xff, ETH_ALEN);
    ether_addr_copy(f + 10, rtwdev->vif.mac_addr);
    memset(f + 16, 0xff, ETH_ALEN);
    f[24] = 0; /* SSID: any */
    f[25] = 0;
    memcpy(f + 26, rates, sizeof(rates));
    tx_frame(rtwdev, f, sizeof(f));
}

/* -- the peer ----------------------------------------------------------------------------------- */

/* Linux's rtw89_phy_ra_assoc() for a peer that has the legacy rates
 * (the station does not say which it has): on 2.4 GHz OFDM and CCK's 1
 * and 5.5 Mb/s, as Linux's mask keeps them; on 5 GHz OFDM. */
static int ra_assoc(struct rtw89_dev *rtwdev)
{
    struct rtw89_ra_info ra;

    memset(&ra, 0, sizeof(ra));
    if (rtwdev->chan.band_type == RTW89_BAND_2G) {
        ra.mode_ctrl = RTW89_RA_MODE_CCK | RTW89_RA_MODE_OFDM;
        ra.ra_mask = 0xff5; /* RA_MASK_OFDM_RATES | RA_MASK_SUBCCK_RATES */
    } else {
        ra.mode_ctrl = RTW89_RA_MODE_OFDM;
        ra.ra_mask = 0xff0; /* RA_MASK_OFDM_RATES */
    }
    ra.bw_cap = RTW89_CHANNEL_WIDTH_20;
    ra.macid = rtwdev->sta.mac_id;
    ra.ss_num = 0;
    ra.init_rate_lv = 0;
    ra.upd_all = 1;
    return rtw89_fw_h2c_ra(rtwdev, &ra, false);
}

/* Linux's rtw89_core_sta_disassoc() and _disconnect() for a station. */
static void sta_disconnect(struct rtw89_dev *rtwdev)
{
    struct rtw89_vif *rtwvif = &rtwdev->vif;
    struct rtw89_sta *rtwsta = &rtwdev->sta;

    if (!sta_added)
        return;
    if (associated && rtwdev->total_sta_assoc)
        rtwdev->total_sta_assoc--;
    rtwvif->net_type = RTW89_NET_TYPE_NO_LINK;
    rtwvif->trigger = false;
    rtw89_fw_h2c_assoc_cmac_tbl(rtwdev, rtwvif, rtwsta);
    rtw89_fw_h2c_join_info(rtwdev, rtwvif, rtwsta, true);
    rtw89_fw_h2c_cam(rtwdev, rtwvif, rtwsta, NULL);
    rtwvif->aid = 0;
    rtwsta->aid = 0;
    associated = 0;
    sta_added = 0;
}

/* Linux's link_info_changed(BSS_CHANGED_BSSID). */
static void bssid_changed(struct rtw89_dev *rtwdev, const u8 *bssid)
{
    struct rtw89_vif *rtwvif = &rtwdev->vif;

    ether_addr_copy(rtwvif->bssid, bssid);
    rtw89_cam_bssid_changed(rtwdev, rtwvif);
    rtw89_fw_h2c_cam(rtwdev, rtwvif, NULL, NULL);
}

static int set_bssid(struct rtw89_dev *rtwdev, const u8 *bssid, int aid)
{
    struct rtw89_vif *rtwvif = &rtwdev->vif;
    struct rtw89_sta *rtwsta = &rtwdev->sta;
    int ret;

    if (is_zero_ether_addr(bssid)) {
        if (!have_bssid)
            return 0;
        sta_disconnect(rtwdev);
        bssid_changed(rtwdev, bssid);
        rtw89_mac_port_update(rtwdev, rtwvif);
        set_rx_filter(rtwdev, true);
        have_bssid = 0;
        klog("[rtw89] left the BSS\n");
        return 0;
    }

    if (have_bssid && !ether_addr_equal(rtwvif->bssid, bssid)) {
        sta_disconnect(rtwdev);
        have_bssid = 0;
    }
    if (!have_bssid) {
        u64 t = rtw89_now_us();

        scan_complete(rtwdev);
        bssid_changed(rtwdev, bssid);
        have_bssid = 1;
        home_band = rtwdev->chan.band_type;
        home_ch = rtwdev->chan.channel;

        /* rtw89_core_sta_add(): for a station, the peer is the AP, under
         * the interface's own MAC ID, and the channel is calibrated */
        memset(rtwsta, 0, sizeof(*rtwsta));
        rtwsta->mac_id = rtwvif->mac_id;
        rtwsta->rtwvif = rtwvif;
        ether_addr_copy(rtwsta->addr, bssid);
        rtwdev->chip->ops->rfk_channel(rtwdev, rtwvif);
        sta_added = 1;
        set_rx_filter(rtwdev, false);
        klog("[rtw89] joining %02x:%02x:%02x:%02x:%02x:%02x on channel %u: calibrated in %llu ms\n", bssid[0],
             bssid[1], bssid[2], bssid[3], bssid[4], bssid[5], rtwdev->chan.channel,
             (rtw89_now_us() - t) / 1000);
    }

    if (aid && !associated) {
        /* rtw89_vif_type_mapping(assoc) and rtw89_core_sta_assoc() */
        rtwvif->net_type = RTW89_NET_TYPE_INFRA;
        rtwvif->trigger = false;
        rtwvif->aid = aid;
        rtwvif->beacon_int = 100;
        rtwvif->dtim_period = 1;
        rtwsta->aid = aid;
        ret = rtw89_fw_h2c_assoc_cmac_tbl(rtwdev, rtwvif, rtwsta);
        if (!ret)
            ret = rtw89_fw_h2c_join_info(rtwdev, rtwvif, rtwsta, false);
        if (!ret)
            ret = rtw89_fw_h2c_cam(rtwdev, rtwvif, rtwsta, NULL);
        if (ret) {
            rtw89_warn(rtwdev, "association commands to the firmware failed: %d\n", ret);
            return ret;
        }
        rtwdev->total_sta_assoc++;
        ret = ra_assoc(rtwdev);
        if (ret)
            rtw89_warn(rtwdev, "rate adaptation command failed: %d\n", ret);
        rtw89_mac_port_update(rtwdev, rtwvif);
        associated = 1;
        klog("[rtw89] associated, AID %d\n", aid);
    } else if (!aid && associated) {
        sta_disconnect(rtwdev);
        rtwsta->mac_id = rtwvif->mac_id;
        rtwsta->rtwvif = rtwvif;
        ether_addr_copy(rtwsta->addr, bssid);
        sta_added = 1;
    }
    return 0;
}

/* -- the station's calls ------------------------------------------------------------------------ */

static int op_set_channel(wifi_radio_t *r, int band, int channel)
{
    struct rtw89_dev *rtwdev = &rtw89_the_dev;
    const u8 b = band == WIFI_BAND_5G ? RTW89_BAND_5G : RTW89_BAND_2G;
    int ret;

    (void)r;
    if (channel <= 0 || channel > 255 || (band != WIFI_BAND_2G && band != WIFI_BAND_5G))
        return -EINVAL;
    rtw_lock();
    if (failed || !radio_on) {
        rtw_unlock();
        return -EIO;
    }
    /* what was received on the old channel goes up as received there */
    rtw89_pci_poll_rx(rtwdev, 128);
    if (!have_bssid)
        scan_start(rtwdev);
    ret = set_channel(rtwdev, b, (u8)channel);
    /* away from the joined BSS's channel the station is scanning: the
     * filter opens, as Linux's does for a scan (FIF_BCN_PRBRESP_PROMISC),
     * and closes again at home */
    if (!ret && have_bssid)
        set_rx_filter(rtwdev, b != home_band || channel != home_ch);
    rtw_unlock();
    return ret;
}

static int op_set_bssid(wifi_radio_t *r, const uint8_t bssid[6], int aid)
{
    int ret;

    (void)r;
    rtw_lock();
    if (failed || !radio_on) {
        rtw_unlock();
        return -EIO;
    }
    ret = set_bssid(&rtw89_the_dev, bssid, aid);
    rtw_unlock();
    return ret;
}

static int op_tx(wifi_radio_t *r, const void *frame, size_t len)
{
    int ret;

    (void)r;
    if (len > RTW89_NYRF_TXBUF)
        return -EINVAL;
    rtw_lock();
    if (failed || !radio_on) {
        rtw_unlock();
        return -EIO;
    }
    ret = tx_frame(&rtw89_the_dev, frame, (u32)len);
    rtw_unlock();
    return ret;
}

static int radio_start(struct rtw89_dev *rtwdev, u8 band, u8 ch);

static int op_power(wifi_radio_t *r, int on)
{
    struct rtw89_dev *rtwdev = &rtw89_the_dev;
    int ret = 0;

    (void)r;
    rtw_lock();
    if (failed) {
        rtw_unlock();
        return -EIO;
    }
    if (!on && radio_on) {
        core_stop(rtwdev);
        radio_on = 0;
        rx_drop_queue();
        klog("[rtw89] radio off\n");
    } else if (on && !radio_on) {
        const u8 band = rtwdev->chan.band_type, ch = rtwdev->chan.channel ? rtwdev->chan.channel : 1;

        ret = radio_start(rtwdev, band, ch);
        if (ret) {
            core_stop(rtwdev);
            klog("[rtw89] radio would not come back on: %d\n", ret);
        } else {
            radio_on = 1;
            klog("[rtw89] radio on, channel %u\n", ch);
        }
    }
    rtw_unlock();
    return ret;
}

/* -- the bring-up, in order ---------------------------------------------------------------------- */

/* Linux's rtw89_core_start(), then the interface, its filter and a channel. */
static int radio_start(struct rtw89_dev *rtwdev, u8 band, u8 ch)
{
    int ret;

    ret = core_start(rtwdev);
    if (ret)
        return ret;
    stage = STAGE_VIF;
    ret = vif_add(rtwdev);
    if (ret)
        return fail("the interface could not be added (firmware commands failed)", ret);
    set_rx_filter(rtwdev, true);
    stage = STAGE_CHANNEL;
    ret = set_channel(rtwdev, band, ch);
    if (ret)
        return fail("the first channel could not be set", ret);
    return 0;
}

/* The poll, once: the rings, the release reports, the error status. */
static int poll_once(struct rtw89_dev *rtwdev)
{
    int n;

    n = rtw89_pci_poll_rx(rtwdev, 64);
    rtw89_pci_poll_rpq(rtwdev);
    if (rtw89_pci_check_isr(rtwdev)) {
        ksnprintf(fail_why, sizeof(fail_why), "the chip stopped (see the log): radio off");
        failed = 1;
        return -1;
    }
    return n;
}

/* Two seconds on a channel, polling, then what was heard. */
static void listen_on(struct rtw89_dev *rtwdev, u8 band, u8 ch)
{
    const u64 ppdu0 = rtwdev->nyrf_ppdu_sts;
    u64 until;
    int ret;

    rtw_lock();
    ret = set_channel(rtwdev, band, ch);
    memset(&listen, 0, sizeof(listen));
    listen.on = ret == 0;
    if (!ret && band == RTW89_BAND_2G)
        send_probe_request(rtwdev);
    rtw_unlock();
    if (ret) {
        klog("[rtw89] listening on channel %u: the channel could not be set (%d)\n", ch, ret);
        return;
    }

    until = timer_now_ns() + 2000ULL * 1000000;
    while (timer_now_ns() < until && !failed) {
        rtw_lock();
        poll_once(rtwdev);
        rtw_unlock();
        sched_sleep(1);
    }

    rtw_lock();
    listen.on = 0;
    listen.ppdu = (u32)(rtwdev->nyrf_ppdu_sts - ppdu0);
    rtw_unlock();
    if (listen.strongest)
        klog("[rtw89] channel %u, 2 s: %u frames (%u beacons, %u CRC errors, %u PHY reports), %d networks; "
             "strongest %d dBm (%02x:%02x:%02x:%02x:%02x:%02x)%s\n",
             ch, listen.frames, listen.beacons, listen.crc, listen.ppdu, listen.n_bssid, listen.strongest,
             listen.strongest_bssid[0], listen.strongest_bssid[1], listen.strongest_bssid[2],
             listen.strongest_bssid[3], listen.strongest_bssid[4], listen.strongest_bssid[5],
             band == RTW89_BAND_2G ? "" : " (listening only)");
    else
        klog("[rtw89] channel %u, 2 s: %u frames (%u beacons, %u CRC errors, %u PHY reports), %d networks%s\n", ch,
             listen.frames, listen.beacons, listen.crc, listen.ppdu, listen.n_bssid,
             band == RTW89_BAND_2G ? "" : " (listening only)");
    if (band == RTW89_BAND_2G)
        klog("[rtw89] channel %u: %u probe responses to this radio's probe request, %u of them sent again "
             "(an AP sends again what was not acknowledged)\n",
             ch, listen.probe_resp_to_us, listen.probe_resp_retry);
}

/* After a failure: nothing left running, nothing left allocated. */
static void teardown(struct rtw89_dev *rtwdev)
{
    u32 cmd;

    rtw_lock();
    if (rtwdev->pci.mmap && stage >= STAGE_EFUSE) {
        /* a power-on that failed half way is powered off all the same */
        if (!test_bit(RTW89_FLAG_POWERON, rtwdev->flags))
            rtw89_mac_pwr_off(rtwdev);
        core_stop(rtwdev);
        radio_on = 0;
    }
    rtw_unlock();
    if (pdev) {
        /* bus mastering off: whatever state the chip is in, it can no
         * longer reach memory, which is freed next */
        cmd = pci_read(pdev->bus, pdev->dev, pdev->fn, 0x04);
        pci_write(pdev->bus, pdev->dev, pdev->fn, 0x04, (cmd & 0xffff) & ~0x0004u);
    }
    rtw89_pci_free_rings(rtwdev);
    if (fw_file) {
        kfree(fw_file);
        fw_file = NULL;
    }
}

static int bringup(struct rtw89_dev *rtwdev)
{
    const struct rtw89_chip_info *chip = &rtw8852b_chip_info;
    char *data = NULL;
    uint64_t len = 0;
    void *mmio;
    u32 v;
    int ret;

    /* -- PCI: Linux's rtw89_pci_claim_device() and _setup_mapping() */
    stage = STAGE_PCI;
    klog("[rtw89] %02x:%02x.%u %04x:%04x, subsystem %04x:%04x, revision %02x\n", pdev->bus, pdev->dev, pdev->fn,
         pdev->vendor, pdev->device, pdev->sub_vendor, pdev->sub_device, pdev->revision);
    if (!pci_power_on(pdev))
        return fail("would not come out of its power-saving state", 0);
    pci_enable(pdev);
    bar_phys = pci_bar_address(pdev, RTW89_BAR);
    if (!bar_phys)
        return fail("BAR2 is not a memory BAR with an address", 0);
    if (bar_phys + RTW89_BAR_MAP > 0x100000000000ULL)
        return fail("BAR2 is beyond what the direct map reaches", 0);
    mmio = vmm_map_phys(bar_phys, RTW89_BAR_MAP, VMM_WRITE | VMM_NOCACHE);
    if (!mmio)
        return fail("BAR2 could not be mapped", 0);

    memset(rtwdev, 0, sizeof(*rtwdev));
    rtwdev->chip = chip;
    rtwdev->pci_info = &rtw8852b_pci_info;
    rtwdev->hci.type = RTW89_HCI_TYPE_PCIE;
    rtwdev->hci.rpwm_addr = rtwdev->pci_info->rpwm_addr;
    rtwdev->hci.cpwm_addr = rtwdev->pci_info->cpwm_addr;
    rtwdev->pci.mmap = mmio;
    rtwdev->pci.pdev = pdev;
    /* rtw89_core_init()'s defaults */
    rtwdev->hal.rx_fltr = DEFAULT_AX_RX_FLTR;
    rtwdev->dbcc_en = false;
    rtwdev->mac.qta_mode = RTW89_QTA_SCC;
    rtwdev->mac.rpwm_seq_num = RPWM_SEQ_NUM_MAX;
    rtwdev->mac.cpwm_seq_num = CPWM_SEQ_NUM_MAX;
    for (v = 0; v < RF_PATH_MAX; v++)
        ewma_thermal_init(&rtwdev->phystat.avg_thermal[v]);
    if (rtw89_core_rx_init(rtwdev))
        return fail("out of memory", -ENOMEM);

    v = rtw89_read32(rtwdev, R_AX_SYS_CFG1);
    klog("[rtw89] registers at BAR2 %llx; SYS_CFG1 %08x, power state %08x\n", bar_phys, v,
         rtw89_read32(rtwdev, R_AX_IC_PWR_STATE));
    if (v == 0xffffffff)
        return fail("the registers read all ones: the chip is not answering", 0);

    stage = STAGE_RINGS;
    ret = rtw89_pci_alloc_rings(rtwdev);
    if (ret)
        return fail("no DMA memory below 4 GiB for the rings", ret);

    /* -- rtw89_chip_info_setup() */
    stage = STAGE_CHIP;
    read_chip_ver(rtwdev);

    stage = STAGE_FIRMWARE;
    if (vfs_read_file(RTW89_FW_PATH, NULL, &data, &len) != VFS_OK || !data)
        return fail("no " RTW89_FW_PATH, 0);
    fw_file = (u8 *)data;
    fw_file_len = len;
    ret = rtw89_fw_recognize_nyrf(rtwdev, fw_file, (u32)fw_file_len);
    if (ret)
        return fail("the firmware file was not understood", ret);

    stage = STAGE_EFUSE;
    ret = efuse_info_setup(rtwdev);
    if (ret)
        return ret;
    if (!is_valid_ether_addr(rtwdev->efuse.addr)) {
        /* Linux would use a random one; this one is local and fixed */
        static const u8 local[ETH_ALEN] = {0x02, 0x52, 0xb8, 0x52, 0x00, 0x01};

        klog("[rtw89] the efuse's MAC address is not usable: using 02:52:b8:52:00:01\n");
        ether_addr_copy(rtwdev->efuse.addr, local);
    }
    rtwdev->rfe_parms = chip->dflt_parms;
    rtwdev->rfe_parms->byr_tbl->load(rtwdev, rtwdev->rfe_parms->byr_tbl);

    /* -- after rtw89_chip_info_setup(), in Linux's probe */
    rtw89_pci_link_cfg_nyrf(rtwdev);
    rfkill_check(rtwdev);

    /* -- mac80211's start, add_interface, configure_filter, config */
    rtw_lock();
    ret = radio_start(rtwdev, RTW89_BAND_2G, 1);
    if (!ret)
        radio_on = 1;
    rtw_unlock();
    if (ret)
        return ret;

    /* -- what can it hear, and does what it sends go out? */
    stage = STAGE_LISTEN;
    rtw_lock();
    scan_start(rtwdev);
    rtw_unlock();
    listen_on(rtwdev, RTW89_BAND_2G, 1);
    listen_on(rtwdev, RTW89_BAND_2G, 6);
    listen_on(rtwdev, RTW89_BAND_2G, 11);
    listen_on(rtwdev, RTW89_BAND_5G, 36);
    if (failed)
        return -EIO;

    /* -- the station's */
    memset(&radio, 0, sizeof(radio));
    radio.driver = "rtw89";
    ksnprintf(radio.model, sizeof(radio.model), "Realtek RTL8852BE");
    ether_addr_copy(radio.mac, rtwdev->efuse.addr);
    radio.bands = 1 << WIFI_BAND_2G | 1 << WIFI_BAND_5G;
    radio.set_channel = op_set_channel;
    radio.set_bssid = op_set_bssid;
    radio.tx = op_tx;
    radio.power = op_power;
    radio.priv = rtwdev;
    stage = STAGE_ATTACHED;
    attached = 1;
    attached_at_ns = timer_now_ns();
    klog("[rtw89] ready: attached to the station as %02x:%02x:%02x:%02x:%02x:%02x\n", radio.mac[0], radio.mac[1],
         radio.mac[2], radio.mac[3], radio.mac[4], radio.mac[5]);
    wifi_attach(&radio);
    return 0;
}

/* Linux's track work, the part kept: every two seconds the thermal meter
 * is read, and the predistortion follows the temperature. */
static void track(struct rtw89_dev *rtwdev)
{
    rtw89_phy_stat_thermal_update(rtwdev);
    if (rtwdev->entity_active)
        rtwdev->chip->ops->rfk_track(rtwdev);
}

static void summary(const char *when)
{
    u64 cnt, acked, retry, other, sent = 0, ok = 0, lost = 0;
    u32 busy, i;

    for (i = 0; i < RTW89_TXCH_NUM; i++) {
        if (rtw89_the_dev.pci_info->tx_dma_ch_mask & BIT(i) || i == RTW89_TXCH_CH12)
            continue;
        rtw89_pci_ring_info(&rtw89_the_dev, i, &cnt, &acked, &retry, &other, &busy);
        sent += cnt;
        ok += acked;
        lost += retry + other;
    }
    klog("[rtw89] %s: received %llu frames (%llu beacons, %llu data), %llu CRC errors; sent %llu (%llu done, %llu "
         "not), refused %llu; %s\n",
         when, rxs.frames, rxs.beacons, rxs.data, rxs.crc, sent, ok, lost, txs.refused,
         associated ? "associated" : have_bssid ? "joining" : "not joined");
}

static void rtw89_task(void *arg)
{
    struct rtw89_dev *rtwdev = &rtw89_the_dev;
    static const u32 summaries_s[] = {10, 60, 300};
    u32 next_summary = 0;
    u64 next_track;

    (void)arg;
    if (bringup(rtwdev) != 0 || failed) {
        teardown(rtwdev);
        klog("[rtw89] not in use: %s\n", fail_why[0] ? fail_why : "bring-up failed");
        failed = 1;
        sched_exit();
    }

    next_track = timer_now_ns() + 2000ULL * 1000000;
    for (;;) {
        int n = 0;

        rtw_lock();
        if (radio_on && !failed) {
            n = poll_once(rtwdev);
            if (timer_now_ns() >= next_track) {
                track(rtwdev);
                next_track = timer_now_ns() + 2000ULL * 1000000;
            }
        }
        rtw_unlock();
        if (failed) {
            klog("[rtw89] the chip stopped: radio off for good (%s)\n", fail_why);
            attached = 0;
            rtw_lock();
            rx_drop_queue();
            rtw_unlock();
            teardown(rtwdev);
            sched_exit();
        }
        rx_deliver();
        if (next_summary < ARRAY_SIZE(summaries_s) &&
            timer_now_ns() - attached_at_ns >= (u64)summaries_s[next_summary] * 1000000000ULL) {
            char when[32];

            ksnprintf(when, sizeof(when), "after %u s", summaries_s[next_summary]);
            summary(when);
            next_summary++;
        }
        if (n <= 0)
            sched_sleep(1);
        else
            sched_yield();
    }
}

int rtw89_probe(void)
{
    /* the Wi-Fi function only: 10ec:b852 (the Bluetooth half is on USB) */
    pdev = pci_find(0x10ec, 0xb852, 0);
    if (!pdev)
        return 0;
    pci_claim(pdev->bus, pdev->dev, pdev->fn, "rtw89");
    if (sched_create("rtw89", rtw89_task, NULL, SCHED_PRIO_SHELL) < 0) {
        klog("[rtw89] no task to bring it up in\n");
        return 0;
    }
    return 1;
}

/* -- until the station is linked in -------------------------------------------------------------- */

/* The station (kernel/net/wifi/) defines these; without it, a radio has
 * nobody to give frames to, and these stand in, so that the driver links
 * on its own. */
__attribute__((weak)) void wifi_attach(wifi_radio_t *r)
{
    (void)r;
    klog("[rtw89] no 802.11 station in this kernel: the radio stays unused\n");
}

__attribute__((weak)) void wifi_rx(wifi_radio_t *r, const void *frame, size_t len, int rssi, int band, int channel)
{
    (void)r, (void)frame, (void)len, (void)rssi, (void)band, (void)channel;
}

/* -- wifihw ---------------------------------------------------------------------------------------- */

int rtw89_cmd_wifihw(int argc, char **argv)
{
    struct rtw89_dev *rtwdev = &rtw89_the_dev;
    const struct rtw89_fw_suit *fw = &rtwdev->fw.normal;
    static const char *const qname[RTW89_TXCH_NUM] = {
        "BE", "BK", "VI", "VO", "", "", "", "", "management", "high", "", "", "commands",
    };
    u32 c2h[3];
    u32 i;

    if (argc >= 3 && strcmp(argv[1], "debug") == 0) {
        u32 m = 0;
        const char *p = argv[2];

        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X'))
            p += 2;
        for (; *p; p++)
            m = m * 16 + (*p >= 'a' ? *p - 'a' + 10 : *p >= 'A' ? *p - 'A' + 10 : *p - '0');
        rtw89_debug_mask = m;
        term_printf("rtw89 debug mask %08x\n", m);
        return 0;
    }

    if (!pdev) {
        term_puts("no RTL8852BE (10ec:b852) on this machine\n");
        return 0;
    }
    term_printf(C_BOLD "rtw89" C_RESET "    RTL8852BE at %02x:%02x.%u, BAR2 %llx: %s%s%s\n", pdev->bus, pdev->dev,
                pdev->fn, bar_phys, failed ? C_RED "stopped at " : attached ? C_GREEN : C_YELLOW,
                failed ? stage_names[stage] : attached ? (radio_on ? "attached, on" : "attached, off") :
                stage_names[stage], C_RESET);
    if (failed)
        term_printf("         %s\n", fail_why);
    if (stage < STAGE_CHIP)
        return 0;
    term_printf(C_BOLD "chip" C_RESET "     version %u (cut %c), analogue %u, RFE type %u, MAC "
                "%02x:%02x:%02x:%02x:%02x:%02x\n",
                rtwdev->hal.cv, 'A' + rtwdev->hal.cv, rtwdev->hal.acv, rtwdev->efuse.rfe_type, rtwdev->efuse.addr[0],
                rtwdev->efuse.addr[1], rtwdev->efuse.addr[2], rtwdev->efuse.addr[3], rtwdev->efuse.addr[4],
                rtwdev->efuse.addr[5]);
    if (fw->data)
        term_printf(C_BOLD "firmware" C_RESET " %u.%u.%u.%u, %s\n", fw->major_ver, fw->minor_ver, fw->sub_ver,
                    fw->sub_idex, test_bit(RTW89_FLAG_FW_RDY, rtwdev->flags) ? "running" : "not running");
    if (rtwdev->entity_active)
        term_printf(C_BOLD "channel" C_RESET "  %u (%s GHz)%s; %s %02x:%02x:%02x:%02x:%02x:%02x, AID %u\n",
                    rtwdev->chan.channel, rtwdev->chan.band_type == RTW89_BAND_5G ? "5" : "2.4",
                    rtwdev->scanning ? ", scanning" : "",
                    associated ? "associated with" : have_bssid ? "joining" : "BSSID", rtwdev->vif.bssid[0],
                    rtwdev->vif.bssid[1], rtwdev->vif.bssid[2], rtwdev->vif.bssid[3], rtwdev->vif.bssid[4],
                    rtwdev->vif.bssid[5], rtwdev->vif.aid);
    term_printf(C_BOLD "rx" C_RESET "       %llu frames: %llu management (%llu beacons, %llu probe responses), %llu "
                "data, %llu control; strongest %d dBm\n",
                rxs.frames, rxs.mgmt, rxs.beacons, rxs.probe_resp, rxs.data, rxs.ctrl, rxs.strongest);
    term_printf("         %llu CRC errors, %llu ICV errors, %llu runts, %llu PHY reports; to the station %llu, "
                "dropped %llu\n",
                rxs.crc, rxs.icv, rxs.runt, rtwdev->nyrf_ppdu_sts, rxs.delivered, rxs.queued_drop + rxs.nomem);
    rtw89_fw_c2h_counts(c2h);
    term_printf("         firmware reports: %u command acknowledgements, %u other, %u unknown\n", c2h[0], c2h[1],
                c2h[2]);
    term_printf(C_BOLD "tx" C_RESET "       queue       sent      done   retries   other  in flight\n");
    for (i = 0; i < RTW89_TXCH_NUM; i++) {
        u64 cnt, acked, retry, other;
        u32 busy;

        if (rtwdev->pci_info && (rtwdev->pci_info->tx_dma_ch_mask & BIT(i)))
            continue;
        rtw89_pci_ring_info(rtwdev, i, &cnt, &acked, &retry, &other, &busy);
        term_printf("         %-10s %6llu %9llu %9llu %7llu %9u\n", qname[i], cnt, acked, retry, other, busy);
    }
    term_printf("         refused %llu\n", txs.refused);
    term_printf(C_BOLD "pcie" C_RESET "     RX descriptors ran out %llu times; firmware halts %llu, watchdog %llu; "
                "RX ring errors %llu, release ring errors %llu\n",
                rtwdev->pci.rdu, rtwdev->pci.halt_c2h, rtwdev->pci.wdt_timeout,
                rtwdev->pci.rx_rings[RTW89_RXCH_RXQ].errors, rtwdev->pci.rx_rings[RTW89_RXCH_RPQ].errors);
    term_printf(C_BOLD "cal" C_RESET "      DACK %s, IQK failures %u, DPK A %s B %s, TSSI mode A %u B %u; thermal "
                "A %lu B %lu\n",
                rtwdev->dack.dack_done ? "done" : "not done", rtwdev->iqk.iqk_fail_cnt,
                rtwdev->dpk.bp[RF_PATH_A][rtwdev->dpk.cur_idx[RF_PATH_A]].path_ok ? "ok" : "-",
                rtwdev->dpk.bp[RF_PATH_B][rtwdev->dpk.cur_idx[RF_PATH_B]].path_ok ? "ok" : "-",
                rtwdev->is_tssi_mode[RF_PATH_A], rtwdev->is_tssi_mode[RF_PATH_B],
                ewma_thermal_read(&rtwdev->phystat.avg_thermal[RF_PATH_A]),
                ewma_thermal_read(&rtwdev->phystat.avg_thermal[RF_PATH_B]));
    term_puts(C_GREY "wifihw debug MASK: Realtek's debug lines (RTW89_DBG_* bits, hex) into the log" C_RESET "\n");
    return 0;
}
