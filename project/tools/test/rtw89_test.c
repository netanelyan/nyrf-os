/* The RTL8852BE driver's own code, on the host, against a simulated chip.
 *
 * Nobody here has the chip, so what can be checked without it is checked
 * here, with the driver's files compiled as they are for the kernel (all
 * but main.c, whose part is the kernel's tasks and the station's calls):
 *
 *   - the firmware file in rootfs: the container found, the image for each
 *     chip cut, its header and sections parsed as the download will parse
 *     them; and a few thousand damaged copies, none of which may crash it;
 *   - the tables: the baseband table loaded through Realtek's conditional
 *     headlines into the simulated registers, the transmit power limits
 *     read back for a few channels;
 *   - the descriptors: a management frame's and a data frame's WiFi
 *     descriptor built, field by field against the bit positions in
 *     Linux's txrx.h, written out here independently of the driver's
 *     macros; a receive descriptor and a PHY status report built the same
 *     way and parsed, the signal strength coming out in dBm;
 *   - the rings, which are this driver's own code: the interface's set-up
 *     before the MAC's (Realtek's rtw89_pci_ops_mac_pre_init_ax) run on
 *     the simulated chip, the ring registers it leaves; then a thousand
 *     frames each way across the rings' ends, each frame checked as the
 *     chip would read it (descriptor, WD page, sequence, address, bytes),
 *     each release report returning its page; firmware commands across
 *     their ring's end; full rings that refuse instead of overwriting;
 *     and received packets of every kind, damaged ones included;
 *   - the interrupt status, polled: the rings' events counted and never
 *     fatal, a halted firmware noticed, only Linux's bits cleared.
 *
 *   cc -O1 -Wall -Wextra -I include -DNYRF_RTW89_HOST -o build/rtw89_test tools/test/rtw89_test.c \
 *      kernel/dev/rtw89/cam.c kernel/dev/rtw89/compat.c kernel/dev/rtw89/core.c kernel/dev/rtw89/mac.c \
 *      kernel/dev/rtw89/pci.c kernel/dev/rtw89/phy.c kernel/dev/rtw89/rfk.c kernel/dev/rtw89/rfk_table.c \
 *      kernel/dev/rtw89/rtw8852b.c kernel/dev/rtw89/table.c && build/rtw89_test
 *
 * from project/, with GCC or clang on Linux, or MSYS2's clang on Windows.
 * -v prints the driver's log as it goes. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* fw.c in this file, for the header parser it keeps to itself */
#include "../../kernel/dev/rtw89/fw.c"

#define FW_FILE "rootfs/lib/firmware/rtw89/rtw8852b_fw-1.bin"

static int verbose;
static int failures;
static int checks;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        checks++;                                           \
        if (!(cond)) {                                      \
            failures++;                                     \
            printf("  FAIL %s:%d: ", __FILE__, __LINE__);   \
            printf(__VA_ARGS__);                            \
            printf("\n");                                   \
        }                                                   \
    } while (0)

/* -- the kernel, as compat.c and the driver see it ----------------------------------------- */

static uint64_t clock_ns;
uint64_t timer_now_ns(void)
{
    return clock_ns += 2000; /* every look at the clock, two microseconds */
}
uint64_t timer_ms_to_ticks(uint64_t ms)
{
    return ms;
}
void sched_sleep(uint64_t ticks)
{
    clock_ns += ticks * 1000000;
}
/* (in parentheses: heap.h's functions, which compat.h's macros hide) */
void *(kmalloc)(size_t n)
{
    return malloc(n ? n : 1);
}
void *(kzalloc)(size_t n)
{
    return calloc(1, n ? n : 1);
}
void(kfree)(void *p)
{
    free(p);
}

static char last_log[256];
void klog(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(last_log, sizeof(last_log), fmt, ap);
    va_end(ap);
    if (verbose)
        fputs(last_log, stdout);
}

/* what main.c is to the rest of the driver */
struct rtw89_dev rtw89_the_dev;
u32 rtw89_debug_mask;

#define RX_MAX 4096
static struct rx_seen {
    struct rtw89_rx_desc_info desc;
    u8 data[2400];
    u32 len;
    int rssi;
} *rx_seen;
static int rx_count;

void rtw89_nyrf_rx_frame(struct rtw89_dev *rtwdev, const struct rtw89_rx_desc_info *desc, const u8 *data, u32 len,
                         int rssi)
{
    (void)rtwdev;
    if (rx_count < RX_MAX) {
        rx_seen[rx_count].desc = *desc;
        rx_seen[rx_count].len = len;
        rx_seen[rx_count].rssi = rssi;
        memcpy(rx_seen[rx_count].data, data, len < sizeof(rx_seen[0].data) ? len : sizeof(rx_seen[0].data));
    }
    rx_count++;
}

static u32 tx_status_count[8];
static u32 tx_status_seen;
void rtw89_nyrf_tx_status(struct rtw89_dev *rtwdev, u32 txch, u16 seq, u8 tx_status)
{
    (void)rtwdev, (void)txch, (void)seq;
    tx_status_count[tx_status & 7]++;
    tx_status_seen++;
}

void rtw89_nyrf_rfk_done(struct rtw89_dev *rtwdev, enum rtw89_nyrf_rfk which, u64 start_us)
{
    (void)rtwdev, (void)which, (void)start_us;
}

/* -- DMA memory: the host's, at addresses of the simulation's own -------------------------- */

static struct {
    u8 *p;
    u32 size;
    dma_addr_t dma;
} runs[512];
static int nruns;
static dma_addr_t next_dma = 0x10000000;

void *rtw89_sim_dma_alloc(u32 size, dma_addr_t *dma)
{
    if (nruns == (int)(sizeof(runs) / sizeof(runs[0])))
        return NULL;
    runs[nruns].p = calloc(1, size);
    runs[nruns].size = size;
    runs[nruns].dma = next_dma;
    *dma = next_dma;
    next_dma += (size + 4095) & ~4095u;
    return runs[nruns++].p;
}

