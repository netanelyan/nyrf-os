/* The PCI Express interface: the chip's registers, its configuration
 * space, and the DMA rings that frames, firmware commands and reports
 * travel through.
 *
 * The first part is Linux's pci.c (v6.12), the AX generation's path for
 * the 8852BE (rtw8852be.c's rtw8852b_pci_info): register access with the
 * CMAC's clock workaround, the MDIO and DBI side doors, the reference
 * clock's auto-calibration, the interface's set-up before and after the
 * MAC's (rtw89_pci_ops_mac_pre_init_ax / _post_init_ax), the latency
 * tolerance reporting, and the ring registers. Configuration space below
 * 0x100 is read through nyrf's legacy ports; above it, where nyrf cannot
 * reach, the access fails and Realtek's own fallback through the chip's
 * DBI window takes over, as Linux does when its own access fails.
 *
 * The second part is this driver's, and does what Linux's ring code does
 * with buffers of its own instead of socket buffers: see below.
 *
 * Copyright(c) 2020  Realtek Corporation
 *
 * Dual-licensed GPL-2.0 OR BSD-3-Clause by Realtek; used here under the
 * BSD-3-Clause terms, whose text is in rtw89.h. */

#include "core.h"

#include <kernel/disk.h>
#include <kernel/pci.h>
#include <kernel/pmm.h>
#include <kernel/vmm.h>

/* -- the registers, and configuration space --------------------------------------------- */

#ifdef NYRF_RTW89_HOST
/* The host test stands a simulated chip behind these. */
u32  rtw89_sim_read32(u32 addr);
void rtw89_sim_write(u32 addr, u32 data, int bytes);
void *rtw89_sim_dma_alloc(u32 size, dma_addr_t *dma);
void  rtw89_sim_dma_free_all(void);
static inline u8 readb(const volatile void *a) { return (u8)rtw89_sim_read32((u32)(uintptr_t)a); }
static inline u16 readw(const volatile void *a) { return (u16)rtw89_sim_read32((u32)(uintptr_t)a); }
static inline u32 readl(const volatile void *a) { return rtw89_sim_read32((u32)(uintptr_t)a); }
static inline void writeb(u8 v, volatile void *a) { rtw89_sim_write((u32)(uintptr_t)a, v, 1); }
static inline void writew(u16 v, volatile void *a) { rtw89_sim_write((u32)(uintptr_t)a, v, 2); }
static inline void writel(u32 v, volatile void *a) { rtw89_sim_write((u32)(uintptr_t)a, v, 4); }
#else
/* BAR2, mapped uncached: every access goes to the chip, in order. */
static inline u8 readb(const volatile void *a) { return *(const volatile u8 *)a; }
static inline u16 readw(const volatile void *a) { return *(const volatile u16 *)a; }
static inline u32 readl(const volatile void *a) { return *(const volatile u32 *)a; }
static inline void writeb(u8 v, volatile void *a) { *(volatile u8 *)a = v; }
static inline void writew(u16 v, volatile void *a) { *(volatile u16 *)a = v; }
static inline void writel(u32 v, volatile void *a) { *(volatile u32 *)a = v; }
#endif

/* Linux's pci_read_config_byte() and pci_write_config_byte(), for the
 * one function this driver owns. The legacy ports reach the first 256
 * bytes; past them this fails, which sends Realtek's code to DBI. */
static int pci_read_config_byte(const void *pdev, u16 addr, u8 *value)
{
#ifdef NYRF_RTW89_HOST
    (void)pdev, (void)addr, (void)value;
    return -EIO;
#else
    const pci_dev_t *d = pdev;
    u32 v;

    if (!d || addr >= 0x100)
        return -EIO;
    v = pci_read(d->bus, d->dev, d->fn, addr & ~3);
    *value = (u8)(v >> ((addr & 3) * 8));
    return 0;
#endif
}

static int pci_write_config_byte(const void *pdev, u16 addr, u8 data)
{
#ifdef NYRF_RTW89_HOST
    (void)pdev, (void)addr, (void)data;
    return -EIO;
#else
    const pci_dev_t *d = pdev;
    u32 v;

    if (!d || addr >= 0x100)
        return -EIO;
    v = pci_read(d->bus, d->dev, d->fn, addr & ~3);
    v &= ~(0xffu << ((addr & 3) * 8));
    v |= (u32)data << ((addr & 3) * 8);
    pci_write(d->bus, d->dev, d->fn, addr & ~3, v);
    return 0;
#endif
}

static void rtw89_pci_ops_reset(struct rtw89_dev *rtwdev);

static int rtw89_pci_rst_bdram_ax(struct rtw89_dev *rtwdev)
{
    u32 val;
    int ret;

    rtw89_write32_set(rtwdev, R_AX_PCIE_INIT_CFG1, B_AX_RST_BDRAM);

    ret = read_poll_timeout_atomic(rtw89_read32, val, !(val & B_AX_RST_BDRAM),
                       1, RTW89_PCI_POLL_BDRAM_RST_CNT, false,
                       rtwdev, R_AX_PCIE_INIT_CFG1);

    return ret;
}

static u32 rtw89_pci_dma_recalc(struct rtw89_dev *rtwdev,
                struct rtw89_pci_dma_ring *bd_ring,
                u32 cur_idx, bool tx)
{
    const struct rtw89_pci_info *info = rtwdev->pci_info;
    u32 cnt, cur_rp, wp, rp, len;

    rp = bd_ring->rp;
    wp = bd_ring->wp;
    len = bd_ring->len;

    cur_rp = FIELD_GET(TXBD_HW_IDX_MASK, cur_idx);
    if (tx) {
        cnt = cur_rp >= rp ? cur_rp - rp : len - (rp - cur_rp);
    } else {
        if (info->rx_ring_eq_is_full)
            wp += 1;

        cnt = cur_rp >= wp ? cur_rp - wp : len - (wp - cur_rp);
    }

    bd_ring->rp = cur_rp;

    return cnt;
}

static u32 rtw89_pci_txbd_recalc(struct rtw89_dev *rtwdev,
                 struct rtw89_pci_tx_ring *tx_ring)
{
    struct rtw89_pci_dma_ring *bd_ring = &tx_ring->bd_ring;
    u32 addr_idx = bd_ring->addr.idx;
    u32 cnt, idx;

    idx = rtw89_read32(rtwdev, addr_idx);
    cnt = rtw89_pci_dma_recalc(rtwdev, bd_ring, idx, true);

    return cnt;
}

static u32 rtw89_pci_rxbd_recalc(struct rtw89_dev *rtwdev,
                 struct rtw89_pci_rx_ring *rx_ring)
{
    struct rtw89_pci_dma_ring *bd_ring = &rx_ring->bd_ring;
    u32 addr_idx = bd_ring->addr.idx;
    u32 cnt, idx;

    idx = rtw89_read32(rtwdev, addr_idx);
    cnt = rtw89_pci_dma_recalc(rtwdev, bd_ring, idx, false);

    return cnt;
}

static void rtw89_pci_ctrl_txdma_ch_ax(struct rtw89_dev *rtwdev, bool enable)
{
    const struct rtw89_pci_info *info = rtwdev->pci_info;
    const struct rtw89_reg_def *dma_stop1 = &info->dma_stop1;
    const struct rtw89_reg_def *dma_stop2 = &info->dma_stop2;

    if (enable) {
        rtw89_write32_clr(rtwdev, dma_stop1->addr, dma_stop1->mask);
        if (dma_stop2->addr)
            rtw89_write32_clr(rtwdev, dma_stop2->addr, dma_stop2->mask);
    } else {
        rtw89_write32_set(rtwdev, dma_stop1->addr, dma_stop1->mask);
        if (dma_stop2->addr)
            rtw89_write32_set(rtwdev, dma_stop2->addr, dma_stop2->mask);
    }
}

static void rtw89_pci_ctrl_txdma_fw_ch_ax(struct rtw89_dev *rtwdev, bool enable)
{
    const struct rtw89_pci_info *info = rtwdev->pci_info;
    const struct rtw89_reg_def *dma_stop1 = &info->dma_stop1;

    if (enable)
        rtw89_write32_clr(rtwdev, dma_stop1->addr, B_AX_STOP_CH12);
    else
        rtw89_write32_set(rtwdev, dma_stop1->addr, B_AX_STOP_CH12);
}

static u32 rtw89_pci_get_avail_txbd_num(struct rtw89_pci_tx_ring *ring)
{
    struct rtw89_pci_dma_ring *bd_ring = &ring->bd_ring;

    /* reserved 1 desc check ring is full or not */
    if (bd_ring->rp > bd_ring->wp)
        return bd_ring->rp - bd_ring->wp - 1;

    return bd_ring->len - (bd_ring->wp - bd_ring->rp) - 1;
}

u32 rtw89_pci_fill_txaddr_info(struct rtw89_dev *rtwdev,
                   void *txaddr_info_addr, u32 total_len,
                   dma_addr_t dma, u8 *add_info_nr)
{
    struct rtw89_pci_tx_addr_info_32 *txaddr_info = txaddr_info_addr;
    __le16 option;

    txaddr_info->length = cpu_to_le16(total_len);
    option = cpu_to_le16(RTW89_PCI_ADDR_MSDU_LS | RTW89_PCI_ADDR_NUM(1));
    option |= le16_encode_bits(upper_32_bits(dma), RTW89_PCI_ADDR_HIGH_MASK);
    txaddr_info->option = option;
    txaddr_info->dma = cpu_to_le32(dma);

    *add_info_nr = 1;

    return sizeof(*txaddr_info);
}

static void rtw89_pci_init_wp_16sel(struct rtw89_dev *rtwdev)
{
    const struct rtw89_pci_info *info = rtwdev->pci_info;
    u32 addr = info->wp_sel_addr;
    u32 val;
    int i;

    if (!info->wp_sel_addr)
        return;

    for (i = 0; i < 16; i += 4) {
        val = u32_encode_bits(i + 0, MASKBYTE0) |
              u32_encode_bits(i + 1, MASKBYTE1) |
              u32_encode_bits(i + 2, MASKBYTE2) |
              u32_encode_bits(i + 3, MASKBYTE3);
        rtw89_write32(rtwdev, addr + i, val);
    }
}

static void rtw89_pci_reset_trx_rings(struct rtw89_dev *rtwdev)
{
    struct rtw89_pci *rtwpci = &rtwdev->pci;
    const struct rtw89_pci_info *info = rtwdev->pci_info;
    const struct rtw89_pci_bd_ram *bd_ram_table = *info->bd_ram_table;
    struct rtw89_pci_tx_ring *tx_ring;
    struct rtw89_pci_rx_ring *rx_ring;
    struct rtw89_pci_dma_ring *bd_ring;
    const struct rtw89_pci_bd_ram *bd_ram;
    u32 addr_num;
    u32 addr_idx;
    u32 addr_bdram;
    u32 addr_desa_l;
    u32 val32;
    int i;

    for (i = 0; i < RTW89_TXCH_NUM; i++) {
        if (info->tx_dma_ch_mask & BIT(i))
            continue;

        tx_ring = &rtwpci->tx_rings[i];
        bd_ring = &tx_ring->bd_ring;
        bd_ram = bd_ram_table ? &bd_ram_table[i] : NULL;
        addr_num = bd_ring->addr.num;
        addr_bdram = bd_ring->addr.bdram;
        addr_desa_l = bd_ring->addr.desa_l;
        bd_ring->wp = 0;
        bd_ring->rp = 0;

        rtw89_write16(rtwdev, addr_num, bd_ring->len);
        if (addr_bdram && bd_ram) {
            val32 = FIELD_PREP(BDRAM_SIDX_MASK, bd_ram->start_idx) |
                FIELD_PREP(BDRAM_MAX_MASK, bd_ram->max_num) |
                FIELD_PREP(BDRAM_MIN_MASK, bd_ram->min_num);

            rtw89_write32(rtwdev, addr_bdram, val32);
        }
        rtw89_write32(rtwdev, addr_desa_l, bd_ring->dma);
        rtw89_write32(rtwdev, addr_desa_l + 4, upper_32_bits(bd_ring->dma));
    }

    for (i = 0; i < RTW89_RXCH_NUM; i++) {
        rx_ring = &rtwpci->rx_rings[i];
        bd_ring = &rx_ring->bd_ring;
        addr_num = bd_ring->addr.num;
        addr_idx = bd_ring->addr.idx;
        addr_desa_l = bd_ring->addr.desa_l;
        if (info->rx_ring_eq_is_full)
            bd_ring->wp = bd_ring->len - 1;
        else
            bd_ring->wp = 0;
        bd_ring->rp = 0;

        rtw89_write16(rtwdev, addr_num, bd_ring->len);
        rtw89_write32(rtwdev, addr_desa_l, bd_ring->dma);
        rtw89_write32(rtwdev, addr_desa_l + 4, upper_32_bits(bd_ring->dma));

        if (info->rx_ring_eq_is_full)
            rtw89_write16(rtwdev, addr_idx, bd_ring->wp);
    }

    rtw89_pci_init_wp_16sel(rtwdev);
}