void rtw89_sim_dma_free_all(void)
{
    for (int i = 0; i < nruns; i++)
        free(runs[i].p);
    nruns = 0;
}

/* The memory at a DMA address, as the chip would reach it; NULL if the
 * driver never handed that memory out. */
static u8 *dma_mem(dma_addr_t a, u32 len)
{
    for (int i = 0; i < nruns; i++)
        if (a >= runs[i].dma && a + len <= runs[i].dma + runs[i].size)
            return runs[i].p + (a - runs[i].dma);
    return NULL;
}

/* -- the chip's registers ------------------------------------------------------------------ */

#define SPACE 0x20000
static u32 regs[SPACE / 4];
static u8 cfg_space[4096]; /* the function's configuration space, as DBI reaches it */
static u64 bb_writes;

/* the rings, as the chip keeps them: what it has read or written so far */
static u32 tx_hw[RTW89_TXCH_NUM], tx_host[RTW89_TXCH_NUM];
static u32 rx_hw[RTW89_RXCH_NUM], rx_host[RTW89_RXCH_NUM];
static int tx_stalled[RTW89_TXCH_NUM];

static int tx_idx_ring(u32 addr)
{
    for (int i = 0; i < RTW89_TXCH_NUM; i++)
        if (rtw89_the_dev.pci.tx_rings[i].bd_ring.head && rtw89_the_dev.pci.tx_rings[i].bd_ring.addr.idx == addr)
            return i;
    return -1;
}

static int rx_idx_ring(u32 addr)
{
    for (int i = 0; i < RTW89_RXCH_NUM; i++)
        if (rtw89_the_dev.pci.rx_rings[i].bd_ring.head && rtw89_the_dev.pci.rx_rings[i].bd_ring.addr.idx == addr)
            return i;
    return -1;
}

u32 rtw89_sim_read32(u32 addr)
{
    int r;

    if ((r = tx_idx_ring(addr)) >= 0)
        return tx_hw[r] << 16 | tx_host[r];
    if ((r = rx_idx_ring(addr)) >= 0)
        return rx_hw[r] << 16 | rx_host[r];
    if (addr >= SPACE)
        return 0;
    return regs[addr / 4] >> ((addr & 3) * 8);
}

static void tx_consume(int ch);

void rtw89_sim_write(u32 addr, u32 data, int bytes)
{
    int r;

    if ((r = tx_idx_ring(addr)) >= 0) {
        tx_host[r] = data & 0xfff;
        tx_consume(r);
        return;
    }
    if ((r = rx_idx_ring(addr)) >= 0) {
        rx_host[r] = data & 0xfff;
        return;
    }
    if (addr >= SPACE)
        return;
    if (addr >= 0x10000)
        bb_writes++;
    if (addr == R_AX_HISR0 || addr == R_AX_PCIE_HISR00 || addr == R_AX_PCIE_HISR10) {
        regs[addr / 4] &= ~data; /* interrupt status: a one written clears */
        return;
    }
    {
        const u32 shift = (addr & 3) * 8;
        const u32 mask = (bytes == 4 ? 0xffffffffu : bytes == 2 ? 0xffffu : 0xffu) << shift;

        regs[addr / 4] = (regs[addr / 4] & ~mask) | ((data << shift) & mask);
    }
    /* what clears itself on the chip: the descriptor RAM's reset, and
     * the MDIO and DBI windows' busy flags once their access is done */
    if (addr / 4 == R_AX_PCIE_INIT_CFG1 / 4)
        regs[addr / 4] &= ~B_AX_RST_BDRAM;
    if (addr / 4 == R_AX_MDIO_CFG / 4)
        regs[addr / 4] &= ~(u32)(B_AX_MDIO_RFLAG | B_AX_MDIO_WFLAG);
    if (addr / 4 == R_AX_DBI_FLAG / 4) {
        /* the DBI window onto configuration space: a read loads the
         * dword, a write stores the bytes it enables */
        const u32 f = regs[addr / 4];
        const u32 at = f & B_AX_DBI_ADDR_MSK;

        if (f & B_AX_DBI_RFLAG)
            memcpy(&regs[R_AX_DBI_RDATA / 4], cfg_space + at, 4);
        if (f & B_AX_DBI_WFLAG)
            for (int b = 0; b < 4; b++)
                if (f & (1u << (12 + b)))
                    cfg_space[at + b] = (u8)(regs[R_AX_DBI_WDATA / 4] >> (8 * b));
        regs[addr / 4] &= ~(u32)(B_AX_DBI_RFLAG | B_AX_DBI_WFLAG);
    }
}

/* -- the chip's side of the rings ---------------------------------------------------------- */

struct tx_seen {
    int ch;
    u32 body[6];
    u32 info[6];
    u16 wp_seq;
    u32 len;
    u8 frame[2048];
};
static struct tx_seen *txq;
static int tx_seen_n;
static int release_status = RTW89_TX_DONE;
static u32 rpq_pending[512];
static int rpq_n;

static void rx_post(int ring, const u8 *pkt, u32 len);

static void rpq_flush(void)
{
    u8 pkt[16 + 4 * 512];
    int n = rpq_n;

    if (!n)
        return;
    memset(pkt, 0, 16);
    /* the release report's receive descriptor: short, its length */
    pkt[0] = (u8)(4 * n);
    pkt[1] = (u8)((4 * n) >> 8);
    for (int i = 0; i < n; i++)
        memcpy(pkt + 16 + 4 * i, &rpq_pending[i], 4);
    rpq_n = 0;
    rx_post(RTW89_RXCH_RPQ, pkt, 16 + 4 * n);
}

static void tx_consume(int ch)
{
    struct rtw89_pci_tx_ring *ring = &rtw89_the_dev.pci.tx_rings[ch];
    const u32 n = ring->bd_ring.len;

    if (tx_stalled[ch])
        return;
    while (tx_hw[ch] != tx_host[ch]) {
        const struct rtw89_pci_tx_bd_32 *bd = (const struct rtw89_pci_tx_bd_32 *)ring->bd_ring.head + tx_hw[ch];
        const u32 len = bd->length;
        u8 *wd = dma_mem(bd->dma, len);

        CHECK(bd->opt & RTW89_PCI_TXBD_OPT_LS, "channel %d: descriptor %u has no LS", ch, tx_hw[ch]);
        CHECK(wd != NULL, "channel %d: descriptor %u points outside the driver's memory (%llx)", ch, tx_hw[ch],
              (unsigned long long)bd->dma);
        if (wd && tx_seen_n < 8192) {
            struct tx_seen *t = &txq[tx_seen_n++];
            u32 body0;

            memset(t, 0, sizeof(*t));
            t->ch = ch;
            memcpy(t->body, wd, 24);
            body0 = t->body[0];
            if (ch == RTW89_TXCH_CH12) {
                /* a command: the descriptor, then the command */
                CHECK(((body0 >> 16) & 0xf) == 12, "command on channel DMA %u", (body0 >> 16) & 0xf);
                CHECK(!(body0 & (1u << 7)), "command with a WD page");
                t->len = len - 24;
                memcpy(t->frame, wd + 24, t->len < sizeof(t->frame) ? t->len : sizeof(t->frame));
            } else {
                const int info = !!(body0 & (1u << 22));
                const u8 *wp = wd + 24 + (info ? 24 : 0);
                const u8 *addr = wp + 8;
                u16 alen, opt;
                u32 adma;
                u8 *frame;

                if (info)
                    memcpy(t->info, wd + 24, 24);
                memcpy(&t->wp_seq, wp, 2);
                memcpy(&alen, addr, 2);
                memcpy(&opt, addr + 2, 2);
                memcpy(&adma, addr + 4, 4);
                CHECK(t->wp_seq & 0x8000, "channel %d: WP info not valid", ch);
                CHECK(len == (u32)(24 + (info ? 24 : 0) + 8 + 8), "channel %d: WD page of %u bytes", ch, len);
                CHECK((opt & 0x3f) == 1 && (opt & 0x8000), "channel %d: address info option %04x", ch, opt);
                frame = dma_mem(adma, alen);
                CHECK(frame != NULL, "channel %d: frame outside the driver's memory", ch);
                CHECK(alen == (t->body[2] & 0x3fff), "channel %d: frame %u bytes, descriptor says %u", ch, alen,
                      t->body[2] & 0x3fff);
                t->len = alen;
                if (frame)
                    memcpy(t->frame, frame, alen < sizeof(t->frame) ? alen : sizeof(t->frame));
                /* the release report: sequence, status, queue */
                rpq_pending[rpq_n++] = (u32)(t->wp_seq & 0x7fff) << 16 | (u32)release_status << 13 |
                                       ((t->body[2] >> 17) & 0x1f) << 8;
                if (rpq_n == 512)
                    rpq_flush();
            }
        }
        tx_hw[ch] = (tx_hw[ch] + 1) % n;
    }
    rpq_flush();
}

static int rx_posted_dropped;

/* A packet into the next receive buffer, as the chip writes one: the BD
 * info word, then the packet. */
static void rx_post(int ring, const u8 *pkt, u32 len)
{
    struct rtw89_pci_rx_ring *r = &rtw89_the_dev.pci.rx_rings[ring];
    const u32 n = r->bd_ring.len;
    u32 info;
    u8 *buf;

    if ((rx_hw[ring] + 1) % n == rx_host[ring]) {
        rx_posted_dropped++;
        return;
    }
    buf = r->buf[rx_hw[ring]];
    CHECK(dma_mem(r->buf_dma[rx_hw[ring]], len + 4) == buf, "receive buffer %u's address is not its memory",
          rx_hw[ring]);
    info = (len + 4) | 1u << 15 | 1u << 14; /* write size, FS, LS */
    memcpy(buf, &info, 4);
    memcpy(buf + 4, pkt, len);
    rx_hw[ring] = (rx_hw[ring] + 1) % n;
}

/* -- the descriptors' fields, as Linux's txrx.h places them --------------------------------- */

static u32 field(u32 v, int hi, int lo)
{
    return (v >> lo) & ((hi - lo == 31) ? 0xffffffffu : ((1u << (hi - lo + 1)) - 1));
}

static u32 put(u32 v, int hi, int lo)
{
    return (v & ((1u << (hi - lo + 1)) - 1)) << lo;
}

/* A receive descriptor: dword0 length 13:0, shift 15:14, MAC info 23,
 * type 27:24, driver info 30:28, long 31; dword1 PPDU count 6:4, rate
 * 24:16, GI 27:25, bandwidth 31:30; dword3 address 1 match 0, CRC32 9,
 * ICV 10; dword4 (long) frame type 1:0, sequence 27:16. */
static u32 rx_desc(u8 *out, u32 pkt_len, u32 type, int is_long, int ppdu_cnt, u32 rate, int a1, int crc, int ftype,
                   int mac_info)
{
    u32 d[8] = {0};
    const u32 n = is_long ? 32 : 16;

    d[0] = put(pkt_len, 13, 0) | put(type, 27, 24) | (is_long ? 1u << 31 : 0) | (mac_info ? 1u << 23 : 0);
    d[1] = put((u32)ppdu_cnt, 6, 4) | put(rate, 24, 16);
    d[3] = (a1 ? 1u : 0) | (crc ? 1u << 9 : 0);
    d[4] = put((u32)ftype, 1, 0);
    memcpy(out, d, n);
    return n;
}