static u32 rtw89_pci_ops_read32_cmac(struct rtw89_dev *rtwdev, u32 addr)
{
    struct rtw89_pci *rtwpci = &rtwdev->pci;
    u32 val = readl(rtwpci->mmap + addr);
    int count;

    for (count = 0; ; count++) {
        if (val != RTW89_R32_DEAD)
            return val;
        if (count >= MAC_REG_POOL_COUNT) {
            rtw89_warn(rtwdev, "addr %#x = %#x\n", addr, val);
            return RTW89_R32_DEAD;
        }
        rtw89_pci_ops_write32(rtwdev, R_AX_CK_EN, B_AX_CMAC_ALLCKEN);
        val = readl(rtwpci->mmap + addr);
    }

    return val;
}

u8 rtw89_pci_ops_read8(struct rtw89_dev *rtwdev, u32 addr)
{
    struct rtw89_pci *rtwpci = &rtwdev->pci;
    u32 addr32, val32, shift;

    if (!ACCESS_CMAC(addr))
        return readb(rtwpci->mmap + addr);

    addr32 = addr & ~0x3;
    shift = (addr & 0x3) * 8;
    val32 = rtw89_pci_ops_read32_cmac(rtwdev, addr32);
    return val32 >> shift;
}

u16 rtw89_pci_ops_read16(struct rtw89_dev *rtwdev, u32 addr)
{
    struct rtw89_pci *rtwpci = &rtwdev->pci;
    u32 addr32, val32, shift;

    if (!ACCESS_CMAC(addr))
        return readw(rtwpci->mmap + addr);

    addr32 = addr & ~0x3;
    shift = (addr & 0x3) * 8;
    val32 = rtw89_pci_ops_read32_cmac(rtwdev, addr32);
    return val32 >> shift;
}

u32 rtw89_pci_ops_read32(struct rtw89_dev *rtwdev, u32 addr)
{
    struct rtw89_pci *rtwpci = &rtwdev->pci;

    if (!ACCESS_CMAC(addr))
        return readl(rtwpci->mmap + addr);

    return rtw89_pci_ops_read32_cmac(rtwdev, addr);
}

void rtw89_pci_ops_write8(struct rtw89_dev *rtwdev, u32 addr, u8 data)
{
    struct rtw89_pci *rtwpci = &rtwdev->pci;

    writeb(data, rtwpci->mmap + addr);
}

void rtw89_pci_ops_write16(struct rtw89_dev *rtwdev, u32 addr, u16 data)
{
    struct rtw89_pci *rtwpci = &rtwdev->pci;

    writew(data, rtwpci->mmap + addr);
}

void rtw89_pci_ops_write32(struct rtw89_dev *rtwdev, u32 addr, u32 data)
{
    struct rtw89_pci *rtwpci = &rtwdev->pci;

    writel(data, rtwpci->mmap + addr);
}

static void rtw89_pci_ctrl_dma_trx(struct rtw89_dev *rtwdev, bool enable)
{
    const struct rtw89_pci_info *info = rtwdev->pci_info;

    if (enable)
        rtw89_write32_set(rtwdev, info->init_cfg_reg,
                  info->rxhci_en_bit | info->txhci_en_bit);
    else
        rtw89_write32_clr(rtwdev, info->init_cfg_reg,
                  info->rxhci_en_bit | info->txhci_en_bit);
}

static void rtw89_pci_ctrl_dma_io(struct rtw89_dev *rtwdev, bool enable)
{
    const struct rtw89_pci_info *info = rtwdev->pci_info;
    const struct rtw89_reg_def *reg = &info->dma_io_stop;

    if (enable)
        rtw89_write32_clr(rtwdev, reg->addr, reg->mask);
    else
        rtw89_write32_set(rtwdev, reg->addr, reg->mask);
}

void rtw89_pci_ctrl_dma_all(struct rtw89_dev *rtwdev, bool enable)
{
    rtw89_pci_ctrl_dma_io(rtwdev, enable);
    rtw89_pci_ctrl_dma_trx(rtwdev, enable);
}

static int rtw89_pci_check_mdio(struct rtw89_dev *rtwdev, u8 addr, u8 speed, u16 rw_bit)
{
    u16 val;

    rtw89_write8(rtwdev, R_AX_MDIO_CFG, addr & 0x1F);

    val = rtw89_read16(rtwdev, R_AX_MDIO_CFG);
    switch (speed) {
    case PCIE_PHY_GEN1:
        if (addr < 0x20)
            val = u16_replace_bits(val, MDIO_PG0_G1, B_AX_MDIO_PHY_ADDR_MASK);
        else
            val = u16_replace_bits(val, MDIO_PG1_G1, B_AX_MDIO_PHY_ADDR_MASK);
        break;
    case PCIE_PHY_GEN2:
        if (addr < 0x20)
            val = u16_replace_bits(val, MDIO_PG0_G2, B_AX_MDIO_PHY_ADDR_MASK);
        else
            val = u16_replace_bits(val, MDIO_PG1_G2, B_AX_MDIO_PHY_ADDR_MASK);
        break;
    default:
        rtw89_err(rtwdev, "[ERR]Error Speed %d!\n", speed);
        return -EINVAL;
    }
    rtw89_write16(rtwdev, R_AX_MDIO_CFG, val);
    rtw89_write16_set(rtwdev, R_AX_MDIO_CFG, rw_bit);

    return read_poll_timeout(rtw89_read16, val, !(val & rw_bit), 10, 2000,
                 false, rtwdev, R_AX_MDIO_CFG);
}

static int
rtw89_read16_mdio(struct rtw89_dev *rtwdev, u8 addr, u8 speed, u16 *val)
{
    int ret;

    ret = rtw89_pci_check_mdio(rtwdev, addr, speed, B_AX_MDIO_RFLAG);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]MDIO R16 0x%X fail ret=%d!\n", addr, ret);
        return ret;
    }
    *val = rtw89_read16(rtwdev, R_AX_MDIO_RDATA);

    return 0;
}

static int
rtw89_write16_mdio(struct rtw89_dev *rtwdev, u8 addr, u16 data, u8 speed)
{
    int ret;

    rtw89_write16(rtwdev, R_AX_MDIO_WDATA, data);
    ret = rtw89_pci_check_mdio(rtwdev, addr, speed, B_AX_MDIO_WFLAG);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]MDIO W16 0x%X = %x fail ret=%d!\n", addr, data, ret);
        return ret;
    }

    return 0;
}

static int
rtw89_write16_mdio_mask(struct rtw89_dev *rtwdev, u8 addr, u16 mask, u16 data, u8 speed)
{
    u32 shift;
    int ret;
    u16 val;

    ret = rtw89_read16_mdio(rtwdev, addr, speed, &val);
    if (ret)
        return ret;

    shift = __ffs(mask);
    val &= ~mask;
    val |= ((data << shift) & mask);

    ret = rtw89_write16_mdio(rtwdev, addr, val, speed);
    if (ret)
        return ret;

    return 0;
}

static int rtw89_write16_mdio_set(struct rtw89_dev *rtwdev, u8 addr, u16 mask, u8 speed)
{
    int ret;
    u16 val;

    ret = rtw89_read16_mdio(rtwdev, addr, speed, &val);
    if (ret)
        return ret;
    ret = rtw89_write16_mdio(rtwdev, addr, val | mask, speed);
    if (ret)
        return ret;

    return 0;
}

static int rtw89_write16_mdio_clr(struct rtw89_dev *rtwdev, u8 addr, u16 mask, u8 speed)
{
    int ret;
    u16 val;

    ret = rtw89_read16_mdio(rtwdev, addr, speed, &val);
    if (ret)
        return ret;
    ret = rtw89_write16_mdio(rtwdev, addr, val & ~mask, speed);
    if (ret)
        return ret;

    return 0;
}

static int rtw89_dbi_write8(struct rtw89_dev *rtwdev, u16 addr, u8 data)
{
    u16 addr_2lsb = addr & B_AX_DBI_2LSB;
    u16 write_addr;
    u8 flag;
    int ret;

    write_addr = addr & B_AX_DBI_ADDR_MSK;
    write_addr |= u16_encode_bits(BIT(addr_2lsb), B_AX_DBI_WREN_MSK);
    rtw89_write8(rtwdev, R_AX_DBI_WDATA + addr_2lsb, data);
    rtw89_write16(rtwdev, R_AX_DBI_FLAG, write_addr);
    rtw89_write8(rtwdev, R_AX_DBI_FLAG + 2, B_AX_DBI_WFLAG >> 16);

    ret = read_poll_timeout_atomic(rtw89_read8, flag, !flag, 10,
                       10 * RTW89_PCI_WR_RETRY_CNT, false,
                       rtwdev, R_AX_DBI_FLAG + 2);
    if (ret)
        rtw89_err(rtwdev, "failed to write DBI register, addr=0x%X\n",
              addr);

    return ret;
}

static int rtw89_dbi_read8(struct rtw89_dev *rtwdev, u16 addr, u8 *value)
{
    u16 read_addr = addr & B_AX_DBI_ADDR_MSK;
    u8 flag;
    int ret;

    rtw89_write16(rtwdev, R_AX_DBI_FLAG, read_addr);
    rtw89_write8(rtwdev, R_AX_DBI_FLAG + 2, B_AX_DBI_RFLAG >> 16);

    ret = read_poll_timeout_atomic(rtw89_read8, flag, !flag, 10,
                       10 * RTW89_PCI_WR_RETRY_CNT, false,
                       rtwdev, R_AX_DBI_FLAG + 2);
    if (ret) {
        rtw89_err(rtwdev, "failed to read DBI register, addr=0x%X\n",
              addr);
        return ret;
    }

    read_addr = R_AX_DBI_RDATA + (addr & 3);
    *value = rtw89_read8(rtwdev, read_addr);

    return 0;
}

static int rtw89_pci_write_config_byte(struct rtw89_dev *rtwdev, u16 addr,
                       u8 data)
{
    struct rtw89_pci *rtwpci = &rtwdev->pci;
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    const void *pdev = rtwpci->pdev;
    int ret;

    ret = pci_write_config_byte(pdev, addr, data);
    if (!ret)
        return 0;

    if (chip_id == RTL8852A || rtw89_is_rtl885xb(rtwdev))
        ret = rtw89_dbi_write8(rtwdev, addr, data);

    return ret;
}

static int rtw89_pci_read_config_byte(struct rtw89_dev *rtwdev, u16 addr,
                      u8 *value)
{
    struct rtw89_pci *rtwpci = &rtwdev->pci;
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    const void *pdev = rtwpci->pdev;
    int ret;

    ret = pci_read_config_byte(pdev, addr, value);
    if (!ret)
        return 0;

    if (chip_id == RTL8852A || rtw89_is_rtl885xb(rtwdev))
        ret = rtw89_dbi_read8(rtwdev, addr, value);

    return ret;
}

static int rtw89_pci_config_byte_set(struct rtw89_dev *rtwdev, u16 addr,
                     u8 bit)
{
    u8 value;
    int ret;

    ret = rtw89_pci_read_config_byte(rtwdev, addr, &value);
    if (ret)
        return ret;

    value |= bit;
    ret = rtw89_pci_write_config_byte(rtwdev, addr, value);

    return ret;
}

static int rtw89_pci_config_byte_clr(struct rtw89_dev *rtwdev, u16 addr,
                     u8 bit)
{
    u8 value;
    int ret;

    ret = rtw89_pci_read_config_byte(rtwdev, addr, &value);
    if (ret)
        return ret;

    value &= ~bit;
    ret = rtw89_pci_write_config_byte(rtwdev, addr, value);

    return ret;
}

static int
__get_target(struct rtw89_dev *rtwdev, u16 *target, enum rtw89_pcie_phy phy_rate)
{
    u16 val, tar;
    int ret;

    /* Enable counter */
    ret = rtw89_read16_mdio(rtwdev, RAC_CTRL_PPR_V1, phy_rate, &val);
    if (ret)
        return ret;
    ret = rtw89_write16_mdio(rtwdev, RAC_CTRL_PPR_V1, val & ~B_AX_CLK_CALIB_EN,
                 phy_rate);
    if (ret)
        return ret;
    ret = rtw89_write16_mdio(rtwdev, RAC_CTRL_PPR_V1, val | B_AX_CLK_CALIB_EN,
                 phy_rate);
    if (ret)
        return ret;

    fsleep(300);

    ret = rtw89_read16_mdio(rtwdev, RAC_CTRL_PPR_V1, phy_rate, &tar);
    if (ret)
        return ret;
    ret = rtw89_write16_mdio(rtwdev, RAC_CTRL_PPR_V1, val & ~B_AX_CLK_CALIB_EN,
                 phy_rate);
    if (ret)
        return ret;

    tar = tar & 0x0FFF;
    if (tar == 0 || tar == 0x0FFF) {
        rtw89_err(rtwdev, "[ERR]Get target failed.\n");
        return -EINVAL;
    }

    *target = tar;

    return 0;
}

static int rtw89_pci_autok_x(struct rtw89_dev *rtwdev)
{
    int ret;

    if (!rtw89_is_rtl885xb(rtwdev))
        return 0;

    ret = rtw89_write16_mdio_mask(rtwdev, RAC_REG_FLD_0, BAC_AUTOK_N_MASK,
                      PCIE_AUTOK_4, PCIE_PHY_GEN1);
    return ret;
}