/* A PHY status report: header (valid 7, length/8 15:8, IE map 4:0, RSSI
 * average 31:24; RSSI A 7:0, B 15:8 of w1), then one IE01 (type 4:0,
 * frequency-domain RSSI 15:8, channel index 23:16). */
static u32 phy_sts(u8 *out, u8 rssi_a, u8 rssi_b, u8 rssi_avg, u8 rssi_fd, u8 ch_idx)
{
    u32 w[10] = {0};

    w[0] = put(RTW89_LEGACY_OFDM_PKT, 4, 0) | 1u << 7 | put(40 / 8, 15, 8) | put(rssi_avg, 31, 24);
    w[1] = put(rssi_a, 7, 0) | put(rssi_b, 15, 8);
    w[2] = put(1, 4, 0) | put(rssi_fd, 15, 8) | put(ch_idx, 23, 16);
    memcpy(out, w, 40);
    return 40;
}

/* -- the tests --------------------------------------------------------------------------- */

static u8 *read_file(const char *path, u32 *len)
{
    FILE *f = fopen(path, "rb");
    u8 *p;
    long n;

    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    p = malloc((size_t)n);
    if (p && fread(p, 1, (size_t)n, f) != (size_t)n) {
        free(p);
        p = NULL;
    }
    fclose(f);
    *len = (u32)n;
    return p;
}

static void dev_init(void)
{
    struct rtw89_dev *rtwdev = &rtw89_the_dev;

    rtw89_pci_free_rings(rtwdev);
    memset(rtwdev, 0, sizeof(*rtwdev));
    memset(regs, 0, sizeof(regs));
    memset(cfg_space, 0, sizeof(cfg_space));
    cfg_space[RTW89_PCIE_PHY_RATE] = 0x12; /* the link: 5 GT/s, one lane */
    memset(tx_hw, 0, sizeof(tx_hw));
    memset(tx_host, 0, sizeof(tx_host));
    memset(rx_hw, 0, sizeof(rx_hw));
    memset(rx_host, 0, sizeof(rx_host));
    memset(tx_stalled, 0, sizeof(tx_stalled));
    rtwdev->chip = &rtw8852b_chip_info;
    rtwdev->pci_info = &rtw8852b_pci_info;
    rtwdev->hci.type = RTW89_HCI_TYPE_PCIE;
    rtwdev->hal.rx_fltr = DEFAULT_AX_RX_FLTR;
    rtwdev->mac.qta_mode = RTW89_QTA_SCC;
    rtwdev->pci.mmap = NULL; /* register addresses are offsets */
    rtwdev->hal.cv = CHIP_CBV;
    rtwdev->efuse.rfe_type = 1;
    rtw89_core_rx_init(rtwdev);
}

static void test_firmware(void)
{
    struct rtw89_dev *rtwdev = &rtw89_the_dev;
    struct rtw89_fw_bin_info info;
    u32 len, i, ok_cuts = 0, total;
    u8 *file = read_file(FW_FILE, &len);
    u8 *copy;
    int ret;

    printf("firmware: %s\n", FW_FILE);
    CHECK(file != NULL, "cannot read %s (run from project/)", FW_FILE);
    if (!file)
        return;
    for (i = CHIP_CAV; i <= CHIP_CDV; i++) {
        dev_init();
        rtwdev->hal.cv = (u8)i;
        ret = rtw89_fw_recognize_nyrf(rtwdev, file, len);
        if (ret) {
            printf("  chip cut %c: no image (%d)\n", 'A' + i, ret);
            continue;
        }
        ok_cuts++;
        memset(&info, 0, sizeof(info));
        ret = rtw89_fw_hdr_parser(rtwdev, &rtwdev->fw.normal, &info);
        CHECK(ret == 0, "cut %c: header not parsed (%d)", 'A' + i, ret);
        total = info.hdr_len;
        for (u32 s = 0; s < info.section_num; s++)
            total += info.section_info[s].len;
        printf("  chip cut %c: firmware %u.%u.%u.%u, header v%u, %u bytes (%u of header, %u sections), "
               "%u bytes accounted for\n",
               'A' + i, rtwdev->fw.normal.major_ver, rtwdev->fw.normal.minor_ver, rtwdev->fw.normal.sub_ver,
               rtwdev->fw.normal.sub_idex, rtwdev->fw.normal.hdr_ver, rtwdev->fw.normal.size, info.hdr_len,
               info.section_num, total);
        CHECK(rtwdev->fw.normal.data >= file && rtwdev->fw.normal.data + rtwdev->fw.normal.size <= file + len,
              "image outside the file");
        CHECK(info.section_num >= 1 && info.section_num <= FWDL_SECTION_MAX_NUM, "%u sections", info.section_num);
        CHECK(rtwdev->fw.normal.hdr_ver == 0, "header version %u", rtwdev->fw.normal.hdr_ver);
        for (u32 s = 0; s < info.section_num; s++)
            CHECK(info.section_info[s].addr >= rtwdev->fw.normal.data &&
                      info.section_info[s].addr + info.section_info[s].len <=
                          rtwdev->fw.normal.data + rtwdev->fw.normal.size,
                  "section %u outside the image", s);
    }
    CHECK(ok_cuts >= 1, "no chip cut has an image");

    /* damaged copies: truncated, and the container's header scrambled */
    copy = malloc(len);
    srand(8852);
    for (i = 0; i < 3000; i++) {
        u32 n = i < 1000 ? (u32)rand() % (len + 1) : len;

        memcpy(copy, file, len);
        if (i >= 1000) {
            for (int k = 0; k < 1 + rand() % 8; k++)
                copy[(u32)rand() % (i < 2000 ? 256 : len)] = (u8)rand();
        }
        dev_init();
        rtwdev->hal.cv = CHIP_CBV;
        if (rtw89_fw_recognize_nyrf(rtwdev, copy, n) == 0) {
            memset(&info, 0, sizeof(info));
            if (rtwdev->fw.normal.data + rtwdev->fw.normal.size > copy + n)
                CHECK(0, "damaged copy %u: an image past the end of the file", i);
        }
    }
    free(copy);
    printf("  3000 damaged copies: none crashed%s\n", failures ? "" : ", none pointed past the end");
    free(file);
}