static int rtw89_pci_auto_refclk_cal(struct rtw89_dev *rtwdev, bool autook_en)
{
    enum rtw89_pcie_phy phy_rate;
    u16 val16, mgn_set, div_set, tar;
    u8 val8, bdr_ori;
    bool l1_flag = false;
    int ret = 0;

    if (!rtw89_is_rtl885xb(rtwdev))
        return 0;

    ret = rtw89_pci_read_config_byte(rtwdev, RTW89_PCIE_PHY_RATE, &val8);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]pci config read %X\n",
              RTW89_PCIE_PHY_RATE);
        return ret;
    }

    if (FIELD_GET(RTW89_PCIE_PHY_RATE_MASK, val8) == 0x1) {
        phy_rate = PCIE_PHY_GEN1;
    } else if (FIELD_GET(RTW89_PCIE_PHY_RATE_MASK, val8) == 0x2) {
        phy_rate = PCIE_PHY_GEN2;
    } else {
        rtw89_err(rtwdev, "[ERR]PCIe PHY rate %#x not support\n", val8);
        return -EOPNOTSUPP;
    }
    /* Disable L1BD */
    ret = rtw89_pci_read_config_byte(rtwdev, RTW89_PCIE_L1_CTRL, &bdr_ori);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]pci config read %X\n", RTW89_PCIE_L1_CTRL);
        return ret;
    }

    if (bdr_ori & RTW89_PCIE_BIT_L1) {
        ret = rtw89_pci_write_config_byte(rtwdev, RTW89_PCIE_L1_CTRL,
                          bdr_ori & ~RTW89_PCIE_BIT_L1);
        if (ret) {
            rtw89_err(rtwdev, "[ERR]pci config write %X\n",
                  RTW89_PCIE_L1_CTRL);
            return ret;
        }
        l1_flag = true;
    }

    ret = rtw89_read16_mdio(rtwdev, RAC_CTRL_PPR_V1, phy_rate, &val16);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]mdio_r16_pcie %X\n", RAC_CTRL_PPR_V1);
        goto end;
    }

    if (val16 & B_AX_CALIB_EN) {
        ret = rtw89_write16_mdio(rtwdev, RAC_CTRL_PPR_V1,
                     val16 & ~B_AX_CALIB_EN, phy_rate);
        if (ret) {
            rtw89_err(rtwdev, "[ERR]mdio_w16_pcie %X\n", RAC_CTRL_PPR_V1);
            goto end;
        }
    }

    if (!autook_en)
        goto end;
    /* Set div */
    ret = rtw89_write16_mdio_clr(rtwdev, RAC_CTRL_PPR_V1, B_AX_DIV, phy_rate);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]mdio_w16_pcie %X\n", RAC_CTRL_PPR_V1);
        goto end;
    }

    /* Obtain div and margin */
    ret = __get_target(rtwdev, &tar, phy_rate);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]1st get target fail %d\n", ret);
        goto end;
    }

    mgn_set = tar * INTF_INTGRA_HOSTREF_V1 / INTF_INTGRA_MINREF_V1 - tar;

    if (mgn_set >= 128) {
        div_set = 0x0003;
        mgn_set = 0x000F;
    } else if (mgn_set >= 64) {
        div_set = 0x0003;
        mgn_set >>= 3;
    } else if (mgn_set >= 32) {
        div_set = 0x0002;
        mgn_set >>= 2;
    } else if (mgn_set >= 16) {
        div_set = 0x0001;
        mgn_set >>= 1;
    } else if (mgn_set == 0) {
        rtw89_err(rtwdev, "[ERR]cal mgn is 0,tar = %d\n", tar);
        goto end;
    } else {
        div_set = 0x0000;
    }

    ret = rtw89_read16_mdio(rtwdev, RAC_CTRL_PPR_V1, phy_rate, &val16);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]mdio_r16_pcie %X\n", RAC_CTRL_PPR_V1);
        goto end;
    }

    val16 |= u16_encode_bits(div_set, B_AX_DIV);

    ret = rtw89_write16_mdio(rtwdev, RAC_CTRL_PPR_V1, val16, phy_rate);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]mdio_w16_pcie %X\n", RAC_CTRL_PPR_V1);
        goto end;
    }

    ret = __get_target(rtwdev, &tar, phy_rate);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]2nd get target fail %d\n", ret);
        goto end;
    }

    rtw89_debug(rtwdev, RTW89_DBG_HCI, "[TRACE]target = 0x%X, div = 0x%X, margin = 0x%X\n",
            tar, div_set, mgn_set);
    ret = rtw89_write16_mdio(rtwdev, RAC_SET_PPR_V1,
                 (tar & 0x0FFF) | (mgn_set << 12), phy_rate);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]mdio_w16_pcie %X\n", RAC_SET_PPR_V1);
        goto end;
    }

    /* Enable function */
    ret = rtw89_write16_mdio_set(rtwdev, RAC_CTRL_PPR_V1, B_AX_CALIB_EN, phy_rate);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]mdio_w16_pcie %X\n", RAC_CTRL_PPR_V1);
        goto end;
    }

    /* CLK delay = 0 */
    ret = rtw89_pci_write_config_byte(rtwdev, RTW89_PCIE_CLK_CTRL,
                      PCIE_CLKDLY_HW_0);

end:
    /* Set L1BD to ori */
    if (l1_flag) {
        ret = rtw89_pci_write_config_byte(rtwdev, RTW89_PCIE_L1_CTRL,
                          bdr_ori);
        if (ret) {
            rtw89_err(rtwdev, "[ERR]pci config write %X\n",
                  RTW89_PCIE_L1_CTRL);
            return ret;
        }
    }

    return ret;
}

static int rtw89_pci_deglitch_setting(struct rtw89_dev *rtwdev)
{
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    int ret;

    if (chip_id == RTL8852A) {
        ret = rtw89_write16_mdio_clr(rtwdev, RAC_ANA24, B_AX_DEGLITCH,
                         PCIE_PHY_GEN1);
        if (ret)
            return ret;
        ret = rtw89_write16_mdio_clr(rtwdev, RAC_ANA24, B_AX_DEGLITCH,
                         PCIE_PHY_GEN2);
        if (ret)
            return ret;
    } else if (chip_id == RTL8852C) {
        rtw89_write16_clr(rtwdev, R_RAC_DIRECT_OFFSET_G1 + RAC_ANA24 * 2,
                  B_AX_DEGLITCH);
        rtw89_write16_clr(rtwdev, R_RAC_DIRECT_OFFSET_G2 + RAC_ANA24 * 2,
                  B_AX_DEGLITCH);
    }

    return 0;
}

static void rtw89_pci_ber(struct rtw89_dev *rtwdev)
{
    u32 phy_offset;

    /* (a quirk of some machines in Linux's DMI table; not this one) */
    return;

    phy_offset = R_RAC_DIRECT_OFFSET_G1;
    rtw89_write16(rtwdev, phy_offset + RAC_ANA1E * RAC_MULT, RAC_ANA1E_G1_VAL);
    rtw89_write16(rtwdev, phy_offset + RAC_ANA2E * RAC_MULT, RAC_ANA2E_VAL);

    phy_offset = R_RAC_DIRECT_OFFSET_G2;
    rtw89_write16(rtwdev, phy_offset + RAC_ANA1E * RAC_MULT, RAC_ANA1E_G2_VAL);
    rtw89_write16(rtwdev, phy_offset + RAC_ANA2E * RAC_MULT, RAC_ANA2E_VAL);
}

static void rtw89_pci_rxdma_prefth(struct rtw89_dev *rtwdev)
{
    if (rtwdev->chip->chip_id != RTL8852A)
        return;

    rtw89_write32_set(rtwdev, R_AX_PCIE_INIT_CFG1, B_AX_DIS_RXDMA_PRE);
}

static void rtw89_pci_l1off_pwroff(struct rtw89_dev *rtwdev)
{
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;

    if (chip_id != RTL8852A && !rtw89_is_rtl885xb(rtwdev))
        return;

    rtw89_write32_clr(rtwdev, R_AX_PCIE_PS_CTRL, B_AX_L1OFF_PWR_OFF_EN);
}

static u32 rtw89_pci_l2_rxen_lat(struct rtw89_dev *rtwdev)
{
    int ret;

    if (rtwdev->chip->chip_id != RTL8852A)
        return 0;

    ret = rtw89_write16_mdio_clr(rtwdev, RAC_ANA26, B_AX_RXEN,
                     PCIE_PHY_GEN1);
    if (ret)
        return ret;

    ret = rtw89_write16_mdio_clr(rtwdev, RAC_ANA26, B_AX_RXEN,
                     PCIE_PHY_GEN2);
    if (ret)
        return ret;

    return 0;
}

static void rtw89_pci_aphy_pwrcut(struct rtw89_dev *rtwdev)
{
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;

    if (chip_id != RTL8852A && !rtw89_is_rtl885xb(rtwdev))
        return;

    rtw89_write32_clr(rtwdev, R_AX_SYS_PW_CTRL, B_AX_PSUS_OFF_CAPC_EN);
}

static void rtw89_pci_hci_ldo(struct rtw89_dev *rtwdev)
{
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;

    if (chip_id == RTL8852A || rtw89_is_rtl885xb(rtwdev)) {
        rtw89_write32_set(rtwdev, R_AX_SYS_SDIO_CTRL,
                  B_AX_PCIE_DIS_L2_CTRL_LDO_HCI);
        rtw89_write32_clr(rtwdev, R_AX_SYS_SDIO_CTRL,
                  B_AX_PCIE_DIS_WLSUS_AFT_PDN);
    } else if (rtwdev->chip->chip_id == RTL8852C) {
        rtw89_write32_clr(rtwdev, R_AX_SYS_SDIO_CTRL,
                  B_AX_PCIE_DIS_L2_CTRL_LDO_HCI);
    }
}

static int rtw89_pci_dphy_delay(struct rtw89_dev *rtwdev)
{
    if (!rtw89_is_rtl885xb(rtwdev))
        return 0;

    return rtw89_write16_mdio_mask(rtwdev, RAC_REG_REV2, BAC_CMU_EN_DLY_MASK,
                       PCIE_DPHY_DLY_25US, PCIE_PHY_GEN1);
}

static void rtw89_pci_power_wake(struct rtw89_dev *rtwdev, bool pwr_up)
{
    if (pwr_up)
        rtw89_write32_set(rtwdev, R_AX_HCI_OPT_CTRL, BIT_WAKE_CTRL);
    else
        rtw89_write32_clr(rtwdev, R_AX_HCI_OPT_CTRL, BIT_WAKE_CTRL);
}

static void rtw89_pci_autoload_hang(struct rtw89_dev *rtwdev)
{
    if (rtwdev->chip->chip_id != RTL8852C)
        return;

    rtw89_write32_set(rtwdev, R_AX_PCIE_BG_CLR, B_AX_BG_CLR_ASYNC_M3);
    rtw89_write32_clr(rtwdev, R_AX_PCIE_BG_CLR, B_AX_BG_CLR_ASYNC_M3);
}

static void rtw89_pci_l12_vmain(struct rtw89_dev *rtwdev)
{
    if (!(rtwdev->chip->chip_id == RTL8852C && rtwdev->hal.cv == CHIP_CAV))
        return;

    rtw89_write32_set(rtwdev, R_AX_SYS_SDIO_CTRL, B_AX_PCIE_FORCE_PWR_NGAT);
}

static void rtw89_pci_gen2_force_ib(struct rtw89_dev *rtwdev)
{
    if (!(rtwdev->chip->chip_id == RTL8852C && rtwdev->hal.cv == CHIP_CAV))
        return;

    rtw89_write32_set(rtwdev, R_AX_PMC_DBG_CTRL2,
              B_AX_SYSON_DIS_PMCR_AX_WRMSK);
    rtw89_write32_set(rtwdev, R_AX_HCI_BG_CTRL, B_AX_BG_CLR_ASYNC_M3);
    rtw89_write32_clr(rtwdev, R_AX_PMC_DBG_CTRL2,
              B_AX_SYSON_DIS_PMCR_AX_WRMSK);
}

static void rtw89_pci_l1_ent_lat(struct rtw89_dev *rtwdev)
{
    if (rtwdev->chip->chip_id != RTL8852C)
        return;

    rtw89_write32_clr(rtwdev, R_AX_PCIE_PS_CTRL_V1, B_AX_SEL_REQ_ENTR_L1);
}

static void rtw89_pci_wd_exit_l1(struct rtw89_dev *rtwdev)
{
    if (rtwdev->chip->chip_id != RTL8852C)
        return;

    rtw89_write32_set(rtwdev, R_AX_PCIE_PS_CTRL_V1, B_AX_DMAC0_EXIT_L1_EN);
}

static void rtw89_pci_set_sic(struct rtw89_dev *rtwdev)
{
    if (rtwdev->chip->chip_id == RTL8852C)
        return;

    rtw89_write32_clr(rtwdev, R_AX_PCIE_EXP_CTRL,
              B_AX_SIC_EN_FORCE_CLKREQ);
}

static void rtw89_pci_set_lbc(struct rtw89_dev *rtwdev)
{
    const struct rtw89_pci_info *info = rtwdev->pci_info;
    u32 lbc;

    if (rtwdev->chip->chip_id == RTL8852C)
        return;

    lbc = rtw89_read32(rtwdev, R_AX_LBC_WATCHDOG);
    if (info->lbc_en == MAC_AX_PCIE_ENABLE) {
        lbc = u32_replace_bits(lbc, info->lbc_tmr, B_AX_LBC_TIMER);
        lbc |= B_AX_LBC_FLAG | B_AX_LBC_EN;
        rtw89_write32(rtwdev, R_AX_LBC_WATCHDOG, lbc);
    } else {
        lbc &= ~B_AX_LBC_EN;
    }
    rtw89_write32_set(rtwdev, R_AX_LBC_WATCHDOG, lbc);
}

static void rtw89_pci_set_io_rcy(struct rtw89_dev *rtwdev)
{
    const struct rtw89_pci_info *info = rtwdev->pci_info;
    u32 val32;

    if (rtwdev->chip->chip_id != RTL8852C)
        return;

    if (info->io_rcy_en == MAC_AX_PCIE_ENABLE) {
        val32 = FIELD_PREP(B_AX_PCIE_WDT_TIMER_M1_MASK,
                   info->io_rcy_tmr);
        rtw89_write32(rtwdev, R_AX_PCIE_WDT_TIMER_M1, val32);
        rtw89_write32(rtwdev, R_AX_PCIE_WDT_TIMER_M2, val32);
        rtw89_write32(rtwdev, R_AX_PCIE_WDT_TIMER_E0, val32);

        rtw89_write32_set(rtwdev, R_AX_PCIE_IO_RCY_M1, B_AX_PCIE_IO_RCY_WDT_MODE_M1);
        rtw89_write32_set(rtwdev, R_AX_PCIE_IO_RCY_M2, B_AX_PCIE_IO_RCY_WDT_MODE_M2);
        rtw89_write32_set(rtwdev, R_AX_PCIE_IO_RCY_E0, B_AX_PCIE_IO_RCY_WDT_MODE_E0);
    } else {
        rtw89_write32_clr(rtwdev, R_AX_PCIE_IO_RCY_M1, B_AX_PCIE_IO_RCY_WDT_MODE_M1);
        rtw89_write32_clr(rtwdev, R_AX_PCIE_IO_RCY_M2, B_AX_PCIE_IO_RCY_WDT_MODE_M2);
        rtw89_write32_clr(rtwdev, R_AX_PCIE_IO_RCY_E0, B_AX_PCIE_IO_RCY_WDT_MODE_E0);
    }

    rtw89_write32_clr(rtwdev, R_AX_PCIE_IO_RCY_S1, B_AX_PCIE_IO_RCY_WDT_MODE_S1);
}

static void rtw89_pci_set_dbg(struct rtw89_dev *rtwdev)
{
    if (rtwdev->chip->chip_id == RTL8852C)
        return;

    rtw89_write32_set(rtwdev, R_AX_PCIE_DBG_CTRL,
              B_AX_ASFF_FULL_NO_STK | B_AX_EN_STUCK_DBG);

    if (rtwdev->chip->chip_id == RTL8852A)
        rtw89_write32_set(rtwdev, R_AX_PCIE_EXP_CTRL,
                  B_AX_EN_CHKDSC_NO_RX_STUCK);
}

static void rtw89_pci_set_keep_reg(struct rtw89_dev *rtwdev)
{
    if (rtwdev->chip->chip_id == RTL8852C)
        return;

    rtw89_write32_set(rtwdev, R_AX_PCIE_INIT_CFG1,
              B_AX_PCIE_TXRST_KEEP_REG | B_AX_PCIE_RXRST_KEEP_REG);
}

static void rtw89_pci_clr_idx_all_ax(struct rtw89_dev *rtwdev)
{
    const struct rtw89_pci_info *info = rtwdev->pci_info;
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    u32 val = B_AX_CLR_ACH0_IDX | B_AX_CLR_ACH1_IDX | B_AX_CLR_ACH2_IDX |
          B_AX_CLR_ACH3_IDX | B_AX_CLR_CH8_IDX | B_AX_CLR_CH9_IDX |
          B_AX_CLR_CH12_IDX;
    u32 rxbd_rwptr_clr = info->rxbd_rwptr_clr_reg;
    u32 txbd_rwptr_clr2 = info->txbd_rwptr_clr2_reg;

    if (chip_id == RTL8852A || chip_id == RTL8852C)
        val |= B_AX_CLR_ACH4_IDX | B_AX_CLR_ACH5_IDX |
               B_AX_CLR_ACH6_IDX | B_AX_CLR_ACH7_IDX;
    /* clear DMA indexes */
    rtw89_write32_set(rtwdev, R_AX_TXBD_RWPTR_CLR1, val);
    if (chip_id == RTL8852A || chip_id == RTL8852C)
        rtw89_write32_set(rtwdev, txbd_rwptr_clr2,
                  B_AX_CLR_CH10_IDX | B_AX_CLR_CH11_IDX);
    rtw89_write32_set(rtwdev, rxbd_rwptr_clr,
              B_AX_CLR_RXQ_IDX | B_AX_CLR_RPQ_IDX);
}

static int rtw89_pci_poll_txdma_ch_idle_ax(struct rtw89_dev *rtwdev)
{
    const struct rtw89_pci_info *info = rtwdev->pci_info;
    u32 ret, check, dma_busy;
    u32 dma_busy1 = info->dma_busy1.addr;
    u32 dma_busy2 = info->dma_busy2_reg;

    check = info->dma_busy1.mask;

    ret = read_poll_timeout(rtw89_read32, dma_busy, (dma_busy & check) == 0,
                10, 100, false, rtwdev, dma_busy1);
    if (ret)
        return ret;

    if (!dma_busy2)
        return 0;

    check = B_AX_CH10_BUSY | B_AX_CH11_BUSY;

    ret = read_poll_timeout(rtw89_read32, dma_busy, (dma_busy & check) == 0,
                10, 100, false, rtwdev, dma_busy2);
    if (ret)
        return ret;

    return 0;
}

static int rtw89_pci_poll_rxdma_ch_idle_ax(struct rtw89_dev *rtwdev)
{
    const struct rtw89_pci_info *info = rtwdev->pci_info;
    u32 ret, check, dma_busy;
    u32 dma_busy3 = info->dma_busy3_reg;

    check = B_AX_RXQ_BUSY | B_AX_RPQ_BUSY;

    ret = read_poll_timeout(rtw89_read32, dma_busy, (dma_busy & check) == 0,
                10, 100, false, rtwdev, dma_busy3);
    if (ret)
        return ret;

    return 0;
}

static int rtw89_pci_poll_dma_all_idle(struct rtw89_dev *rtwdev)
{
    u32 ret;

    ret = rtw89_pci_poll_txdma_ch_idle_ax(rtwdev);
    if (ret) {
        rtw89_err(rtwdev, "txdma ch busy\n");
        return ret;
    }

    ret = rtw89_pci_poll_rxdma_ch_idle_ax(rtwdev);
    if (ret) {
        rtw89_err(rtwdev, "rxdma ch busy\n");
        return ret;
    }

    return 0;
}

static int rtw89_pci_mode_op(struct rtw89_dev *rtwdev)
{
    const struct rtw89_pci_info *info = rtwdev->pci_info;
    enum mac_ax_bd_trunc_mode txbd_trunc_mode = info->txbd_trunc_mode;
    enum mac_ax_bd_trunc_mode rxbd_trunc_mode = info->rxbd_trunc_mode;
    enum mac_ax_rxbd_mode rxbd_mode = info->rxbd_mode;
    enum mac_ax_tag_mode tag_mode = info->tag_mode;
    enum mac_ax_wd_dma_intvl wd_dma_idle_intvl = info->wd_dma_idle_intvl;
    enum mac_ax_wd_dma_intvl wd_dma_act_intvl = info->wd_dma_act_intvl;
    enum mac_ax_tx_burst tx_burst = info->tx_burst;
    enum mac_ax_rx_burst rx_burst = info->rx_burst;
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    u8 cv = rtwdev->hal.cv;
    u32 val32;

    if (txbd_trunc_mode == MAC_AX_BD_TRUNC) {
        if (chip_id == RTL8852A && cv == CHIP_CBV)
            rtw89_write32_set(rtwdev, R_AX_PCIE_INIT_CFG1, B_AX_TX_TRUNC_MODE);
    } else if (txbd_trunc_mode == MAC_AX_BD_NORM) {
        if (chip_id == RTL8852A || chip_id == RTL8852B)
            rtw89_write32_clr(rtwdev, R_AX_PCIE_INIT_CFG1, B_AX_TX_TRUNC_MODE);
    }

    if (rxbd_trunc_mode == MAC_AX_BD_TRUNC) {
        if (chip_id == RTL8852A && cv == CHIP_CBV)
            rtw89_write32_set(rtwdev, R_AX_PCIE_INIT_CFG1, B_AX_RX_TRUNC_MODE);
    } else if (rxbd_trunc_mode == MAC_AX_BD_NORM) {
        if (chip_id == RTL8852A || chip_id == RTL8852B)
            rtw89_write32_clr(rtwdev, R_AX_PCIE_INIT_CFG1, B_AX_RX_TRUNC_MODE);
    }

    if (rxbd_mode == MAC_AX_RXBD_PKT) {
        rtw89_write32_clr(rtwdev, info->init_cfg_reg, info->rxbd_mode_bit);
    } else if (rxbd_mode == MAC_AX_RXBD_SEP) {
        rtw89_write32_set(rtwdev, info->init_cfg_reg, info->rxbd_mode_bit);

        if (chip_id == RTL8852A || chip_id == RTL8852B)
            rtw89_write32_mask(rtwdev, R_AX_PCIE_INIT_CFG2,
                       B_AX_PCIE_RX_APPLEN_MASK, 0);
    }

    if (chip_id == RTL8852A || rtw89_is_rtl885xb(rtwdev)) {
        rtw89_write32_mask(rtwdev, R_AX_PCIE_INIT_CFG1, B_AX_PCIE_MAX_TXDMA_MASK, tx_burst);
        rtw89_write32_mask(rtwdev, R_AX_PCIE_INIT_CFG1, B_AX_PCIE_MAX_RXDMA_MASK, rx_burst);
    } else if (chip_id == RTL8852C) {
        rtw89_write32_mask(rtwdev, R_AX_HAXI_INIT_CFG1, B_AX_HAXI_MAX_TXDMA_MASK, tx_burst);
        rtw89_write32_mask(rtwdev, R_AX_HAXI_INIT_CFG1, B_AX_HAXI_MAX_RXDMA_MASK, rx_burst);
    }

    if (chip_id == RTL8852A || rtw89_is_rtl885xb(rtwdev)) {
        if (tag_mode == MAC_AX_TAG_SGL) {
            val32 = rtw89_read32(rtwdev, R_AX_PCIE_INIT_CFG1) &
                        ~B_AX_LATENCY_CONTROL;
            rtw89_write32(rtwdev, R_AX_PCIE_INIT_CFG1, val32);
        } else if (tag_mode == MAC_AX_TAG_MULTI) {
            val32 = rtw89_read32(rtwdev, R_AX_PCIE_INIT_CFG1) |
                        B_AX_LATENCY_CONTROL;
            rtw89_write32(rtwdev, R_AX_PCIE_INIT_CFG1, val32);
        }
    }

    rtw89_write32_mask(rtwdev, info->exp_ctrl_reg, info->max_tag_num_mask,
               info->multi_tag_num);

    if (chip_id == RTL8852A || rtw89_is_rtl885xb(rtwdev)) {
        rtw89_write32_mask(rtwdev, R_AX_PCIE_INIT_CFG2, B_AX_WD_ITVL_IDLE,
                   wd_dma_idle_intvl);
        rtw89_write32_mask(rtwdev, R_AX_PCIE_INIT_CFG2, B_AX_WD_ITVL_ACT,
                   wd_dma_act_intvl);
    } else if (chip_id == RTL8852C) {
        rtw89_write32_mask(rtwdev, R_AX_HAXI_INIT_CFG1, B_AX_WD_ITVL_IDLE_V1_MASK,
                   wd_dma_idle_intvl);
        rtw89_write32_mask(rtwdev, R_AX_HAXI_INIT_CFG1, B_AX_WD_ITVL_ACT_V1_MASK,
                   wd_dma_act_intvl);
    }

    if (txbd_trunc_mode == MAC_AX_BD_TRUNC) {
        rtw89_write32_set(rtwdev, R_AX_TX_ADDRESS_INFO_MODE_SETTING,
                  B_AX_HOST_ADDR_INFO_8B_SEL);
        rtw89_write32_clr(rtwdev, R_AX_PKTIN_SETTING, B_AX_WD_ADDR_INFO_LENGTH);
    } else if (txbd_trunc_mode == MAC_AX_BD_NORM) {
        rtw89_write32_clr(rtwdev, R_AX_TX_ADDRESS_INFO_MODE_SETTING,
                  B_AX_HOST_ADDR_INFO_8B_SEL);
        rtw89_write32_set(rtwdev, R_AX_PKTIN_SETTING, B_AX_WD_ADDR_INFO_LENGTH);
    }

    return 0;
}

int rtw89_pci_ops_deinit(struct rtw89_dev *rtwdev)
{
    const struct rtw89_pci_info *info = rtwdev->pci_info;

    if (rtwdev->chip->chip_id == RTL8852A) {
        /* ltr sw trigger */
        rtw89_write32_set(rtwdev, R_AX_LTR_CTRL_0, B_AX_APP_LTR_IDLE);
    }
    info->ltr_set(rtwdev, false);
    rtw89_pci_ctrl_dma_all(rtwdev, false);
    rtw89_pci_clr_idx_all(rtwdev);

    return 0;
}