static void test_tables(void)
{
    struct rtw89_dev *rtwdev = &rtw89_the_dev;
    static const u8 ch2[] = {1, 6, 11, 13};
    static const u8 ch5[] = {36, 64, 100, 149};

    printf("tables:\n");
    dev_init();
    bb_writes = 0;
    rtw89_phy_init_bb_reg(rtwdev);
    printf("  baseband table, RFE type 1, cut B: %llu baseband register writes\n", (unsigned long long)bb_writes);
    CHECK(bb_writes > 900, "only %llu writes", (unsigned long long)bb_writes);
    /* {0x4004, 0xCA014000}, the table's one entry for 0x4004, lands in
     * the baseband's space */
    CHECK(regs[(0x10000 + 0x4004) / 4] == 0xCA014000, "BB 0x4004 is %08x", regs[(0x10000 + 0x4004) / 4]);

    rtwdev->rfe_parms = &rtw89_8852b_dflt_parms;
    rtwdev->rfe_parms->byr_tbl->load(rtwdev, rtwdev->rfe_parms->byr_tbl);
    for (u32 i = 0; i < sizeof(ch2); i++) {
        s8 l = rtw89_phy_read_txpwr_limit(rtwdev, RTW89_BAND_2G, RTW89_CHANNEL_WIDTH_20, RTW89_1TX, RTW89_RS_OFDM,
                                          RTW89_NONBF, ch2[i]);
        /* in the MAC's unit, half a dB */
        printf("  limit, 2.4 GHz channel %u, OFDM, one chain: %d.%d dBm\n", ch2[i], l / 2, (l % 2) * 5);
        CHECK(l > 0 && l <= 30 * 2, "channel %u limit %d", ch2[i], l);
    }
    for (u32 i = 0; i < sizeof(ch5); i++) {
        s8 l = rtw89_phy_read_txpwr_limit(rtwdev, RTW89_BAND_5G, RTW89_CHANNEL_WIDTH_20, RTW89_1TX, RTW89_RS_OFDM,
                                          RTW89_NONBF, ch5[i]);
        printf("  limit, 5 GHz channel %u, OFDM, one chain: %d.%d dBm\n", ch5[i], l / 2, (l % 2) * 5);
        CHECK(l > 0 && l <= 30 * 2, "channel %u limit %d", ch5[i], l);
    }
}

static void test_tx_desc(void)
{
    struct rtw89_dev *rtwdev = &rtw89_the_dev;
    struct rtw89_tx_desc_info d;
    u32 wd[12];

    printf("transmit descriptors:\n");
    dev_init();

    /* a management frame, as main.c describes one on 2.4 GHz */
    memset(&d, 0, sizeof(d));
    memset(wd, 0, sizeof(wd));
    d.pkt_size = 70;
    d.seq = 0x123;
    d.wd_page = true;
    d.en_wd_info = true;
    d.qsel = RTW89_TX_QSEL_B0_MGMT;
    d.ch_dma = rtw89_core_get_ch_dma(rtwdev, d.qsel);
    d.hw_ssn_sel = RTW89_MGMT_HW_SSN_SEL;
    d.hw_seq_mode = RTW89_MGMT_HW_SEQ_MODE;
    d.use_rate = true;
    d.dis_data_fb = true;
    d.data_rate = RTW89_HW_RATE_CCK1;
    rtw89_core_fill_txdesc(rtwdev, &d, wd);
    CHECK(d.ch_dma == 8, "management on DMA channel %u", d.ch_dma);
    CHECK(field(wd[0], 19, 16) == 8, "body0 channel DMA %u", field(wd[0], 19, 16));
    CHECK(wd[0] & 1u << 22, "body0 WD info not enabled");
    CHECK(wd[0] & 1u << 7, "body0 WD page not set");
    CHECK(field(wd[0], 3, 2) == 1 && field(wd[0], 1, 0) == 1, "body0 hardware sequence %u/%u", field(wd[0], 3, 2),
          field(wd[0], 1, 0));
    CHECK(field(wd[2], 13, 0) == 70, "body2 size %u", field(wd[2], 13, 0));
    CHECK(field(wd[2], 22, 17) == 0x12, "body2 queue %02x", field(wd[2], 22, 17));
    CHECK(field(wd[3], 11, 0) == 0x123, "body3 sequence %03x", field(wd[3], 11, 0));
    CHECK(wd[6] & 1u << 30, "info0 fixed rate not set");
    CHECK(wd[6] & 1u << 10, "info0 fallback not disabled");
    CHECK(field(wd[6], 24, 16) == RTW89_HW_RATE_CCK1, "info0 rate %03x", field(wd[6], 24, 16));
    printf("  management frame: %08x %08x %08x %08x / %08x %08x %08x\n", wd[0], wd[1], wd[2], wd[3], wd[6], wd[7],
           wd[8]);

    /* a QoS data frame, voice */
    memset(&d, 0, sizeof(d));
    memset(wd, 0, sizeof(wd));
    d.pkt_size = 1500;
    d.seq = 0xabc;
    d.wd_page = true;
    d.en_wd_info = true;
    d.tid_indicate = rtw89_core_get_tid_indicate(rtwdev, 6);
    d.qsel = rtw89_core_get_qsel(rtwdev, 6);
    d.ch_dma = rtw89_core_get_ch_dma(rtwdev, d.qsel);
    d.data_retry_lowest_rate = RTW89_HW_RATE_OFDM6;
    d.hdr_llc_len = 26 >> 1;
    rtw89_core_fill_txdesc(rtwdev, &d, wd);
    CHECK(d.ch_dma == RTW89_TXCH_ACH3, "voice on DMA channel %u", d.ch_dma);
    CHECK(field(wd[0], 15, 11) == 13, "body0 header length %u", field(wd[0], 15, 11));
    CHECK(field(wd[2], 22, 17) == RTW89_TX_QSEL_VO_0, "body2 queue %02x", field(wd[2], 22, 17));
    CHECK(field(wd[2], 13, 0) == 1500, "body2 size %u", field(wd[2], 13, 0));
    CHECK(!(wd[6] & 1u << 30), "info0 data at a fixed rate");
    CHECK(field(wd[7], 24, 16) == RTW89_HW_RATE_OFDM6, "info1 lowest rate %03x", field(wd[7], 24, 16));
    printf("  data frame (voice): %08x %08x %08x %08x / %08x %08x %08x\n", wd[0], wd[1], wd[2], wd[3], wd[6], wd[7],
           wd[8]);
}

static void rings_up(void)
{
    struct rtw89_dev *rtwdev = &rtw89_the_dev;
    int ret;

    dev_init();
    ret = rtw89_pci_alloc_rings(rtwdev);
    CHECK(ret == 0, "rings not allocated (%d)", ret);
    ret = rtw89_pci_ops_mac_pre_init_ax(rtwdev);
    CHECK(ret == 0, "interface set-up failed (%d): %s", ret, last_log);
}

static void test_rings(void)
{
    struct rtw89_dev *rtwdev = &rtw89_the_dev;
    struct rtw89_pci *pci = &rtwdev->pci;
    u8 frame[2048];
    int ret, refused = 0;

    printf("rings:\n");
    rings_up();
    for (int i = 0; i < RTW89_TXCH_NUM; i++) {
        const struct rtw89_pci_dma_ring *bd = &pci->tx_rings[i].bd_ring;

        if (!bd->head)
            continue;
        CHECK((regs[bd->addr.num / 4] >> ((bd->addr.num & 3) * 8) & 0xffff) == bd->len,
              "channel %d: ring size register %u", i, regs[bd->addr.num / 4] >> ((bd->addr.num & 3) * 8) & 0xffff);
        CHECK(regs[bd->addr.desa_l / 4] == (u32)bd->dma, "channel %d: ring address register %08x, ring at %08x", i,
              regs[bd->addr.desa_l / 4], (u32)bd->dma);
    }
    for (int i = 0; i < RTW89_RXCH_NUM; i++) {
        const struct rtw89_pci_dma_ring *bd = &pci->rx_rings[i].bd_ring;

        CHECK(regs[bd->addr.desa_l / 4] == (u32)bd->dma, "receive ring %d: address register %08x", i,
              regs[bd->addr.desa_l / 4]);
    }
    printf("  set-up before the MAC's ran; ring registers hold the rings' sizes and addresses\n");

    /* a thousand management and data frames, of every length */
    tx_seen_n = 0;
    tx_status_seen = 0;
    for (int i = 0; i < 1000; i++) {
        struct rtw89_tx_desc_info d;
        const u32 len = 24 + (u32)(i * 37) % 1500;

        memset(&d, 0, sizeof(d));
        for (u32 k = 0; k < len; k++)
            frame[k] = (u8)(i + k);
        d.pkt_size = (u16)len;
        d.wd_page = true;
        d.en_wd_info = true;
        d.qsel = i % 3 ? RTW89_TX_QSEL_BE_0 : RTW89_TX_QSEL_B0_MGMT;
        d.ch_dma = rtw89_core_get_ch_dma(rtwdev, d.qsel);
        ret = rtw89_pci_tx_frame(rtwdev, &d, frame, len);
        CHECK(ret == 0, "frame %d refused (%d)", i, ret);
        if (i % 7 == 0)
            rtw89_pci_poll_rpq(rtwdev);
        if (tx_seen_n) {
            const struct tx_seen *t = &txq[tx_seen_n - 1];

            CHECK(t->len == len && memcmp(t->frame, frame, len) == 0, "frame %d: the chip read other bytes", i);
            CHECK(t->ch == d.ch_dma, "frame %d on channel %d", i, t->ch);
        }
    }
    rtw89_pci_poll_rpq(rtwdev);
    CHECK(tx_seen_n == 1000, "the chip saw %d frames", tx_seen_n);
    CHECK(tx_status_seen == 1000, "%u release reports came back", tx_status_seen);
    CHECK(pci->tx_rings[RTW89_TXCH_ACH0].wd_busy == 0 && pci->tx_rings[RTW89_TXCH_CH8].wd_busy == 0,
          "pages still the chip's: %u, %u", pci->tx_rings[RTW89_TXCH_ACH0].wd_busy,
          pci->tx_rings[RTW89_TXCH_CH8].wd_busy);
    printf("  1000 frames sent across the rings' ends: each read back whole, each page released\n");

    /* the chip stops: the pages run out, and then frames are refused */
    tx_stalled[RTW89_TXCH_ACH0] = 1;
    for (int i = 0; i < 100; i++) {
        struct rtw89_tx_desc_info d;

        memset(&d, 0, sizeof(d));
        d.pkt_size = 100;
        d.wd_page = true;
        d.en_wd_info = true;
        d.qsel = RTW89_TX_QSEL_BE_0;
        d.ch_dma = RTW89_TXCH_ACH0;
        if (rtw89_pci_tx_frame(rtwdev, &d, frame, 100) != 0)
            refused++;
    }
    CHECK(refused == 100 - RTW89_NYRF_TXWD_NUM, "%d of 100 refused with the chip stopped", refused);
    tx_stalled[RTW89_TXCH_ACH0] = 0;
    tx_consume(RTW89_TXCH_ACH0);
    rtw89_pci_poll_rpq(rtwdev);
    CHECK(pci->tx_rings[RTW89_TXCH_ACH0].wd_busy == 0, "%u pages still busy after the chip caught up",
          pci->tx_rings[RTW89_TXCH_ACH0].wd_busy);
    printf("  a stopped chip: %d frames taken (its pages), %d refused, all released when it went on\n",
           100 - refused, refused);

    /* firmware commands: 2000 of them, across the ring's end */
    tx_seen_n = 0;
    for (int i = 0; i < 2000; i++) {
        struct rtw89_tx_desc_info d;
        const u32 len = 8 + (u32)(i * 13) % 2020;

        memset(&d, 0, sizeof(d));
        for (u32 k = 0; k < len; k++)
            frame[k] = (u8)(i * 3 + k);
        d.pkt_size = (u16)len;
        d.ch_dma = RTW89_DMA_H2C;
        d.fw_dl = i & 1;
        ret = rtw89_pci_h2c_write(rtwdev, &d, frame, len);
        CHECK(ret == 0, "command %d refused (%d)", i, ret);
        CHECK(tx_seen_n && txq[tx_seen_n - 1].len == len && memcmp(txq[tx_seen_n - 1].frame, frame, len) == 0,
              "command %d: the chip read other bytes", i);
        CHECK(tx_seen_n && !!(txq[tx_seen_n - 1].body[0] & 1u << 20) == (i & 1), "command %d: download bit", i);
    }
    printf("  2000 firmware commands across their ring's end, each read back whole\n");

    /* the firmware stops taking commands: the ring fills, and refuses */
    tx_stalled[RTW89_TXCH_CH12] = 1;
    refused = 0;
    for (int i = 0; i < 300; i++) {
        struct rtw89_tx_desc_info d;

        memset(&d, 0, sizeof(d));
        d.pkt_size = 16;
        d.ch_dma = RTW89_DMA_H2C;
        if (rtw89_pci_h2c_write(rtwdev, &d, frame, 16) != 0)
            refused++;
    }
    CHECK(refused == 300 - (256 - 1 - RTW89_PCI_MULTITAG), "%d of 300 commands refused", refused);
    tx_stalled[RTW89_TXCH_CH12] = 0;
    tx_consume(RTW89_TXCH_CH12);
    printf("  a stopped firmware: %d commands taken, %d refused\n", 300 - refused, refused);

    /* a frame that the H2C helper builds: the join command, through fw.c */
    tx_seen_n = 0;
    set_bit(RTW89_FLAG_POWERON, rtwdev->flags); /* (commands to a chip that is off are dropped) */
    ether_addr_copy(rtwdev->vif.mac_addr, (const u8 *)"\x02\x11\x22\x33\x44\x55");
    ret = rtw89_fw_h2c_join_info(rtwdev, &rtwdev->vif, NULL, true);
    CHECK(ret == 0 && tx_seen_n == 1, "join command not sent (%d, %d)", ret, tx_seen_n);
    if (tx_seen_n == 1) {
        u32 h0;

        memcpy(&h0, txq[0].frame, 4);
        CHECK(field(h0, 1, 0) == H2C_CAT_MAC && field(h0, 7, 2) == H2C_CL_MAC_MEDIA_RPT &&
                  field(h0, 15, 8) == H2C_FUNC_MAC_JOININFO,
              "join command header %08x", h0);
        printf("  the join command reaches the chip with its header: %08x\n", h0);
    }
}