int rtw89_pci_ops_mac_pre_init_ax(struct rtw89_dev *rtwdev)
{
    const struct rtw89_pci_info *info = rtwdev->pci_info;
    int ret;

    rtw89_pci_ber(rtwdev);
    rtw89_pci_rxdma_prefth(rtwdev);
    rtw89_pci_l1off_pwroff(rtwdev);
    rtw89_pci_deglitch_setting(rtwdev);
    ret = rtw89_pci_l2_rxen_lat(rtwdev);
    if (ret) {
        rtw89_err(rtwdev, "[ERR] pcie l2 rxen lat %d\n", ret);
        return ret;
    }

    rtw89_pci_aphy_pwrcut(rtwdev);
    rtw89_pci_hci_ldo(rtwdev);
    rtw89_pci_dphy_delay(rtwdev);

    ret = rtw89_pci_autok_x(rtwdev);
    if (ret) {
        rtw89_err(rtwdev, "[ERR] pcie autok_x fail %d\n", ret);
        return ret;
    }

    ret = rtw89_pci_auto_refclk_cal(rtwdev, false);
    if (ret) {
        rtw89_err(rtwdev, "[ERR] pcie autok fail %d\n", ret);
        return ret;
    }

    rtw89_pci_power_wake(rtwdev, true);
    rtw89_pci_autoload_hang(rtwdev);
    rtw89_pci_l12_vmain(rtwdev);
    rtw89_pci_gen2_force_ib(rtwdev);
    rtw89_pci_l1_ent_lat(rtwdev);
    rtw89_pci_wd_exit_l1(rtwdev);
    rtw89_pci_set_sic(rtwdev);
    rtw89_pci_set_lbc(rtwdev);
    rtw89_pci_set_io_rcy(rtwdev);
    rtw89_pci_set_dbg(rtwdev);
    rtw89_pci_set_keep_reg(rtwdev);

    rtw89_write32_set(rtwdev, info->dma_stop1.addr, B_AX_STOP_WPDMA);

    /* stop DMA activities */
    rtw89_pci_ctrl_dma_all(rtwdev, false);

    ret = rtw89_pci_poll_dma_all_idle(rtwdev);
    if (ret) {
        rtw89_err(rtwdev, "[ERR] poll pcie dma all idle\n");
        return ret;
    }

    rtw89_pci_clr_idx_all(rtwdev);
    rtw89_pci_mode_op(rtwdev);

    /* fill TRX BD indexes */
    rtw89_pci_ops_reset(rtwdev);

    ret = rtw89_pci_rst_bdram_ax(rtwdev);
    if (ret) {
        rtw89_warn(rtwdev, "reset bdram busy\n");
        return ret;
    }

    /* disable all channels except to FW CMD channel to download firmware */
    rtw89_pci_ctrl_txdma_ch_ax(rtwdev, false);
    rtw89_pci_ctrl_txdma_fw_ch_ax(rtwdev, true);

    /* start DMA activities */
    rtw89_pci_ctrl_dma_all(rtwdev, true);

    return 0;
}

int rtw89_pci_ltr_set(struct rtw89_dev *rtwdev, bool en)
{
    u32 val;

    if (!en)
        return 0;

    val = rtw89_read32(rtwdev, R_AX_LTR_CTRL_0);
    if (rtw89_pci_ltr_is_err_reg_val(val))
        return -EINVAL;
    val = rtw89_read32(rtwdev, R_AX_LTR_CTRL_1);
    if (rtw89_pci_ltr_is_err_reg_val(val))
        return -EINVAL;
    val = rtw89_read32(rtwdev, R_AX_LTR_IDLE_LATENCY);
    if (rtw89_pci_ltr_is_err_reg_val(val))
        return -EINVAL;
    val = rtw89_read32(rtwdev, R_AX_LTR_ACTIVE_LATENCY);
    if (rtw89_pci_ltr_is_err_reg_val(val))
        return -EINVAL;

    rtw89_write32_set(rtwdev, R_AX_LTR_CTRL_0, B_AX_LTR_HW_EN | B_AX_LTR_EN |
                           B_AX_LTR_WD_NOEMP_CHK);
    rtw89_write32_mask(rtwdev, R_AX_LTR_CTRL_0, B_AX_LTR_SPACE_IDX_MASK,
               PCI_LTR_SPC_500US);
    rtw89_write32_mask(rtwdev, R_AX_LTR_CTRL_0, B_AX_LTR_IDLE_TIMER_IDX_MASK,
               PCI_LTR_IDLE_TIMER_3_2MS);
    rtw89_write32_mask(rtwdev, R_AX_LTR_CTRL_1, B_AX_LTR_RX0_TH_MASK, 0x28);
    rtw89_write32_mask(rtwdev, R_AX_LTR_CTRL_1, B_AX_LTR_RX1_TH_MASK, 0x28);
    rtw89_write32(rtwdev, R_AX_LTR_IDLE_LATENCY, 0x90039003);
    rtw89_write32(rtwdev, R_AX_LTR_ACTIVE_LATENCY, 0x880b880b);

    return 0;
}

int rtw89_pci_ops_mac_post_init_ax(struct rtw89_dev *rtwdev)
{
    const struct rtw89_pci_info *info = rtwdev->pci_info;
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    int ret;

    ret = info->ltr_set(rtwdev, true);
    if (ret) {
        rtw89_err(rtwdev, "pci ltr set fail\n");
        return ret;
    }
    if (chip_id == RTL8852A) {
        /* ltr sw trigger */
        rtw89_write32_set(rtwdev, R_AX_LTR_CTRL_0, B_AX_APP_LTR_ACT);
    }
    if (chip_id == RTL8852A || rtw89_is_rtl885xb(rtwdev)) {
        /* ADDR info 8-byte mode */
        rtw89_write32_set(rtwdev, R_AX_TX_ADDRESS_INFO_MODE_SETTING,
                  B_AX_HOST_ADDR_INFO_8B_SEL);
        rtw89_write32_clr(rtwdev, R_AX_PKTIN_SETTING, B_AX_WD_ADDR_INFO_LENGTH);
    }

    /* enable DMA for all queues */
    rtw89_pci_ctrl_txdma_ch_ax(rtwdev, true);

    /* Release PCI IO */
    rtw89_write32_clr(rtwdev, info->dma_stop1.addr,
              B_AX_STOP_WPDMA | B_AX_STOP_PCIEIO);

    return 0;
}

static void rtw89_pci_clkreq_set_ax(struct rtw89_dev *rtwdev, bool enable)
{
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    int ret;

    ret = rtw89_pci_write_config_byte(rtwdev, RTW89_PCIE_CLK_CTRL,
                      PCIE_CLKDLY_HW_30US);
    if (ret)
        rtw89_err(rtwdev, "failed to set CLKREQ Delay\n");

    if (chip_id == RTL8852A || rtw89_is_rtl885xb(rtwdev)) {
        if (enable)
            ret = rtw89_pci_config_byte_set(rtwdev,
                            RTW89_PCIE_L1_CTRL,
                            RTW89_PCIE_BIT_CLK);
        else
            ret = rtw89_pci_config_byte_clr(rtwdev,
                            RTW89_PCIE_L1_CTRL,
                            RTW89_PCIE_BIT_CLK);
        if (ret)
            rtw89_err(rtwdev, "failed to %s CLKREQ_L1, ret=%d",
                  enable ? "set" : "unset", ret);
    } else if (chip_id == RTL8852C) {
        rtw89_write32_set(rtwdev, R_AX_PCIE_LAT_CTRL,
                  B_AX_CLK_REQ_SEL_OPT | B_AX_CLK_REQ_SEL);
        if (enable)
            rtw89_write32_set(rtwdev, R_AX_L1_CLK_CTRL,
                      B_AX_CLK_REQ_N);
        else
            rtw89_write32_clr(rtwdev, R_AX_L1_CLK_CTRL,
                      B_AX_CLK_REQ_N);
    }
}

static void rtw89_pci_aspm_set_ax(struct rtw89_dev *rtwdev, bool enable)
{
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    u8 value = 0;
    int ret;

    ret = rtw89_pci_read_config_byte(rtwdev, RTW89_PCIE_ASPM_CTRL, &value);
    if (ret)
        rtw89_warn(rtwdev, "failed to read ASPM Delay\n");

    u8p_replace_bits(&value, PCIE_L1DLY_16US, RTW89_L1DLY_MASK);
    u8p_replace_bits(&value, PCIE_L0SDLY_4US, RTW89_L0DLY_MASK);

    ret = rtw89_pci_write_config_byte(rtwdev, RTW89_PCIE_ASPM_CTRL, value);
    if (ret)
        rtw89_warn(rtwdev, "failed to read ASPM Delay\n");

    if (chip_id == RTL8852A || rtw89_is_rtl885xb(rtwdev)) {
        if (enable)
            ret = rtw89_pci_config_byte_set(rtwdev,
                            RTW89_PCIE_L1_CTRL,
                            RTW89_PCIE_BIT_L1);
        else
            ret = rtw89_pci_config_byte_clr(rtwdev,
                            RTW89_PCIE_L1_CTRL,
                            RTW89_PCIE_BIT_L1);
    } else if (chip_id == RTL8852C) {
        if (enable)
            rtw89_write32_set(rtwdev, R_AX_PCIE_MIX_CFG_V1,
                      B_AX_ASPM_CTRL_L1);
        else
            rtw89_write32_clr(rtwdev, R_AX_PCIE_MIX_CFG_V1,
                      B_AX_ASPM_CTRL_L1);
    }
    if (ret)
        rtw89_err(rtwdev, "failed to %s ASPM L1, ret=%d",
              enable ? "set" : "unset", ret);
}

static void rtw89_pci_l1ss_set_ax(struct rtw89_dev *rtwdev, bool enable)
{
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    int ret;

    if (chip_id == RTL8852A || rtw89_is_rtl885xb(rtwdev)) {
        if (enable)
            ret = rtw89_pci_config_byte_set(rtwdev,
                            RTW89_PCIE_TIMER_CTRL,
                            RTW89_PCIE_BIT_L1SUB);
        else
            ret = rtw89_pci_config_byte_clr(rtwdev,
                            RTW89_PCIE_TIMER_CTRL,
                            RTW89_PCIE_BIT_L1SUB);
        if (ret)
            rtw89_err(rtwdev, "failed to %s L1SS, ret=%d",
                  enable ? "set" : "unset", ret);
    } else if (chip_id == RTL8852C) {
        ret = rtw89_pci_config_byte_clr(rtwdev, RTW89_PCIE_L1SS_STS_V1,
                        RTW89_PCIE_BIT_ASPM_L11 |
                        RTW89_PCIE_BIT_PCI_L11);
        if (ret)
            rtw89_warn(rtwdev, "failed to unset ASPM L1.1, ret=%d", ret);
        if (enable)
            rtw89_write32_clr(rtwdev, R_AX_PCIE_MIX_CFG_V1,
                      B_AX_L1SUB_DISABLE);
        else
            rtw89_write32_set(rtwdev, R_AX_PCIE_MIX_CFG_V1,
                      B_AX_L1SUB_DISABLE);
    }
}

/* -- the 8852BE's PCI description ----------------------------------------------------- */

/* Linux's tables for it: the AX generation's PCI operations (pci.c), its
 * channels' registers, its descriptor RAM, and rtw8852be.c's
 * rtw8852b_pci_info, with the members core.h keeps. */
static const struct rtw89_pci_gen_def rtw89_pci_gen_ax = {
    .isr_rdu = B_AX_RDU_INT,
    .isr_halt_c2h = B_AX_HALT_C2H_INT_EN,
    .isr_wdt_timeout = B_AX_WDT_TIMEOUT_INT_EN,

    .clr_idx_all = rtw89_pci_clr_idx_all_ax,
    .rst_bdram = rtw89_pci_rst_bdram_ax,

    .ctrl_txdma_ch = rtw89_pci_ctrl_txdma_ch_ax,
    .ctrl_txdma_fw_ch = rtw89_pci_ctrl_txdma_fw_ch_ax,
    .poll_txdma_ch_idle = rtw89_pci_poll_txdma_ch_idle_ax,
};

#define DEF_TXCHADDRS_TYPE1(info, txch, v...) \
    [RTW89_TXCH_##txch] = { \
        .num = R_AX_##txch##_TXBD_NUM ##v, \
        .idx = R_AX_##txch##_TXBD_IDX ##v, \
        .bdram = R_AX_##txch##_BDRAM_CTRL ##v, \
        .desa_l = R_AX_##txch##_TXBD_DESA_L ##v, \
        .desa_h = R_AX_##txch##_TXBD_DESA_H ##v, \
    }

#define DEF_TXCHADDRS(info, txch, v...) \
    [RTW89_TXCH_##txch] = { \
        .num = R_AX_##txch##_TXBD_NUM, \
        .idx = R_AX_##txch##_TXBD_IDX, \
        .bdram = R_AX_##txch##_BDRAM_CTRL ##v, \
        .desa_l = R_AX_##txch##_TXBD_DESA_L ##v, \
        .desa_h = R_AX_##txch##_TXBD_DESA_H ##v, \
    }