static void test_isr(void)
{
    struct rtw89_dev *rtwdev = &rtw89_the_dev;

    printf("the chip's error status:\n");
    dev_init();
    regs[R_AX_PCIE_HISR00 / 4] = 0xffffffffu & ~(u32)0x80000000u; /* every PCIe event but none fatal */
    CHECK(rtw89_pci_check_isr(rtwdev) == 0, "PCIe events taken for a failure");
    CHECK(rtwdev->pci.rdu == 1, "descriptors running out not counted");
    CHECK(regs[R_AX_PCIE_HISR00 / 4] == (0x7fffffffu & ~(u32)(B_AX_TXDMA_STUCK_INT_EN | B_AX_RXDMA_INT_EN |
          B_AX_RXP1DMA_INT_EN | B_AX_RPQDMA_INT_EN | B_AX_RXDMA_STUCK_INT_EN | B_AX_RDU_INT_EN |
          B_AX_RPQBD_FULL_INT_EN | B_AX_HS0ISR_IND_INT_EN)), "other bits cleared: %08x", regs[R_AX_PCIE_HISR00 / 4]);
    regs[R_AX_HISR0 / 4] = B_AX_WDT_TIMEOUT_INT_EN;
    CHECK(rtw89_pci_check_isr(rtwdev) == 0, "the watchdog bit, which Linux masks for this chip, stopped it");
    regs[R_AX_HISR0 / 4] |= B_AX_HALT_C2H_INT_EN;
    CHECK(rtw89_pci_check_isr(rtwdev) != 0, "a halted firmware not noticed");
    CHECK(regs[R_AX_HISR0 / 4] == B_AX_WDT_TIMEOUT_INT_EN, "HISR0 left %08x", regs[R_AX_HISR0 / 4]);
    printf("  events of the rings counted, not fatal; a halted firmware noticed; only those bits cleared\n");
}