#define DEF_RXCHADDRS(gen, ch_idx, rxch, v...) \
    [RTW89_RXCH_##ch_idx] = { \
        .num = R_##gen##_##rxch##_RXBD_NUM ##v, \
        .idx = R_##gen##_##rxch##_RXBD_IDX ##v, \
        .desa_l = R_##gen##_##rxch##_RXBD_DESA_L ##v, \
        .desa_h = R_##gen##_##rxch##_RXBD_DESA_H ##v, \
    }

static const struct rtw89_pci_ch_dma_addr_set rtw89_pci_ch_dma_addr_set = {
    .tx = {
        DEF_TXCHADDRS(info, ACH0),
        DEF_TXCHADDRS(info, ACH1),
        DEF_TXCHADDRS(info, ACH2),
        DEF_TXCHADDRS(info, ACH3),
        DEF_TXCHADDRS(info, ACH4),
        DEF_TXCHADDRS(info, ACH5),
        DEF_TXCHADDRS(info, ACH6),
        DEF_TXCHADDRS(info, ACH7),
        DEF_TXCHADDRS(info, CH8),
        DEF_TXCHADDRS(info, CH9),
        DEF_TXCHADDRS_TYPE1(info, CH10),
        DEF_TXCHADDRS_TYPE1(info, CH11),
        DEF_TXCHADDRS(info, CH12),
    },
    .rx = {
        DEF_RXCHADDRS(AX, RXQ, RXQ),
        DEF_RXCHADDRS(AX, RPQ, RPQ),
    },
};

#undef DEF_TXCHADDRS_TYPE1
#undef DEF_TXCHADDRS
#undef DEF_RXCHADDRS

static const struct rtw89_pci_bd_ram rtw89_bd_ram_table_single[RTW89_TXCH_NUM] = {
    [RTW89_TXCH_ACH0] = {.start_idx = 0,  .max_num = 5, .min_num = 2},
    [RTW89_TXCH_ACH1] = {.start_idx = 5,  .max_num = 5, .min_num = 2},
    [RTW89_TXCH_ACH2] = {.start_idx = 10, .max_num = 5, .min_num = 2},
    [RTW89_TXCH_ACH3] = {.start_idx = 15, .max_num = 5, .min_num = 2},
    [RTW89_TXCH_CH8]  = {.start_idx = 20, .max_num = 4, .min_num = 1},
    [RTW89_TXCH_CH9]  = {.start_idx = 24, .max_num = 4, .min_num = 1},
    [RTW89_TXCH_CH12] = {.start_idx = 28, .max_num = 4, .min_num = 1},
};

const struct rtw89_pci_info rtw8852b_pci_info = {
    .gen_def        = &rtw89_pci_gen_ax,
    .txbd_trunc_mode    = MAC_AX_BD_TRUNC,
    .rxbd_trunc_mode    = MAC_AX_BD_TRUNC,
    .rxbd_mode      = MAC_AX_RXBD_PKT,
    .tag_mode       = MAC_AX_TAG_MULTI,
    .tx_burst       = MAC_AX_TX_BURST_2048B,
    .rx_burst       = MAC_AX_RX_BURST_128B,
    .wd_dma_idle_intvl  = MAC_AX_WD_DMA_INTVL_256NS,
    .wd_dma_act_intvl   = MAC_AX_WD_DMA_INTVL_256NS,
    .multi_tag_num      = MAC_AX_TAG_NUM_8,
    .lbc_en         = MAC_AX_PCIE_ENABLE,
    .lbc_tmr        = MAC_AX_LBC_TMR_2MS,
    .autok_en       = MAC_AX_PCIE_DISABLE,
    .io_rcy_en      = MAC_AX_PCIE_DISABLE,
    .io_rcy_tmr     = MAC_AX_IO_RCY_ANA_TMR_6MS,
    .rx_ring_eq_is_full = false,
    .check_rx_tag       = false,

    .init_cfg_reg       = R_AX_PCIE_INIT_CFG1,
    .txhci_en_bit       = B_AX_TXHCI_EN,
    .rxhci_en_bit       = B_AX_RXHCI_EN,
    .rxbd_mode_bit      = B_AX_RXBD_MODE,
    .exp_ctrl_reg       = R_AX_PCIE_EXP_CTRL,
    .max_tag_num_mask   = B_AX_MAX_TAG_NUM,
    .rxbd_rwptr_clr_reg = R_AX_RXBD_RWPTR_CLR,
    .txbd_rwptr_clr2_reg    = 0,
    .dma_io_stop        = {R_AX_PCIE_DMA_STOP1, B_AX_STOP_PCIEIO},
    .dma_stop1      = {R_AX_PCIE_DMA_STOP1, B_AX_TX_STOP1_MASK_V1},
    .dma_stop2      = {0},
    .dma_busy1      = {R_AX_PCIE_DMA_BUSY1, DMA_BUSY1_CHECK_V1},
    .dma_busy2_reg      = 0,
    .dma_busy3_reg      = R_AX_PCIE_DMA_BUSY1,

    .rpwm_addr      = R_AX_PCIE_HRPWM,
    .cpwm_addr      = R_AX_CPWM,
    .mit_addr       = R_AX_INT_MIT_RX,
    .wp_sel_addr        = 0,
    .tx_dma_ch_mask     = BIT(RTW89_TXCH_ACH4) | BIT(RTW89_TXCH_ACH5) |
                  BIT(RTW89_TXCH_ACH6) | BIT(RTW89_TXCH_ACH7) |
                  BIT(RTW89_TXCH_CH10) | BIT(RTW89_TXCH_CH11),
    .dma_addr_set       = &rtw89_pci_ch_dma_addr_set,
    .bd_ram_table       = &rtw89_bd_ram_table_single,

    .ltr_set        = rtw89_pci_ltr_set,
};

/* -- the rings ------------------------------------------------------------------------- */

/* What Linux's ring code does, with buffers of the driver's own rather
 * than socket buffers mapped for DMA:
 *
 *   - Transmit: each data channel (the four access categories, 0-3, and
 *     management, 8, and high priority, 9) has a ring of 256 TX buffer
 *     descriptors, as in Linux, and 64 WD pages (Linux has 512), each
 *     with a 2 KiB buffer the frame is copied into: the WD page holds the
 *     WiFi descriptor, then the "WP info" with the page's sequence
 *     number, then the frame's address (rtw89_pci_txwd_submit). A page
 *     is the chip's until its release report comes back on the RPQ ring
 *     with that sequence number, which also says whether the frame was
 *     acknowledged (rtw89_pci_release_rpp). The firmware command channel
 *     (12) has no pages: its descriptor points at the command itself,
 *     written after a WD body (rtw89_pci_fwcmd_submit), each into a 4 KiB
 *     buffer of its own.
 *   - Receive: the frame ring (RXQ) and the release report ring (RPQ),
 *     128 descriptors each (Linux has 256: at nyrf's millisecond polling
 *     128 is ample), each descriptor with a buffer of Linux's size,
 *     RTW89_PCI_RX_BUF_SIZE, the largest frame the chip receives. The
 *     buffers stay where they are: a packet is parsed in place and the
 *     buffer goes back to the chip when the host index moves past it.
 *
 * All of it is allocated once, below 4 GiB (see struct rtw89_pci_dma_ring)
 * and zeroed; it is freed only after the chip's DMA has been stopped. */
#define RTW89_NYRF_TXBD_NUM   RTW89_PCI_TXBD_NUM_MAX
#define RTW89_NYRF_RXBD_NUM   128
#define RTW89_NYRF_CMDBUF     4096
#define RTW89_NYRF_RXBUF_ROOM 16384 /* RTW89_PCI_RX_BUF_SIZE, rounded to pages */
#define RTW89_NYRF_DMA_RUNS   96

#ifndef NYRF_RTW89_HOST
static struct {
    u64 phys;
    int pages;
} dma_runs[RTW89_NYRF_DMA_RUNS];
static int dma_high_logged;
#endif
static int dma_nruns;

/* A zeroed run of pages - a power of two of them, up to 64 - below 4 GiB:
 * NULL if there is none. */
static void *rtw89_dma_alloc(u32 size, dma_addr_t *dma)
{
    int pages = 1;
    u64 phys;

    while ((u32)pages * 4096 < size)
        pages <<= 1;
    if (pages > 64 || dma_nruns == RTW89_NYRF_DMA_RUNS)
        return NULL;
#ifdef NYRF_RTW89_HOST
    /* the host test's memory, zeroed, with addresses of its own below 4 GiB */
    (void)phys;
    dma_nruns++;
    return rtw89_sim_dma_alloc((u32)pages * 4096, dma);
#else
    phys = pmm_alloc_run(pages);
    if (!phys)
        return NULL;
    dma_runs[dma_nruns].phys = phys;
    dma_runs[dma_nruns].pages = pages;
    dma_nruns++;
    if (phys + (u64)pages * 4096 > 0x100000000ULL) {
        if (!dma_high_logged++)
            klog("[rtw89] DMA memory: the run at %llx is above 4 GiB, which the chip's 32-bit descriptors "
                 "cannot reach\n", phys);
        return NULL;
    }
    memset(phys_to_virt(phys), 0, (size_t)pages * 4096);
    *dma = phys;
    return phys_to_virt(phys);
#endif
}

static void rtw89_dma_free_all(void)
{
#ifdef NYRF_RTW89_HOST
    rtw89_sim_dma_free_all();
#else
    int i, k;

    for (i = 0; i < dma_nruns; i++)
        for (k = 0; k < dma_runs[i].pages; k++)
            pmm_free_page(dma_runs[i].phys + (u64)k * 4096);
#endif
    dma_nruns = 0;
}

void rtw89_pci_free_rings(struct rtw89_dev *rtwdev)
{
    struct rtw89_pci *rtwpci = &rtwdev->pci;
    int i;

    rtw89_dma_free_all();
    for (i = 0; i < RTW89_TXCH_NUM; i++) {
        kfree(rtwpci->tx_rings[i].cmd_buf);
        kfree(rtwpci->tx_rings[i].cmd_dma);
    }
    for (i = 0; i < RTW89_RXCH_NUM; i++) {
        kfree(rtwpci->rx_rings[i].buf);
        kfree(rtwpci->rx_rings[i].buf_dma);
    }
    memset(rtwpci->tx_rings, 0, sizeof(rtwpci->tx_rings));
    memset(rtwpci->rx_rings, 0, sizeof(rtwpci->rx_rings));
}

/* Buffers of a power-of-two size, carved out of runs of 64 pages. */
static int rtw89_dma_alloc_bufs(u8 **bufs, dma_addr_t *dmas, u32 n, u32 size)
{
    const u32 per_run = (64 * 4096) / size;
    u32 i;

    for (i = 0; i < n; i += per_run) {
        dma_addr_t dma;
        u8 *run = rtw89_dma_alloc(64 * 4096, &dma);
        u32 k;

        if (!run)
            return -ENOMEM;
        for (k = 0; k < per_run && i + k < n; k++) {
            bufs[i + k] = run + k * size;
            dmas[i + k] = dma + k * size;
        }
    }
    return 0;
}