static void test_rx(void)
{
    struct rtw89_dev *rtwdev = &rtw89_the_dev;
    u8 pkt[4096], mgmt[64];
    u32 n, delivered_rssi = 0;
    int i;

    printf("receiving:\n");
    rings_up();
    rx_count = 0;

    /* 600 PPDUs: a beacon with a long descriptor, then its PHY status;
     * every third with the frequency-domain level (to this radio) */
    for (i = 0; i < 600; i++) {
        const int to_self = i % 3 == 0;
        const int cnt = i & 7;

        memset(mgmt, 0, sizeof(mgmt));
        mgmt[0] = 0x80; /* beacon */
        mgmt[24] = (u8)i;
        n = rx_desc(pkt, sizeof(mgmt) + 4, RTW89_CORE_RX_TYPE_WIFI, 1, cnt, RTW89_HW_RATE_OFDM6, to_self, 0, 0, 0);
        memcpy(pkt + n, mgmt, sizeof(mgmt));
        memset(pkt + n + sizeof(mgmt), 0xee, 4); /* the FCS */
        rx_post(RTW89_RXCH_RXQ, pkt, n + sizeof(mgmt) + 4);

        n = rx_desc(pkt, 40, RTW89_CORE_RX_TYPE_PPDU_STAT, 0, cnt, RTW89_HW_RATE_OFDM6, to_self, 0, 0, 0);
        /* path A 2*(110-40), path B 2*(110-50), average 130; FD level 150 */
        n += phy_sts(pkt + n, 140, 120, 130, 150, 6);
        rx_post(RTW89_RXCH_RXQ, pkt, n);
        if (i % 20 == 19)
            while (rtw89_pci_poll_rx(rtwdev, 64) > 0)
                ;
    }
    while (rtw89_pci_poll_rx(rtwdev, 64) > 0)
        ;
    CHECK(rx_count == 600, "%d beacons delivered", rx_count);
    for (i = 0; i < rx_count && i < RX_MAX; i++) {
        const int to_self = i % 3 == 0;
        const int want = to_self ? (160 >> 1) - 110 : (140 >> 1) - 110;

        CHECK(rx_seen[i].len == sizeof(mgmt) + 4, "beacon %d: %u bytes", i, rx_seen[i].len);
        CHECK(rx_seen[i].data[0] == 0x80 && rx_seen[i].data[24] == (u8)i, "beacon %d: other bytes", i);
        CHECK(rx_seen[i].rssi == want, "beacon %d: %d dBm, not %d", i, rx_seen[i].rssi, want);
        delivered_rssi += rx_seen[i].rssi == want;
    }
    printf("  600 beacons, each with its PHY status: delivered in order, whole, %u at the right signal "
           "(-30 dBm to this radio, -40 to others)\n", delivered_rssi);

    /* frames with a short descriptor go up at once, with no signal; a CRC
     * error is marked; a C2H is the firmware's; a runt is dropped */
    rx_count = 0;
    for (i = 0; i < 500; i++) {
        const u32 len = 28 + (u32)(i * 11) % 1500;

        for (u32 k = 0; k < len; k++)
            pkt[64 + k] = (u8)(k ^ i);
        pkt[64] = 0x08; /* data */
        n = rx_desc(pkt, len, RTW89_CORE_RX_TYPE_WIFI, 0, 0, RTW89_HW_RATE_OFDM6, 1, i % 50 == 0, 2, 0);
        memmove(pkt + n, pkt + 64, len);
        rx_post(RTW89_RXCH_RXQ, pkt, n + len);
        if (i % 10 == 9)
            rtw89_pci_poll_rx(rtwdev, 64);
    }
    while (rtw89_pci_poll_rx(rtwdev, 64) > 0)
        ;
    CHECK(rx_count == 500, "%d data frames delivered", rx_count);
    {
        int crc = 0;

        for (i = 0; i < rx_count && i < RX_MAX; i++)
            crc += rx_seen[i].desc.crc32_err;
        CHECK(crc == 10, "%d frames marked CRC errors", crc);
    }
    printf("  500 data frames with short descriptors, across the ring's end: delivered at once, 10 CRC "
           "errors marked\n");

    /* a packet whose length does not fit its buffer is not delivered */
    rx_count = 0;
    n = rx_desc(pkt, 3000, RTW89_CORE_RX_TYPE_WIFI, 0, 0, 0, 1, 0, 2, 0);
    rx_post(RTW89_RXCH_RXQ, pkt, n + 100); /* says 3000, has 100 */
    rtw89_pci_poll_rx(rtwdev, 64);
    CHECK(rx_count == 0, "a short packet was delivered");
    CHECK(rtwdev->pci.rx_rings[RTW89_RXCH_RXQ].errors == 1, "%llu errors counted",
          (unsigned long long)rtwdev->pci.rx_rings[RTW89_RXCH_RXQ].errors);
    printf("  a packet longer than what the chip wrote: counted, not delivered\n");

    /* the firmware's report: counted by category */
    {
        u32 before[3], after[3], w[4] = {0};

        rtw89_fw_c2h_counts(before);
        w[0] = put(RTW89_C2H_CAT_MAC, 1, 0) | put(RTW89_MAC_C2H_CLASS_INFO, 7, 2) |
               put(RTW89_MAC_C2H_FUNC_DONE_ACK, 15, 8);
        n = rx_desc(pkt, 16, RTW89_CORE_RX_TYPE_C2H, 0, 0, 0, 0, 0, 0, 0);
        memcpy(pkt + n, w, 16);
        rx_post(RTW89_RXCH_RXQ, pkt, n + 16);
        rtw89_pci_poll_rx(rtwdev, 64);
        rtw89_fw_c2h_counts(after);
        CHECK(after[RTW89_C2H_CAT_MAC] == before[RTW89_C2H_CAT_MAC] + 1, "the firmware's report not counted");
        printf("  a firmware report goes to fw.c, not to the station\n");
    }
}

int main(int argc, char **argv)
{
    verbose = argc > 1 && strcmp(argv[1], "-v") == 0;
    rx_seen = calloc(RX_MAX, sizeof(*rx_seen));
    txq = calloc(8192, sizeof(*txq));
    test_firmware();
    test_tables();
    test_tx_desc();
    test_rings();
    test_rx();
    test_isr();
    rtw89_pci_free_rings(&rtw89_the_dev);
    CHECK(rx_posted_dropped == 0, "%d packets found the receive ring full", rx_posted_dropped);
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