int rtw89_pci_alloc_rings(struct rtw89_dev *rtwdev)
{
    struct rtw89_pci *rtwpci = &rtwdev->pci;
    const struct rtw89_pci_info *info = rtwdev->pci_info;
    u32 i, k;
    int ret;

    for (i = 0; i < RTW89_TXCH_NUM; i++) {
        struct rtw89_pci_tx_ring *tx_ring = &rtwpci->tx_rings[i];
        struct rtw89_pci_dma_ring *bd_ring = &tx_ring->bd_ring;
        dma_addr_t dma;

        if (info->tx_dma_ch_mask & BIT(i))
            continue;

        bd_ring->head = rtw89_dma_alloc(sizeof(struct rtw89_pci_tx_bd_32) * RTW89_NYRF_TXBD_NUM, &dma);
        if (!bd_ring->head)
            return -ENOMEM;
        bd_ring->dma = dma;
        bd_ring->len = RTW89_NYRF_TXBD_NUM;
        bd_ring->desc_size = sizeof(struct rtw89_pci_tx_bd_32);
        bd_ring->addr = info->dma_addr_set->tx[i];
        tx_ring->txch = i;

        if (i == RTW89_TXCH_CH12) {
            tx_ring->cmd_buf = kzalloc(sizeof(u8 *) * RTW89_NYRF_TXBD_NUM, GFP_KERNEL);
            tx_ring->cmd_dma = kzalloc(sizeof(dma_addr_t) * RTW89_NYRF_TXBD_NUM, GFP_KERNEL);
            if (!tx_ring->cmd_buf || !tx_ring->cmd_dma)
                return -ENOMEM;
            ret = rtw89_dma_alloc_bufs(tx_ring->cmd_buf, tx_ring->cmd_dma, RTW89_NYRF_TXBD_NUM,
                           RTW89_NYRF_CMDBUF);
            if (ret)
                return ret;
            continue;
        }

        {
            u8 *wd_head = rtw89_dma_alloc(RTW89_PCI_TXWD_PAGE_SIZE * RTW89_NYRF_TXWD_NUM, &dma);
            u8 *bufs[RTW89_NYRF_TXWD_NUM];
            dma_addr_t bdmas[RTW89_NYRF_TXWD_NUM];

            if (!wd_head)
                return -ENOMEM;
            ret = rtw89_dma_alloc_bufs(bufs, bdmas, RTW89_NYRF_TXWD_NUM, RTW89_NYRF_TXBUF);
            if (ret)
                return ret;
            for (k = 0; k < RTW89_NYRF_TXWD_NUM; k++) {
                struct rtw89_nyrf_txwd *wd = &tx_ring->wd[k];

                wd->vaddr = wd_head + k * RTW89_PCI_TXWD_PAGE_SIZE;
                wd->paddr = dma + k * RTW89_PCI_TXWD_PAGE_SIZE;
                wd->buf = bufs[k];
                wd->buf_dma = bdmas[k];
                wd->seq = k;
                wd->busy = false;
            }
        }
    }

    for (i = 0; i < RTW89_RXCH_NUM; i++) {
        struct rtw89_pci_rx_ring *rx_ring = &rtwpci->rx_rings[i];
        struct rtw89_pci_dma_ring *bd_ring = &rx_ring->bd_ring;
        dma_addr_t dma;

        bd_ring->head = rtw89_dma_alloc(sizeof(struct rtw89_pci_rx_bd_32) * RTW89_NYRF_RXBD_NUM, &dma);
        if (!bd_ring->head)
            return -ENOMEM;
        bd_ring->dma = dma;
        bd_ring->len = RTW89_NYRF_RXBD_NUM;
        bd_ring->desc_size = sizeof(struct rtw89_pci_rx_bd_32);
        bd_ring->addr = info->dma_addr_set->rx[i];
        rx_ring->buf_sz = RTW89_PCI_RX_BUF_SIZE;
        rx_ring->buf = kzalloc(sizeof(u8 *) * RTW89_NYRF_RXBD_NUM, GFP_KERNEL);
        rx_ring->buf_dma = kzalloc(sizeof(dma_addr_t) * RTW89_NYRF_RXBD_NUM, GFP_KERNEL);
        if (!rx_ring->buf || !rx_ring->buf_dma)
            return -ENOMEM;
        ret = rtw89_dma_alloc_bufs(rx_ring->buf, rx_ring->buf_dma, RTW89_NYRF_RXBD_NUM,
                       RTW89_NYRF_RXBUF_ROOM);
        if (ret)
            return ret;

        /* rtw89_pci_init_rx_bd(), each descriptor its buffer for good */
        for (k = 0; k < RTW89_NYRF_RXBD_NUM; k++) {
            struct rtw89_pci_rx_bd_32 *rx_bd = (struct rtw89_pci_rx_bd_32 *)bd_ring->head + k;

            memset(rx_bd, 0, sizeof(*rx_bd));
            rx_bd->buf_size = cpu_to_le16(rx_ring->buf_sz);
            rx_bd->dma = cpu_to_le32(rx_ring->buf_dma[k]);
            rx_bd->opt = le16_encode_bits(upper_32_bits(rx_ring->buf_dma[k]), RTW89_PCI_RXBD_OPT_DMA_HI);
        }
    }

    klog("[rtw89] DMA: %d runs below 4 GiB; TX rings of %u, %u WD pages per data channel, RX rings of %u\n",
         dma_nruns, (unsigned)RTW89_NYRF_TXBD_NUM, (unsigned)RTW89_NYRF_TXWD_NUM, (unsigned)RTW89_NYRF_RXBD_NUM);
    return 0;
}

/* Linux's rtw89_pci_ops_reset(): the ring registers written, and every
 * page given back (nothing is in flight: DMA is stopped when this runs). */
static void rtw89_pci_ops_reset(struct rtw89_dev *rtwdev)
{
    struct rtw89_pci *rtwpci = &rtwdev->pci;
    u32 i, k;

    rtw89_pci_reset_trx_rings(rtwdev);

    for (i = 0; i < RTW89_TXCH_NUM; i++) {
        struct rtw89_pci_tx_ring *tx_ring = &rtwpci->tx_rings[i];

        for (k = 0; k < RTW89_NYRF_TXWD_NUM; k++)
            tx_ring->wd[k].busy = false;
        tx_ring->wd_busy = 0;
        tx_ring->wd_next = 0;
    }
}

/* -- sending ---------------------------------------------------------------------------- */

static void rtw89_pci_kick(struct rtw89_dev *rtwdev, struct rtw89_pci_tx_ring *tx_ring)
{
    /* the descriptor and what it points at, before the index the chip
     * reads them by (Linux's DMA API gives this ordering) */
    __asm__ __volatile__("mfence" ::: "memory");
    rtw89_write16(rtwdev, tx_ring->bd_ring.addr.idx, tx_ring->bd_ring.wp);
}

/* Free descriptors, with the chip's read index read anew; waits up to
 * 50 ms for want of them, as the chip catches up. */
static u32 rtw89_pci_tx_room(struct rtw89_dev *rtwdev, struct rtw89_pci_tx_ring *tx_ring, u32 want)
{
    u64 until = rtw89_now_us() + 50000;
    u32 n;

    for (;;) {
        rtw89_pci_txbd_recalc(rtwdev, tx_ring);
        n = rtw89_pci_get_avail_txbd_num(tx_ring);
        if (n >= want || rtw89_now_us() > until)
            return n;
        rtw89_udelay(20);
    }
}

/* A firmware command: Linux's rtw89_pci_fwcmd_submit() and kick. The
 * channel's buffers are reused only when the chip has moved at least
 * RTW89_PCI_MULTITAG descriptors past them - the number Linux keeps the
 * last commands' buffers for, since the DMA engine may still be reading
 * them after the index has moved. */
int rtw89_pci_h2c_write(struct rtw89_dev *rtwdev, struct rtw89_tx_desc_info *desc_info, const u8 *data, u32 len)
{
    struct rtw89_pci *rtwpci = &rtwdev->pci;
    struct rtw89_pci_tx_ring *tx_ring = &rtwpci->tx_rings[RTW89_TXCH_CH12];
    struct rtw89_pci_dma_ring *bd_ring = &tx_ring->bd_ring;
    const u32 txdesc_size = rtwdev->chip->h2c_desc_size;
    struct rtw89_pci_tx_bd_32 *txbd;
    u8 *buf;

    if (!bd_ring->head || !tx_ring->cmd_buf)
        return -ENODEV;
    if (len + txdesc_size > RTW89_NYRF_CMDBUF) {
        rtw89_err(rtwdev, "h2c of %u bytes is larger than a command buffer\n", len);
        return -EINVAL;
    }
    if (rtw89_pci_tx_room(rtwdev, tx_ring, RTW89_PCI_MULTITAG + 1) < RTW89_PCI_MULTITAG + 1) {
        tx_ring->tx_full++;
        rtw89_err(rtwdev, "no tx fwcmd resource (channel 12 index %08x)\n",
              rtw89_read32(rtwdev, bd_ring->addr.idx));
        return -ENOSPC;
    }

    buf = tx_ring->cmd_buf[bd_ring->wp];
    memset(buf, 0, txdesc_size);
    rtw89_core_fill_txdesc(rtwdev, desc_info, buf);
    memcpy(buf + txdesc_size, data, len);

    txbd = (struct rtw89_pci_tx_bd_32 *)bd_ring->head + bd_ring->wp;
    txbd->opt = cpu_to_le16(RTW89_PCI_TXBD_OPT_LS) |
            le16_encode_bits(upper_32_bits(tx_ring->cmd_dma[bd_ring->wp]), RTW89_PCI_TXBD_OPT_DMA_HI);
    txbd->length = cpu_to_le16(len + txdesc_size);
    txbd->dma = cpu_to_le32(tx_ring->cmd_dma[bd_ring->wp]);

    bd_ring->wp = (bd_ring->wp + 1) % bd_ring->len;
    tx_ring->tx_cnt++;
    rtw89_pci_kick(rtwdev, tx_ring);
    return 0;
}

/* A frame: Linux's rtw89_pci_txwd_submit(), rtw89_pci_txbd_submit() and
 * kick. If every page is the chip's, the release reports are read first;
 * a page whose report has not come in two seconds, though its descriptor
 * was long since taken, is taken back (and counted), so that a lost
 * report cannot stop transmission for good. */
int rtw89_pci_tx_frame(struct rtw89_dev *rtwdev, struct rtw89_tx_desc_info *desc_info, const u8 *frame, u32 len)
{
    struct rtw89_pci *rtwpci = &rtwdev->pci;
    struct rtw89_pci_tx_ring *tx_ring;
    struct rtw89_pci_dma_ring *bd_ring;
    struct rtw89_pci_tx_wp_info *txwp_info;
    struct rtw89_pci_tx_bd_32 *txbd;
    struct rtw89_nyrf_txwd *txwd = NULL;
    u32 txwd_len, txwp_len, txaddr_info_len;
    u32 ch = desc_info->ch_dma;
    u32 i;

    if (ch >= RTW89_TXCH_NUM || ch == RTW89_TXCH_CH12 || (rtwdev->pci_info->tx_dma_ch_mask & BIT(ch)))
        return -EINVAL;
    tx_ring = &rtwpci->tx_rings[ch];
    bd_ring = &tx_ring->bd_ring;
    if (!bd_ring->head)
        return -ENODEV;
    if (len > RTW89_NYRF_TXBUF)
        return -EINVAL;

    if (tx_ring->wd_busy == RTW89_NYRF_TXWD_NUM)
        rtw89_pci_poll_rpq(rtwdev);
    for (i = 0; i < RTW89_NYRF_TXWD_NUM && !txwd; i++) {
        struct rtw89_nyrf_txwd *w = &tx_ring->wd[(tx_ring->wd_next + i) % RTW89_NYRF_TXWD_NUM];

        if (!w->busy)
            txwd = w;
    }
    if (!txwd) {
        u64 now = rtw89_now_us();

        for (i = 0; i < RTW89_NYRF_TXWD_NUM; i++) {
            struct rtw89_nyrf_txwd *w = &tx_ring->wd[i];

            if (w->busy && now - w->submitted_us > 2000000) {
                w->busy = false;
                tx_ring->wd_busy--;
                tx_ring->tx_lost_report++;
                txwd = w;
                break;
            }
        }
    }
    if (!txwd) {
        tx_ring->tx_full++;
        return -ENOSPC;
    }
    if (rtw89_pci_tx_room(rtwdev, tx_ring, 1) == 0) {
        tx_ring->tx_full++;
        return -ENOSPC;
    }

    memcpy(txwd->buf, frame, len);

    txwp_len = sizeof(*txwp_info);
    txwd_len = rtwdev->chip->txwd_body_size;
    txwd_len += desc_info->en_wd_info ? rtwdev->chip->txwd_info_size : 0;
    memset(txwd->vaddr, 0, txwd_len);

    txwp_info = (struct rtw89_pci_tx_wp_info *)(txwd->vaddr + txwd_len);
    txwp_info->seq0 = cpu_to_le16(txwd->seq | RTW89_PCI_TXWP_VALID);
    txwp_info->seq1 = 0;
    txwp_info->seq2 = 0;
    txwp_info->seq3 = 0;

    txaddr_info_len = rtw89_pci_fill_txaddr_info(rtwdev, txwd->vaddr + txwd_len + txwp_len, len,
                             txwd->buf_dma, &desc_info->addr_info_nr);
    txwd->len = txwd_len + txwp_len + txaddr_info_len;

    rtw89_core_fill_txdesc(rtwdev, desc_info, txwd->vaddr);

    txwd->busy = true;
    txwd->submitted_us = rtw89_now_us();
    tx_ring->wd_busy++;
    tx_ring->wd_next = (txwd->seq + 1) % RTW89_NYRF_TXWD_NUM;

    txbd = (struct rtw89_pci_tx_bd_32 *)bd_ring->head + bd_ring->wp;
    txbd->opt = cpu_to_le16(RTW89_PCI_TXBD_OPT_LS) |
            le16_encode_bits(upper_32_bits(txwd->paddr), RTW89_PCI_TXBD_OPT_DMA_HI);
    txbd->length = cpu_to_le16(txwd->len);
    txbd->dma = cpu_to_le32(txwd->paddr);

    bd_ring->wp = (bd_ring->wp + 1) % bd_ring->len;
    tx_ring->tx_cnt++;
    rtw89_pci_kick(rtwdev, tx_ring);
    return 0;
}

/* -- receiving ---------------------------------------------------------------------------- */

/* Linux's rtw89_pci_rxbd_info_update(): a buffer's first dword, written
 * by the chip. */
static void rtw89_pci_rxbd_info(const u8 *buf, bool *fs, bool *ls, u32 *len)
{
    const struct rtw89_pci_rxbd_info *rxbd_info = (const struct rtw89_pci_rxbd_info *)buf;
    __le32 info = rxbd_info->dword;

    *fs = le32_get_bits(info, RTW89_PCI_RXBD_FS);
    *ls = le32_get_bits(info, RTW89_PCI_RXBD_LS);
    *len = le32_get_bits(info, RTW89_PCI_RXBD_WRITE_SIZE);
}

/* The frames received since the last look: Linux's rtw89_pci_poll_rxq_dma()
 * and rtw89_pci_rxbd_deliver_skbs(), each packet handed to core.c in place.
 * A packet the chip split over several buffers (it does not, with buffers
 * of this size, but its descriptor allows for it) is dropped and counted.
 * The number of buffers looked at. */
int rtw89_pci_poll_rx(struct rtw89_dev *rtwdev, int budget)
{
    struct rtw89_pci_rx_ring *rx_ring = &rtwdev->pci.rx_rings[RTW89_RXCH_RXQ];
    struct rtw89_pci_dma_ring *bd_ring = &rx_ring->bd_ring;
    const u32 rxinfo_size = sizeof(struct rtw89_pci_rxbd_info);
    u32 cnt, n;

    if (!bd_ring->head)
        return 0;
    cnt = rtw89_pci_rxbd_recalc(rtwdev, rx_ring);
    if (!cnt)
        return 0;
    cnt = min_t(u32, budget, cnt);
    __asm__ __volatile__("lfence" ::: "memory"); /* the index before what it says was written */

    for (n = 0; n < cnt; n++) {
        u8 *buf = rx_ring->buf[bd_ring->wp];
        struct rtw89_rx_desc_info desc_info = {0};
        bool fs, ls;
        u32 len, offset;

        rtw89_pci_rxbd_info(buf, &fs, &ls, &len);
        if (!fs || !ls || len > rx_ring->buf_sz) {
            rx_ring->errors++;
        } else {
            rtw89_core_query_rxdesc(rtwdev, &desc_info, buf, rxinfo_size);
            /* first segment has RX desc */
            offset = desc_info.offset + desc_info.rxd_len;
            /* Linux copies what the write size covers, and a single
             * buffer's packet is pkt_size long (the write size counts
             * from the buffer's start, its first dword included, as
             * Linux's release reports show); what is read here must be
             * in the buffer, and a write size that disagrees is noted
             * once, with the numbers, for the log */
            if (offset > len && !rx_ring->short_logged++)
                klog("[rtw89] receive: a packet at %u in a write of %u bytes (length %u)\n", offset, len,
                     desc_info.pkt_size);
            else if (offset <= len && desc_info.pkt_size != len - offset && !rx_ring->short_logged++)
                klog("[rtw89] receive: write of %u bytes for a packet of %u at %u\n", len, desc_info.pkt_size,
                     offset);
            if (offset > rx_ring->buf_sz || desc_info.pkt_size > rx_ring->buf_sz - offset ||
                offset + desc_info.pkt_size > len + sizeof(struct rtw89_pci_rxbd_info)) {
                rx_ring->errors++;
            } else {
                rx_ring->frames++;
                rtw89_core_rx_nyrf(rtwdev, &desc_info, buf + offset, desc_info.pkt_size);
            }
        }
        bd_ring->wp = (bd_ring->wp + 1) % bd_ring->len;
    }

    rtw89_write16(rtwdev, bd_ring->addr.idx, bd_ring->wp);
    return (int)cnt;
}

/* Linux's rtw89_pci_release_rpp(): one release report - the page it names
 * back to the driver, the frame's fate counted. */
static void rtw89_pci_release_rpp(struct rtw89_dev *rtwdev, const struct rtw89_pci_rpp_fmt *rpp)
{
    struct rtw89_pci *rtwpci = &rtwdev->pci;
    struct rtw89_pci_tx_ring *tx_ring;
    struct rtw89_nyrf_txwd *txwd;
    u16 seq;
    u8 qsel, tx_status, txch;

    seq = le32_get_bits(rpp->dword, RTW89_PCI_RPP_SEQ);
    qsel = le32_get_bits(rpp->dword, RTW89_PCI_RPP_QSEL);
    tx_status = le32_get_bits(rpp->dword, RTW89_PCI_RPP_TX_STATUS);
    txch = rtw89_core_get_ch_dma(rtwdev, qsel);

    if (txch == RTW89_TXCH_CH12) {
        rtw89_warn(rtwdev, "should no fwcmd release report\n");
        return;
    }
    if (seq >= RTW89_NYRF_TXWD_NUM) {
        rtw89_warn(rtwdev, "release report for page %u of channel %u, which has %u\n", seq, txch,
               (unsigned)RTW89_NYRF_TXWD_NUM);
        return;
    }

    tx_ring = &rtwpci->tx_rings[txch];
    txwd = &tx_ring->wd[seq];
    if (txwd->busy) {
        txwd->busy = false;
        tx_ring->wd_busy--;
    }

    switch (tx_status) {
    case RTW89_TX_DONE:
        tx_ring->tx_acked++;
        break;
    case RTW89_TX_RETRY_LIMIT:
        tx_ring->tx_retry_lmt++;
        break;
    case RTW89_TX_LIFE_TIME:
        tx_ring->tx_life_time++;
        break;
    case RTW89_TX_MACID_DROP:
        tx_ring->tx_mac_id_drop++;
        break;
    default:
        rtw89_warn(rtwdev, "invalid TX status %x\n", tx_status);
        break;
    }
    rtw89_nyrf_tx_status(rtwdev, txch, seq, tx_status);
}

/* The release reports since the last look: Linux's rtw89_pci_poll_rpq_dma()
 * and rtw89_pci_release_tx_skbs(). */
int rtw89_pci_poll_rpq(struct rtw89_dev *rtwdev)
{
    struct rtw89_pci_rx_ring *rx_ring = &rtwdev->pci.rx_rings[RTW89_RXCH_RPQ];
    struct rtw89_pci_dma_ring *bd_ring = &rx_ring->bd_ring;
    const u32 rpp_size = sizeof(struct rtw89_pci_rpp_fmt);
    const u32 rxinfo_size = sizeof(struct rtw89_pci_rxbd_info);
    u32 cnt, n;

    if (!bd_ring->head)
        return 0;
    cnt = rtw89_pci_rxbd_recalc(rtwdev, rx_ring);
    if (!cnt)
        return 0;
    __asm__ __volatile__("lfence" ::: "memory");

    for (n = 0; n < cnt; n++) {
        u8 *buf = rx_ring->buf[bd_ring->wp];
        struct rtw89_rx_desc_info desc_info = {0};
        bool fs, ls;
        u32 len, offset;

        rtw89_pci_rxbd_info(buf, &fs, &ls, &len);
        if (!fs || !ls || len > rx_ring->buf_sz) {
            rtw89_err(rtwdev, "cannot process RP frame not set FS/LS\n");
            rx_ring->errors++;
        } else {
            rtw89_core_query_rxdesc(rtwdev, &desc_info, buf, rxinfo_size);
            /* first segment has RX desc */
            offset = desc_info.offset + desc_info.rxd_len;
            for (; offset + rpp_size <= len; offset += rpp_size)
                rtw89_pci_release_rpp(rtwdev, (const struct rtw89_pci_rpp_fmt *)(buf + offset));
            rx_ring->frames++;
        }
        bd_ring->wp = (bd_ring->wp + 1) % bd_ring->len;
    }

    rtw89_write16(rtwdev, bd_ring->addr.idx, bd_ring->wp);
    return (int)cnt;
}

/* -- the link's power management ------------------------------------------------------ */

/* Linux turns on the chip's own CLKREQ, ASPM L1 and L1 substate modules
 * when the host has them enabled in the link's configuration (the
 * rtw89_pci_link_cfg() and rtw89_pci_l1ss_cfg() at probe), unless told
 * not to by its disable_clkreq, disable_aspm_l1 and disable_aspm_l1ss
 * parameters - the settings recommended for machines where this chip's
 * link misbehaves. This driver takes those settings, and makes sure of
 * them: the three modules off through Realtek's own functions, and ASPM
 * off in the function's PCI Express link control (this function only:
 * L1 is entered by the downstream end, so that is enough). The link
 * then never sleeps while nyrf, which has no power management for it,
 * is using it. */
void rtw89_pci_link_cfg_nyrf(struct rtw89_dev *rtwdev)
{
#ifndef NYRF_RTW89_HOST
    const pci_dev_t *d = rtwdev->pci.pdev;
    int cap = pci_capability(d, 0x10);
    u32 lnk;

    if (cap) {
        lnk = pci_read(d->bus, d->dev, d->fn, cap + 0x10);
        klog("[rtw89] PCIe link control %04x (ASPM L0s %u, L1 %u, clock requests %u), link status %04x\n",
             lnk & 0xffff, lnk & 1, (lnk >> 1) & 1, (lnk >> 8) & 1, lnk >> 16);
        if (lnk & 3) {
            /* the status half written back as read: its write-1-to-clear
             * bits are only bandwidth notifications */
            pci_write(d->bus, d->dev, d->fn, cap + 0x10, lnk & ~3u);
            klog("[rtw89] ASPM turned off on this function: link control now %04x\n",
                 pci_read(d->bus, d->dev, d->fn, cap + 0x10) & 0xffff);
        }
    } else {
        klog("[rtw89] no PCI Express capability: the link's power management is left alone\n");
    }
#endif
    rtw89_pci_clkreq_set_ax(rtwdev, false);
    rtw89_pci_aspm_set_ax(rtwdev, false);
    rtw89_pci_l1ss_set_ax(rtwdev, false);
}

/* For wifihw: the rings' state. */
void rtw89_pci_ring_info(struct rtw89_dev *rtwdev, u32 txch, u64 *cnt, u64 *acked, u64 *retry, u64 *other,
             u32 *busy)
{
    const struct rtw89_pci_tx_ring *tx_ring = &rtwdev->pci.tx_rings[txch];

    *cnt = tx_ring->tx_cnt;
    *acked = tx_ring->tx_acked;
    *retry = tx_ring->tx_retry_lmt;
    *other = tx_ring->tx_life_time + tx_ring->tx_mac_id_drop + tx_ring->tx_full + tx_ring->tx_lost_report;
    *busy = tx_ring->wd_busy;
}

/* Configuration space a byte at a time, as Realtek's code reaches it (for
 * main.c's log of the link). */
int rtw89_pci_config_read8(struct rtw89_dev *rtwdev, u16 addr, u8 *value)
{
    return rtw89_pci_read_config_byte(rtwdev, addr, value);
}

int rtw89_pci_config_write8(struct rtw89_dev *rtwdev, u16 addr, u8 value)
{
    return rtw89_pci_write_config_byte(rtwdev, addr, value);
}

/* -- the interrupt status, polled ----------------------------------------------------- */

/* Nothing here takes the chip's interrupts: its masks stay clear, and the
 * poll task reads the status registers instead - Linux's
 * rtw89_pci_recognize_intrs(), with the bits its rtw89_pci_config_intr_mask()
 * enables for this chip, and of the events its interrupt thread acts on
 * besides the rings, the one an AX chip can raise: the firmware halting
 * (a "halt C2H", with an error code, the start of Linux's error recovery,
 * which this driver does not have). That is logged and the poll task
 * stops the radio cleanly (rtw89_pci_check_isr returns nonzero). Linux
 * checks the MAC watchdog only in the halt status, where an AX chip's
 * mask never lets it through, so it is not looked for here either. As
 * Linux does, only the bits it reads are cleared. */
#define RTW89_NYRF_INTRS0 (B_AX_TXDMA_STUCK_INT_EN | B_AX_RXDMA_INT_EN | B_AX_RXP1DMA_INT_EN | \
                           B_AX_RPQDMA_INT_EN | B_AX_RXDMA_STUCK_INT_EN | B_AX_RDU_INT_EN |     \
                           B_AX_RPQBD_FULL_INT_EN | B_AX_HS0ISR_IND_INT_EN)
#define RTW89_NYRF_INTRS1 B_AX_HC10ISR_IND_INT_EN

void rtw89_pci_disable_intr_nyrf(struct rtw89_dev *rtwdev)
{
    rtw89_write32(rtwdev, R_AX_HIMR0, 0);
    rtw89_write32(rtwdev, R_AX_PCIE_HIMR00, 0);
    rtw89_write32(rtwdev, R_AX_PCIE_HIMR10, 0);
}

int rtw89_pci_check_isr(struct rtw89_dev *rtwdev)
{
    const struct rtw89_pci_gen_def *gen_def = rtwdev->pci_info->gen_def;
    struct rtw89_pci *rtwpci = &rtwdev->pci;
    u32 hisr0, hisr00, halt, isr0, isr1;

    hisr0 = rtw89_read32(rtwdev, R_AX_HISR0);
    hisr00 = rtw89_read32(rtwdev, R_AX_PCIE_HISR00);
    if (hisr0 == 0xffffffff && hisr00 == 0xffffffff) {
        rtw89_err(rtwdev, "the chip reads all ones: it has gone from the bus\n");
        return -ENODEV;
    }
    halt = hisr0 & B_AX_HALT_C2H_INT_EN; /* rtwpci->halt_c2h_intrs */
    isr0 = hisr00 & RTW89_NYRF_INTRS0;
    isr1 = rtw89_read32(rtwdev, R_AX_PCIE_HISR10) & RTW89_NYRF_INTRS1;
    if (halt)
        rtw89_write32(rtwdev, R_AX_HISR0, halt);
    if (isr0)
        rtw89_write32(rtwdev, R_AX_PCIE_HISR00, isr0);
    if (isr1)
        rtw89_write32(rtwdev, R_AX_PCIE_HISR10, isr1);

    if (isr0 & gen_def->isr_rdu)
        rtwpci->rdu++;

    if (halt & gen_def->isr_halt_c2h) {
        rtwpci->halt_c2h++;
        rtw89_err(rtwdev, "firmware halted: error status %08x (HISR0 %08x)\n",
              rtw89_mac_get_err_status(rtwdev), hisr0);
        return -EIO;
    }
    return 0;
}
