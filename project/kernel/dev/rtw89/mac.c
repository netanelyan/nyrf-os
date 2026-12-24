/* The MAC: power, the data link engine's memory and quotas, the host
 * interface's flow control, the firmware's processor, and the blocks of
 * the MAC proper - DMAC, shared, and CMAC, per band - set up as Realtek's
 * rtw89 sets them up for the RTL8852B.
 *
 * This is Linux's mac.c (v6.12), with efuse.c's map reading, cut to the
 * AX generation of chips and to what the 8852BE uses: no second band, no
 * power saving, no WoWLAN, no error recovery beyond reporting. The
 * functions keep their names, their order and their register sequences;
 * where a line had to change it is to reach this driver's single
 * interface and channel instead of mac80211's (rtw89_mac_vif_init and the
 * port functions take what they need from struct rtw89_vif in core.h).
 *
 * Copyright(c) 2019-2020  Realtek Corporation
 *
 * Dual-licensed GPL-2.0 OR BSD-3-Clause by Realtek; used here under the
 * BSD-3-Clause terms, whose text is in rtw89.h. */

#include "core.h"

static const u32 rtw89_mac_mem_base_addrs_ax[RTW89_MAC_MEM_NUM] = {
    [RTW89_MAC_MEM_AXIDMA]        = AXIDMA_BASE_ADDR,
    [RTW89_MAC_MEM_SHARED_BUF]    = SHARED_BUF_BASE_ADDR,
    [RTW89_MAC_MEM_DMAC_TBL]      = DMAC_TBL_BASE_ADDR,
    [RTW89_MAC_MEM_SHCUT_MACHDR]  = SHCUT_MACHDR_BASE_ADDR,
    [RTW89_MAC_MEM_STA_SCHED]     = STA_SCHED_BASE_ADDR,
    [RTW89_MAC_MEM_RXPLD_FLTR_CAM] = RXPLD_FLTR_CAM_BASE_ADDR,
    [RTW89_MAC_MEM_SECURITY_CAM]  = SECURITY_CAM_BASE_ADDR,
    [RTW89_MAC_MEM_WOW_CAM]       = WOW_CAM_BASE_ADDR,
    [RTW89_MAC_MEM_CMAC_TBL]      = CMAC_TBL_BASE_ADDR,
    [RTW89_MAC_MEM_ADDR_CAM]      = ADDR_CAM_BASE_ADDR,
    [RTW89_MAC_MEM_BA_CAM]        = BA_CAM_BASE_ADDR,
    [RTW89_MAC_MEM_BCN_IE_CAM0]   = BCN_IE_CAM0_BASE_ADDR,
    [RTW89_MAC_MEM_BCN_IE_CAM1]   = BCN_IE_CAM1_BASE_ADDR,
    [RTW89_MAC_MEM_TXD_FIFO_0]    = TXD_FIFO_0_BASE_ADDR,
    [RTW89_MAC_MEM_TXD_FIFO_1]    = TXD_FIFO_1_BASE_ADDR,
    [RTW89_MAC_MEM_TXDATA_FIFO_0] = TXDATA_FIFO_0_BASE_ADDR,
    [RTW89_MAC_MEM_TXDATA_FIFO_1] = TXDATA_FIFO_1_BASE_ADDR,
    [RTW89_MAC_MEM_CPU_LOCAL]     = CPU_LOCAL_BASE_ADDR,
    [RTW89_MAC_MEM_BSSID_CAM]     = BSSID_CAM_BASE_ADDR,
    [RTW89_MAC_MEM_TXD_FIFO_0_V1] = TXD_FIFO_0_BASE_ADDR_V1,
    [RTW89_MAC_MEM_TXD_FIFO_1_V1] = TXD_FIFO_1_BASE_ADDR_V1,
};

/* The DLE's sizes and quotas, by mode: Realtek's table whole, of which the
 * 8852B uses the "SCC" (single channel) and the "DLFW" (firmware download)
 * sets named in rtw8852b.c. */
const struct rtw89_mac_size_set rtw89_mac_size = {
    .hfc_preccfg_pcie = {2, 40, 0, 0, 1, 0, 0, 0},
    .hfc_prec_cfg_c0 = {2, 32, 0, 0, 0, 0, 0, 0},
    .hfc_prec_cfg_c2 = {0, 256, 0, 0, 0, 0, 0, 0},
    /* PCIE 64 */
    .wde_size0 = {RTW89_WDE_PG_64, 4095, 1,},
    .wde_size0_v1 = {RTW89_WDE_PG_64, 3328, 0, 0,},
    /* DLFW */
    .wde_size4 = {RTW89_WDE_PG_64, 0, 4096,},
    .wde_size4_v1 = {RTW89_WDE_PG_64, 0, 3328, 0,},
    /* PCIE 64 */
    .wde_size6 = {RTW89_WDE_PG_64, 512, 0,},
    /* 8852B PCIE SCC */
    .wde_size7 = {RTW89_WDE_PG_64, 510, 2,},
    /* DLFW */
    .wde_size9 = {RTW89_WDE_PG_64, 0, 1024,},
    /* 8852C DLFW */
    .wde_size18 = {RTW89_WDE_PG_64, 0, 2048,},
    /* 8852C PCIE SCC */
    .wde_size19 = {RTW89_WDE_PG_64, 3328, 0,},
    .wde_size23 = {RTW89_WDE_PG_64, 1022, 2,},
    /* PCIE */
    .ple_size0 = {RTW89_PLE_PG_128, 1520, 16,},
    .ple_size0_v1 = {RTW89_PLE_PG_128, 2688, 240, 212992,},
    .ple_size3_v1 = {RTW89_PLE_PG_128, 2928, 0, 212992,},
    /* DLFW */
    .ple_size4 = {RTW89_PLE_PG_128, 64, 1472,},
    /* PCIE 64 */
    .ple_size6 = {RTW89_PLE_PG_128, 496, 16,},
    /* DLFW */
    .ple_size8 = {RTW89_PLE_PG_128, 64, 960,},
    .ple_size9 = {RTW89_PLE_PG_128, 2288, 16,},
    /* 8852C DLFW */
    .ple_size18 = {RTW89_PLE_PG_128, 2544, 16,},
    /* 8852C PCIE SCC */
    .ple_size19 = {RTW89_PLE_PG_128, 1904, 16,},
    /* PCIE 64 */
    .wde_qt0 = {3792, 196, 0, 107,},
    .wde_qt0_v1 = {3302, 6, 0, 20,},
    /* DLFW */
    .wde_qt4 = {0, 0, 0, 0,},
    /* PCIE 64 */
    .wde_qt6 = {448, 48, 0, 16,},
    /* 8852B PCIE SCC */
    .wde_qt7 = {446, 48, 0, 16,},
    /* 8852C DLFW */
    .wde_qt17 = {0, 0, 0,  0,},
    /* 8852C PCIE SCC */
    .wde_qt18 = {3228, 60, 0, 40,},
    .wde_qt23 = {958, 48, 0, 16,},
    .ple_qt0 = {320, 320, 32, 16, 13, 13, 292, 292, 64, 18, 1, 4, 0,},
    .ple_qt1 = {320, 320, 32, 16, 1316, 1316, 1595, 1595, 1367, 1321, 1, 1307, 0,},
    /* PCIE SCC */
    .ple_qt4 = {264, 0, 16, 20, 26, 13, 356, 0, 32, 40, 8,},
    /* PCIE SCC */
    .ple_qt5 = {264, 0, 32, 20, 64, 13, 1101, 0, 64, 128, 120,},
    .ple_qt9 = {0, 0, 32, 256, 0, 0, 0, 0, 0, 0, 1, 0, 0,},
    /* DLFW */
    .ple_qt13 = {0, 0, 16, 48, 0, 0, 0, 0, 0, 0, 0,},
    /* PCIE 64 */
    .ple_qt18 = {147, 0, 16, 20, 17, 13, 89, 0, 32, 14, 8, 0,},
    /* DLFW 52C */
    .ple_qt44 = {0, 0, 16, 256, 0, 0, 0, 0, 0, 0, 0, 0,},
    /* DLFW 52C */
    .ple_qt45 = {0, 0, 32, 256, 0, 0, 0, 0, 0, 0, 0, 0,},
    /* 8852C PCIE SCC */
    .ple_qt46 = {525, 0, 16, 20, 13, 13, 178, 0, 32, 62, 8, 16,},
    /* 8852C PCIE SCC */
    .ple_qt47 = {525, 0, 32, 20, 1034, 13, 1199, 0, 1053, 62, 160, 1037,},
    .ple_qt57 = {147, 0, 16, 20, 13, 13, 178, 0, 32, 14, 8, 0,},
    /* PCIE 64 */
    .ple_qt58 = {147, 0, 16, 20, 157, 13, 229, 0, 172, 14, 24, 0,},
    .ple_qt59 = {147, 0, 32, 20, 1860, 13, 2025, 0, 1879, 14, 24, 0,},
    /* 8852A PCIE WOW */
    .ple_qt_52a_wow = {264, 0, 32, 20, 64, 13, 1005, 0, 64, 128, 120,},
    /* 8852B PCIE WOW */
    .ple_qt_52b_wow = {147, 0, 16, 20, 157, 13, 133, 0, 172, 14, 24, 0,},
    /* 8852BT PCIE WOW */
    .ple_qt_52bt_wow = {147, 0, 32, 20, 1860, 13, 1929, 0, 1879, 14, 24, 0,},
    /* 8851B PCIE WOW */
    .ple_qt_51b_wow = {147, 0, 16, 20, 157, 13, 133, 0, 172, 14, 24, 0,},
    .ple_rsvd_qt0 = {2, 107, 107, 6, 6, 6, 6, 0, 0, 0,},
    .ple_rsvd_qt1 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0,},
    .rsvd0_size0 = {212992, 0,},
    .rsvd1_size0 = {587776, 2048,},
};

static const struct rtw89_port_reg rtw89_port_base_ax = {
    .port_cfg = R_AX_PORT_CFG_P0,
    .tbtt_prohib = R_AX_TBTT_PROHIB_P0,
    .bcn_area = R_AX_BCN_AREA_P0,
    .bcn_early = R_AX_BCNERLYINT_CFG_P0,
    .tbtt_early = R_AX_TBTTERLYINT_CFG_P0,
    .tbtt_agg = R_AX_TBTT_AGG_P0,
    .bcn_space = R_AX_BCN_SPACE_CFG_P0,
    .bcn_forcetx = R_AX_BCN_FORCETX_P0,
    .bcn_err_cnt = R_AX_BCN_ERR_CNT_P0,
    .bcn_err_flag = R_AX_BCN_ERR_FLAG_P0,
    .dtim_ctrl = R_AX_DTIM_CTRL_P0,
    .tbtt_shift = R_AX_TBTT_SHIFT_P0,
    .bcn_cnt_tmr = R_AX_BCN_CNT_TMR_P0,
    .tsftr_l = R_AX_TSFTR_LOW_P0,
    .tsftr_h = R_AX_TSFTR_HIGH_P0,
    .md_tsft = R_AX_MD_TSFT_STMP_CTL,
    .bss_color = R_AX_PTCL_BSS_COLOR_0,
    .mbssid = R_AX_MBSSID_CTRL,
    .mbssid_drop = R_AX_MBSSID_DROP_0,
    .tsf_sync = R_AX_PORT0_TSF_SYNC,
    .ptcl_dbg = R_AX_PTCL_DBG,
    .ptcl_dbg_info = R_AX_PTCL_DBG_INFO,
    .bcn_drop_all = R_AX_BCN_DROP_ALL0,
    .hiq_win = {R_AX_P0MB_HGQ_WINDOW_CFG_0, R_AX_PORT_HGQ_WINDOW_CFG,
                R_AX_PORT_HGQ_WINDOW_CFG + 1, R_AX_PORT_HGQ_WINDOW_CFG + 2,
                R_AX_PORT_HGQ_WINDOW_CFG + 3},
};

#define INVALID_QT_WCPU U16_MAX
#define SET_QUOTA_VAL(_min_x, _max_x, _module, _idx)                            \
    do {                                                                        \
        val = u32_encode_bits(_min_x, B_AX_ ## _module ## _MIN_SIZE_MASK) |      \
              u32_encode_bits(_max_x, B_AX_ ## _module ## _MAX_SIZE_MASK);       \
        rtw89_write32(rtwdev,                                                   \
                      R_AX_ ## _module ## _QTA ## _idx ## _CFG,                 \
                      val);                                                     \
    } while (0)
#define SET_QUOTA(_x, _module, _idx)                                            \
    SET_QUOTA_VAL(min_cfg->_x, max_cfg->_x, _module, _idx)

#define BCN_INTERVAL 100
#define BCN_ERLY_DEF 160
#define BCN_SETUP_DEF 2
#define BCN_HOLD_DEF 200
#define BCN_MASK_DEF 0
#define TBTT_ERLY_DEF 5
#define BCN_SET_UNIT 32
#define BCN_ERLY_SET_DLY (10 * 2)

static void rtw89_mac_mem_write(struct rtw89_dev *rtwdev, u32 offset,
                u32 val, enum rtw89_mac_mem_sel sel)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    u32 addr = mac->mem_base_addrs[sel] + offset;

    rtw89_write32(rtwdev, mac->filter_model_addr, addr);
    rtw89_write32(rtwdev, mac->indir_access_addr, val);
}

static u32 rtw89_mac_mem_read(struct rtw89_dev *rtwdev, u32 offset,
                  enum rtw89_mac_mem_sel sel)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    u32 addr = mac->mem_base_addrs[sel] + offset;

    rtw89_write32(rtwdev, mac->filter_model_addr, addr);
    return rtw89_read32(rtwdev, mac->indir_access_addr);
}

static int rtw89_mac_check_mac_en_ax(struct rtw89_dev *rtwdev, u8 mac_idx,
                     enum rtw89_mac_hwmod_sel sel)
{
    u32 val, r_val;

    if (sel == RTW89_DMAC_SEL) {
        r_val = rtw89_read32(rtwdev, R_AX_DMAC_FUNC_EN);
        val = (B_AX_MAC_FUNC_EN | B_AX_DMAC_FUNC_EN);
    } else if (sel == RTW89_CMAC_SEL && mac_idx == 0) {
        r_val = rtw89_read32(rtwdev, R_AX_CMAC_FUNC_EN);
        val = B_AX_CMAC_EN;
    } else if (sel == RTW89_CMAC_SEL && mac_idx == 1) {
        r_val = rtw89_read32(rtwdev, R_AX_SYS_ISO_CTRL_EXTEND);
        val = B_AX_CMAC1_FEN;
    } else {
        return -EINVAL;
    }
    if (r_val == RTW89_R32_EA || r_val == RTW89_R32_DEAD ||
        (val & r_val) != val)
        return -EFAULT;

    return 0;
}

int rtw89_mac_write_lte(struct rtw89_dev *rtwdev, const u32 offset, u32 val)
{
    u8 lte_ctrl;
    int ret;

    ret = read_poll_timeout(rtw89_read8, lte_ctrl, (lte_ctrl & BIT(5)) != 0,
                50, 50000, false, rtwdev, R_AX_LTE_CTRL + 3);
    if (ret)
        rtw89_err(rtwdev, "[ERR]lte not ready(W)\n");

    rtw89_write32(rtwdev, R_AX_LTE_WDATA, val);
    rtw89_write32(rtwdev, R_AX_LTE_CTRL, 0xC00F0000 | offset);

    return ret;
}

int rtw89_mac_read_lte(struct rtw89_dev *rtwdev, const u32 offset, u32 *val)
{
    u8 lte_ctrl;
    int ret;

    ret = read_poll_timeout(rtw89_read8, lte_ctrl, (lte_ctrl & BIT(5)) != 0,
                50, 50000, false, rtwdev, R_AX_LTE_CTRL + 3);
    if (ret)
        rtw89_err(rtwdev, "[ERR]lte not ready(W)\n");

    rtw89_write32(rtwdev, R_AX_LTE_CTRL, 0x800F0000 | offset);
    *val = rtw89_read32(rtwdev, R_AX_LTE_RDATA);

    return ret;
}

u32 rtw89_mac_get_err_status(struct rtw89_dev *rtwdev)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    u32 err, err_scnr;
    int ret;

    ret = read_poll_timeout(rtw89_read32, err, (err != 0), 1000, 100000,
                false, rtwdev, R_AX_HALT_C2H_CTRL);
    if (ret) {
        rtw89_warn(rtwdev, "Polling FW err status fail\n");
        return ret;
    }

    err = rtw89_read32(rtwdev, R_AX_HALT_C2H);
    rtw89_write32(rtwdev, R_AX_HALT_C2H_CTRL, 0);

    err_scnr = RTW89_ERROR_SCENARIO(err);
    if (err_scnr == RTW89_WCPU_CPU_EXCEPTION)
        err = MAC_AX_ERR_CPU_EXCEPTION;
    else if (err_scnr == RTW89_WCPU_ASSERTION)
        err = MAC_AX_ERR_ASSERTION;
    else if (err_scnr == RTW89_RXI300_ERROR)
        err = MAC_AX_ERR_RXI300;

    /* Linux dumps the error registers here and starts its recovery; this
     * driver reports the code and stops (main.c). */
    (void)mac;

    return err;
}

static int hfc_reset_param(struct rtw89_dev *rtwdev)
{
    struct rtw89_hfc_param *param = &rtwdev->mac.hfc_param;
    struct rtw89_hfc_param_ini param_ini = {NULL};
    u8 qta_mode = rtwdev->mac.dle_info.qta_mode;

    switch (rtwdev->hci.type) {
    case RTW89_HCI_TYPE_PCIE:
        param_ini = rtwdev->chip->hfc_param_ini[qta_mode];
        param->en = 0;
        break;
    default:
        return -EINVAL;
    }

    if (param_ini.pub_cfg)
        param->pub_cfg = *param_ini.pub_cfg;

    if (param_ini.prec_cfg)
        param->prec_cfg = *param_ini.prec_cfg;

    if (param_ini.ch_cfg)
        param->ch_cfg = param_ini.ch_cfg;

    memset(&param->ch_info, 0, sizeof(param->ch_info));
    memset(&param->pub_info, 0, sizeof(param->pub_info));
    param->mode = param_ini.mode;

    return 0;
}

static int hfc_ch_cfg_chk(struct rtw89_dev *rtwdev, u8 ch)
{
    struct rtw89_hfc_param *param = &rtwdev->mac.hfc_param;
    const struct rtw89_hfc_ch_cfg *ch_cfg = param->ch_cfg;
    const struct rtw89_hfc_pub_cfg *pub_cfg = &param->pub_cfg;
    const struct rtw89_hfc_prec_cfg *prec_cfg = &param->prec_cfg;

    if (ch >= RTW89_DMA_CH_NUM)
        return -EINVAL;

    if ((ch_cfg[ch].min && ch_cfg[ch].min < prec_cfg->ch011_prec) ||
        ch_cfg[ch].max > pub_cfg->pub_max)
        return -EINVAL;
    if (ch_cfg[ch].grp >= grp_num)
        return -EINVAL;

    return 0;
}

static int hfc_pub_info_chk(struct rtw89_dev *rtwdev)
{
    struct rtw89_hfc_param *param = &rtwdev->mac.hfc_param;
    const struct rtw89_hfc_pub_cfg *cfg = &param->pub_cfg;
    struct rtw89_hfc_pub_info *info = &param->pub_info;

    if (info->g0_used + info->g1_used + info->pub_aval != cfg->pub_max) {
        if (rtwdev->chip->chip_id == RTL8852A)
            return 0;
        else
            return -EFAULT;
    }

    return 0;
}

static int hfc_pub_cfg_chk(struct rtw89_dev *rtwdev)
{
    struct rtw89_hfc_param *param = &rtwdev->mac.hfc_param;
    const struct rtw89_hfc_pub_cfg *pub_cfg = &param->pub_cfg;

    if (pub_cfg->grp0 + pub_cfg->grp1 != pub_cfg->pub_max)
        return -EFAULT;

    return 0;
}

static int hfc_ch_ctrl(struct rtw89_dev *rtwdev, u8 ch)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    const struct rtw89_page_regs *regs = chip->page_regs;
    struct rtw89_hfc_param *param = &rtwdev->mac.hfc_param;
    const struct rtw89_hfc_ch_cfg *cfg = param->ch_cfg;
    int ret = 0;
    u32 val = 0;

    ret = rtw89_mac_check_mac_en(rtwdev, RTW89_MAC_0, RTW89_DMAC_SEL);
    if (ret)
        return ret;

    ret = hfc_ch_cfg_chk(rtwdev, ch);
    if (ret)
        return ret;

    if (ch > RTW89_DMA_B1HI)
        return -EINVAL;

    val = u32_encode_bits(cfg[ch].min, B_AX_MIN_PG_MASK) |
          u32_encode_bits(cfg[ch].max, B_AX_MAX_PG_MASK) |
          (cfg[ch].grp ? B_AX_GRP : 0);
    rtw89_write32(rtwdev, regs->ach_page_ctrl + ch * 4, val);

    return 0;
}

static int hfc_upd_ch_info(struct rtw89_dev *rtwdev, u8 ch)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    const struct rtw89_page_regs *regs = chip->page_regs;
    struct rtw89_hfc_param *param = &rtwdev->mac.hfc_param;
    struct rtw89_hfc_ch_info *info = param->ch_info;
    const struct rtw89_hfc_ch_cfg *cfg = param->ch_cfg;
    u32 val;
    u32 ret;

    ret = rtw89_mac_check_mac_en(rtwdev, RTW89_MAC_0, RTW89_DMAC_SEL);
    if (ret)
        return ret;

    if (ch > RTW89_DMA_H2C)
        return -EINVAL;

    val = rtw89_read32(rtwdev, regs->ach_page_info + ch * 4);
    info[ch].aval = u32_get_bits(val, B_AX_AVAL_PG_MASK);
    if (ch < RTW89_DMA_H2C)
        info[ch].used = u32_get_bits(val, B_AX_USE_PG_MASK);
    else
        info[ch].used = cfg[ch].min - info[ch].aval;

    return 0;
}

static int hfc_pub_ctrl(struct rtw89_dev *rtwdev)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    const struct rtw89_page_regs *regs = chip->page_regs;
    const struct rtw89_hfc_pub_cfg *cfg = &rtwdev->mac.hfc_param.pub_cfg;
    u32 val;
    int ret;

    ret = rtw89_mac_check_mac_en(rtwdev, RTW89_MAC_0, RTW89_DMAC_SEL);
    if (ret)
        return ret;

    ret = hfc_pub_cfg_chk(rtwdev);
    if (ret)
        return ret;

    val = u32_encode_bits(cfg->grp0, B_AX_PUBPG_G0_MASK) |
          u32_encode_bits(cfg->grp1, B_AX_PUBPG_G1_MASK);
    rtw89_write32(rtwdev, regs->pub_page_ctrl1, val);

    val = u32_encode_bits(cfg->wp_thrd, B_AX_WP_THRD_MASK);
    rtw89_write32(rtwdev, regs->wp_page_ctrl2, val);

    return 0;
}

static void hfc_get_mix_info_ax(struct rtw89_dev *rtwdev)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    const struct rtw89_page_regs *regs = chip->page_regs;
    struct rtw89_hfc_param *param = &rtwdev->mac.hfc_param;
    struct rtw89_hfc_pub_cfg *pub_cfg = &param->pub_cfg;
    struct rtw89_hfc_prec_cfg *prec_cfg = &param->prec_cfg;
    struct rtw89_hfc_pub_info *info = &param->pub_info;
    u32 val;

    val = rtw89_read32(rtwdev, regs->pub_page_info1);
    info->g0_used = u32_get_bits(val, B_AX_G0_USE_PG_MASK);
    info->g1_used = u32_get_bits(val, B_AX_G1_USE_PG_MASK);
    val = rtw89_read32(rtwdev, regs->pub_page_info3);
    info->g0_aval = u32_get_bits(val, B_AX_G0_AVAL_PG_MASK);
    info->g1_aval = u32_get_bits(val, B_AX_G1_AVAL_PG_MASK);
    info->pub_aval =
        u32_get_bits(rtw89_read32(rtwdev, regs->pub_page_info2),
                 B_AX_PUB_AVAL_PG_MASK);
    info->wp_aval =
        u32_get_bits(rtw89_read32(rtwdev, regs->wp_page_info1),
                 B_AX_WP_AVAL_PG_MASK);

    val = rtw89_read32(rtwdev, regs->hci_fc_ctrl);
    param->en = val & B_AX_HCI_FC_EN ? 1 : 0;
    param->h2c_en = val & B_AX_HCI_FC_CH12_EN ? 1 : 0;
    param->mode = u32_get_bits(val, B_AX_HCI_FC_MODE_MASK);
    prec_cfg->ch011_full_cond =
        u32_get_bits(val, B_AX_HCI_FC_WD_FULL_COND_MASK);
    prec_cfg->h2c_full_cond =
        u32_get_bits(val, B_AX_HCI_FC_CH12_FULL_COND_MASK);
    prec_cfg->wp_ch07_full_cond =
        u32_get_bits(val, B_AX_HCI_FC_WP_CH07_FULL_COND_MASK);
    prec_cfg->wp_ch811_full_cond =
        u32_get_bits(val, B_AX_HCI_FC_WP_CH811_FULL_COND_MASK);

    val = rtw89_read32(rtwdev, regs->ch_page_ctrl);
    prec_cfg->ch011_prec = u32_get_bits(val, B_AX_PREC_PAGE_CH011_MASK);
    prec_cfg->h2c_prec = u32_get_bits(val, B_AX_PREC_PAGE_CH12_MASK);

    val = rtw89_read32(rtwdev, regs->pub_page_ctrl2);
    pub_cfg->pub_max = u32_get_bits(val, B_AX_PUBPG_ALL_MASK);

    val = rtw89_read32(rtwdev, regs->wp_page_ctrl1);
    prec_cfg->wp_ch07_prec = u32_get_bits(val, B_AX_PREC_PAGE_WP_CH07_MASK);
    prec_cfg->wp_ch811_prec = u32_get_bits(val, B_AX_PREC_PAGE_WP_CH811_MASK);

    val = rtw89_read32(rtwdev, regs->wp_page_ctrl2);
    pub_cfg->wp_thrd = u32_get_bits(val, B_AX_WP_THRD_MASK);

    val = rtw89_read32(rtwdev, regs->pub_page_ctrl1);
    pub_cfg->grp0 = u32_get_bits(val, B_AX_PUBPG_G0_MASK);
    pub_cfg->grp1 = u32_get_bits(val, B_AX_PUBPG_G1_MASK);
}

static int hfc_upd_mix_info(struct rtw89_dev *rtwdev)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    struct rtw89_hfc_param *param = &rtwdev->mac.hfc_param;
    int ret;

    ret = rtw89_mac_check_mac_en(rtwdev, RTW89_MAC_0, RTW89_DMAC_SEL);
    if (ret)
        return ret;

    mac->hfc_get_mix_info(rtwdev);

    ret = hfc_pub_info_chk(rtwdev);
    if (param->en && ret)
        return ret;

    return 0;
}

static void hfc_h2c_cfg_ax(struct rtw89_dev *rtwdev)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    const struct rtw89_page_regs *regs = chip->page_regs;
    struct rtw89_hfc_param *param = &rtwdev->mac.hfc_param;
    const struct rtw89_hfc_prec_cfg *prec_cfg = &param->prec_cfg;
    u32 val;

    val = u32_encode_bits(prec_cfg->h2c_prec, B_AX_PREC_PAGE_CH12_MASK);
    rtw89_write32(rtwdev, regs->ch_page_ctrl, val);

    rtw89_write32_mask(rtwdev, regs->hci_fc_ctrl,
               B_AX_HCI_FC_CH12_FULL_COND_MASK,
               prec_cfg->h2c_full_cond);
}

static void hfc_mix_cfg_ax(struct rtw89_dev *rtwdev)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    const struct rtw89_page_regs *regs = chip->page_regs;
    struct rtw89_hfc_param *param = &rtwdev->mac.hfc_param;
    const struct rtw89_hfc_pub_cfg *pub_cfg = &param->pub_cfg;
    const struct rtw89_hfc_prec_cfg *prec_cfg = &param->prec_cfg;
    u32 val;

    val = u32_encode_bits(prec_cfg->ch011_prec, B_AX_PREC_PAGE_CH011_MASK) |
          u32_encode_bits(prec_cfg->h2c_prec, B_AX_PREC_PAGE_CH12_MASK);
    rtw89_write32(rtwdev, regs->ch_page_ctrl, val);

    val = u32_encode_bits(pub_cfg->pub_max, B_AX_PUBPG_ALL_MASK);
    rtw89_write32(rtwdev, regs->pub_page_ctrl2, val);

    val = u32_encode_bits(prec_cfg->wp_ch07_prec,
                  B_AX_PREC_PAGE_WP_CH07_MASK) |
          u32_encode_bits(prec_cfg->wp_ch811_prec,
                  B_AX_PREC_PAGE_WP_CH811_MASK);
    rtw89_write32(rtwdev, regs->wp_page_ctrl1, val);

    val = u32_replace_bits(rtw89_read32(rtwdev, regs->hci_fc_ctrl),
                   param->mode, B_AX_HCI_FC_MODE_MASK);
    val = u32_replace_bits(val, prec_cfg->ch011_full_cond,
                   B_AX_HCI_FC_WD_FULL_COND_MASK);
    val = u32_replace_bits(val, prec_cfg->h2c_full_cond,
                   B_AX_HCI_FC_CH12_FULL_COND_MASK);
    val = u32_replace_bits(val, prec_cfg->wp_ch07_full_cond,
                   B_AX_HCI_FC_WP_CH07_FULL_COND_MASK);
    val = u32_replace_bits(val, prec_cfg->wp_ch811_full_cond,
                   B_AX_HCI_FC_WP_CH811_FULL_COND_MASK);
    rtw89_write32(rtwdev, regs->hci_fc_ctrl, val);
}

static void hfc_func_en_ax(struct rtw89_dev *rtwdev, bool en, bool h2c_en)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    const struct rtw89_page_regs *regs = chip->page_regs;
    struct rtw89_hfc_param *param = &rtwdev->mac.hfc_param;
    u32 val;

    val = rtw89_read32(rtwdev, regs->hci_fc_ctrl);
    param->en = en;
    param->h2c_en = h2c_en;
    val = en ? (val | B_AX_HCI_FC_EN) : (val & ~B_AX_HCI_FC_EN);
    val = h2c_en ? (val | B_AX_HCI_FC_CH12_EN) :
             (val & ~B_AX_HCI_FC_CH12_EN);
    rtw89_write32(rtwdev, regs->hci_fc_ctrl, val);
}

int rtw89_mac_hfc_init(struct rtw89_dev *rtwdev, bool reset, bool en, bool h2c_en)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_chip_info *chip = rtwdev->chip;
    u32 dma_ch_mask = chip->dma_ch_mask;
    u8 ch;
    u32 ret = 0;

    if (reset)
        ret = hfc_reset_param(rtwdev);
    if (ret)
        return ret;

    ret = rtw89_mac_check_mac_en(rtwdev, RTW89_MAC_0, RTW89_DMAC_SEL);
    if (ret)
        return ret;

    mac->hfc_func_en(rtwdev, false, false);

    if (!en && h2c_en) {
        mac->hfc_h2c_cfg(rtwdev);
        mac->hfc_func_en(rtwdev, en, h2c_en);
        return ret;
    }

    for (ch = RTW89_DMA_ACH0; ch < RTW89_DMA_H2C; ch++) {
        if (dma_ch_mask & BIT(ch))
            continue;
        ret = hfc_ch_ctrl(rtwdev, ch);
        if (ret)
            return ret;
    }

    ret = hfc_pub_ctrl(rtwdev);
    if (ret)
        return ret;

    mac->hfc_mix_cfg(rtwdev);
    if (en || h2c_en) {
        mac->hfc_func_en(rtwdev, en, h2c_en);
        udelay(10);
    }
    for (ch = RTW89_DMA_ACH0; ch < RTW89_DMA_H2C; ch++) {
        if (dma_ch_mask & BIT(ch))
            continue;
        ret = hfc_upd_ch_info(rtwdev, ch);
        if (ret)
            return ret;
    }
    ret = hfc_upd_mix_info(rtwdev);

    return ret;
}

static int rtw89_mac_power_switch(struct rtw89_dev *rtwdev, bool on)
{
#define PWR_ACT 1
    const struct rtw89_chip_info *chip = rtwdev->chip;
    int (*cfg_func)(struct rtw89_dev *rtwdev);
    int ret;
    u8 val;

    /* The 8852B has power functions, not sequence tables; and nothing
     * here enters power saving, so there is none to leave. */
    if (on) {
        cfg_func = chip->ops->pwr_on_func;
    } else {
        cfg_func = chip->ops->pwr_off_func;
    }

    val = rtw89_read32_mask(rtwdev, R_AX_IC_PWR_STATE, B_AX_WLMAC_PWR_STE_MASK);
    if (on && val == PWR_ACT) {
        rtw89_err(rtwdev, "MAC has already powered on\n");
        return -EBUSY;
    }

    ret = cfg_func(rtwdev);
    if (ret) {
        rtw89_err(rtwdev, "power %s failed: %d (IC_PWR_STATE %08x, SYS_PW_CTRL %08x)\n", on ? "on" : "off", ret,
              rtw89_read32(rtwdev, R_AX_IC_PWR_STATE), rtw89_read32(rtwdev, R_AX_SYS_PW_CTRL));
        return ret;
    }

    if (on) {
        klog("[rtw89] power on: done (IC_PWR_STATE %08x)\n", rtw89_read32(rtwdev, R_AX_IC_PWR_STATE));
        set_bit(RTW89_FLAG_POWERON, rtwdev->flags);
        set_bit(RTW89_FLAG_DMAC_FUNC, rtwdev->flags);
        set_bit(RTW89_FLAG_CMAC0_FUNC, rtwdev->flags);
        rtw89_write8(rtwdev, R_AX_SCOREBOARD + 3, MAC_AX_NOTIFY_TP_MAJOR);
    } else {
        clear_bit(RTW89_FLAG_POWERON, rtwdev->flags);
        clear_bit(RTW89_FLAG_DMAC_FUNC, rtwdev->flags);
        clear_bit(RTW89_FLAG_CMAC0_FUNC, rtwdev->flags);
        clear_bit(RTW89_FLAG_CMAC1_FUNC, rtwdev->flags);
        clear_bit(RTW89_FLAG_FW_RDY, rtwdev->flags);
        rtw89_write8(rtwdev, R_AX_SCOREBOARD + 3, MAC_AX_NOTIFY_PWR_MAJOR);
        rtwdev->entity_active = false;
    }

    return 0;
#undef PWR_ACT
}

void rtw89_mac_pwr_off(struct rtw89_dev *rtwdev)
{
    rtw89_mac_power_switch(rtwdev, false);
}

static int cmac_func_en_ax(struct rtw89_dev *rtwdev, u8 mac_idx, bool en)
{
    u32 func_en = 0;
    u32 ck_en = 0;
    u32 c1pc_en = 0;
    u32 addrl_func_en[] = {R_AX_CMAC_FUNC_EN, R_AX_CMAC_FUNC_EN_C1};
    u32 addrl_ck_en[] = {R_AX_CK_EN, R_AX_CK_EN_C1};

    func_en = B_AX_CMAC_EN | B_AX_CMAC_TXEN | B_AX_CMAC_RXEN |
            B_AX_PHYINTF_EN | B_AX_CMAC_DMA_EN | B_AX_PTCLTOP_EN |
            B_AX_SCHEDULER_EN | B_AX_TMAC_EN | B_AX_RMAC_EN |
            B_AX_CMAC_CRPRT;
    ck_en = B_AX_CMAC_CKEN | B_AX_PHYINTF_CKEN | B_AX_CMAC_DMA_CKEN |
              B_AX_PTCLTOP_CKEN | B_AX_SCHEDULER_CKEN | B_AX_TMAC_CKEN |
              B_AX_RMAC_CKEN;
    c1pc_en = B_AX_R_SYM_WLCMAC1_PC_EN |
            B_AX_R_SYM_WLCMAC1_P1_PC_EN |
            B_AX_R_SYM_WLCMAC1_P2_PC_EN |
            B_AX_R_SYM_WLCMAC1_P3_PC_EN |
            B_AX_R_SYM_WLCMAC1_P4_PC_EN;

    if (en) {
        if (mac_idx == RTW89_MAC_1) {
            rtw89_write32_set(rtwdev, R_AX_AFE_CTRL1, c1pc_en);
            rtw89_write32_clr(rtwdev, R_AX_SYS_ISO_CTRL_EXTEND,
                      B_AX_R_SYM_ISO_CMAC12PP);
            rtw89_write32_set(rtwdev, R_AX_SYS_ISO_CTRL_EXTEND,
                      B_AX_CMAC1_FEN);
        }
        rtw89_write32_set(rtwdev, addrl_ck_en[mac_idx], ck_en);
        rtw89_write32_set(rtwdev, addrl_func_en[mac_idx], func_en);
    } else {
        rtw89_write32_clr(rtwdev, addrl_func_en[mac_idx], func_en);
        rtw89_write32_clr(rtwdev, addrl_ck_en[mac_idx], ck_en);
        if (mac_idx == RTW89_MAC_1) {
            rtw89_write32_clr(rtwdev, R_AX_SYS_ISO_CTRL_EXTEND,
                      B_AX_CMAC1_FEN);
            rtw89_write32_set(rtwdev, R_AX_SYS_ISO_CTRL_EXTEND,
                      B_AX_R_SYM_ISO_CMAC12PP);
            rtw89_write32_clr(rtwdev, R_AX_AFE_CTRL1, c1pc_en);
        }
    }

    return 0;
}

static int dmac_func_en_ax(struct rtw89_dev *rtwdev)
{
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    u32 val32;

    if (chip_id == RTL8852C)
        val32 = (B_AX_MAC_FUNC_EN | B_AX_DMAC_FUNC_EN |
             B_AX_MAC_SEC_EN | B_AX_DISPATCHER_EN |
             B_AX_DLE_CPUIO_EN | B_AX_PKT_IN_EN |
             B_AX_DMAC_TBL_EN | B_AX_PKT_BUF_EN |
             B_AX_STA_SCH_EN | B_AX_TXPKT_CTRL_EN |
             B_AX_WD_RLS_EN | B_AX_MPDU_PROC_EN |
             B_AX_DMAC_CRPRT | B_AX_H_AXIDMA_EN);
    else
        val32 = (B_AX_MAC_FUNC_EN | B_AX_DMAC_FUNC_EN |
             B_AX_MAC_SEC_EN | B_AX_DISPATCHER_EN |
             B_AX_DLE_CPUIO_EN | B_AX_PKT_IN_EN |
             B_AX_DMAC_TBL_EN | B_AX_PKT_BUF_EN |
             B_AX_STA_SCH_EN | B_AX_TXPKT_CTRL_EN |
             B_AX_WD_RLS_EN | B_AX_MPDU_PROC_EN |
             B_AX_DMAC_CRPRT);
    rtw89_write32(rtwdev, R_AX_DMAC_FUNC_EN, val32);

    val32 = (B_AX_MAC_SEC_CLK_EN | B_AX_DISPATCHER_CLK_EN |
         B_AX_DLE_CPUIO_CLK_EN | B_AX_PKT_IN_CLK_EN |
         B_AX_STA_SCH_CLK_EN | B_AX_TXPKT_CTRL_CLK_EN |
         B_AX_WD_RLS_CLK_EN | B_AX_BBRPT_CLK_EN);
    if (chip_id == RTL8852BT)
        val32 |= B_AX_AXIDMA_CLK_EN;
    rtw89_write32(rtwdev, R_AX_DMAC_CLK_EN, val32);

    return 0;
}

static int chip_func_en_ax(struct rtw89_dev *rtwdev)
{
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;

    if (chip_id == RTL8852A || rtw89_is_rtl885xb(rtwdev))
        rtw89_write32_set(rtwdev, R_AX_SPS_DIG_ON_CTRL0,
                  B_AX_OCP_L1_MASK);

    return 0;
}

static int sys_init_ax(struct rtw89_dev *rtwdev)
{
    int ret;

    ret = dmac_func_en_ax(rtwdev);
    if (ret)
        return ret;

    ret = cmac_func_en_ax(rtwdev, 0, true);
    if (ret)
        return ret;

    ret = chip_func_en_ax(rtwdev);
    if (ret)
        return ret;

    return ret;
}

static const struct rtw89_dle_mem *get_dle_mem_cfg(struct rtw89_dev *rtwdev,
                           enum rtw89_qta_mode mode)
{
    struct rtw89_mac_info *mac = &rtwdev->mac;
    const struct rtw89_dle_mem *cfg;

    cfg = &rtwdev->chip->dle_mem[mode];
    if (!cfg)
        return NULL;

    if (cfg->mode != mode) {
        rtw89_warn(rtwdev, "qta mode unmatch!\n");
        return NULL;
    }

    mac->dle_info.rsvd_qt = cfg->rsvd_qt;
    mac->dle_info.ple_pg_size = cfg->ple_size->pge_size;
    mac->dle_info.ple_free_pg = cfg->ple_size->lnk_pge_num;
    mac->dle_info.qta_mode = mode;
    mac->dle_info.c0_rx_qta = cfg->ple_min_qt->cma0_dma;
    mac->dle_info.c1_rx_qta = cfg->ple_min_qt->cma1_dma;

    return cfg;
}

static inline u32 dle_used_size(const struct rtw89_dle_mem *cfg)
{
    const struct rtw89_dle_size *wde = cfg->wde_size;
    const struct rtw89_dle_size *ple = cfg->ple_size;
    u32 used;

    used = wde->pge_size * (wde->lnk_pge_num + wde->unlnk_pge_num) +
           ple->pge_size * (ple->lnk_pge_num + ple->unlnk_pge_num);

    if (cfg->rsvd0_size && cfg->rsvd1_size) {
        used += cfg->rsvd0_size->size;
        used += cfg->rsvd1_size->size;
    }

    return used;
}

static u32 dle_expected_used_size(struct rtw89_dev *rtwdev,
                  enum rtw89_qta_mode mode)
{
    u32 size = rtwdev->chip->fifo_size;

    if (mode == RTW89_QTA_SCC)
        size -= rtwdev->chip->dle_scc_rsvd_size;

    return size;
}

static void dle_func_en_ax(struct rtw89_dev *rtwdev, bool enable)
{
    if (enable)
        rtw89_write32_set(rtwdev, R_AX_DMAC_FUNC_EN,
                  B_AX_DLE_WDE_EN | B_AX_DLE_PLE_EN);
    else
        rtw89_write32_clr(rtwdev, R_AX_DMAC_FUNC_EN,
                  B_AX_DLE_WDE_EN | B_AX_DLE_PLE_EN);
}

static void dle_clk_en_ax(struct rtw89_dev *rtwdev, bool enable)
{
    u32 val = B_AX_DLE_WDE_CLK_EN | B_AX_DLE_PLE_CLK_EN;

    if (enable) {
        if (rtwdev->chip->chip_id == RTL8851B)
            val |= B_AX_AXIDMA_CLK_EN;
        rtw89_write32_set(rtwdev, R_AX_DMAC_CLK_EN, val);
    } else {
        rtw89_write32_clr(rtwdev, R_AX_DMAC_CLK_EN, val);
    }
}

static int dle_mix_cfg_ax(struct rtw89_dev *rtwdev, const struct rtw89_dle_mem *cfg)
{
    const struct rtw89_dle_size *size_cfg;
    u32 val;
    u8 bound = 0;

    val = rtw89_read32(rtwdev, R_AX_WDE_PKTBUF_CFG);
    size_cfg = cfg->wde_size;

    switch (size_cfg->pge_size) {
    default:
    case RTW89_WDE_PG_64:
        val = u32_replace_bits(val, S_AX_WDE_PAGE_SEL_64,
                       B_AX_WDE_PAGE_SEL_MASK);
        break;
    case RTW89_WDE_PG_128:
        val = u32_replace_bits(val, S_AX_WDE_PAGE_SEL_128,
                       B_AX_WDE_PAGE_SEL_MASK);
        break;
    case RTW89_WDE_PG_256:
        rtw89_err(rtwdev, "[ERR]WDE DLE doesn't support 256 byte!\n");
        return -EINVAL;
    }

    val = u32_replace_bits(val, bound, B_AX_WDE_START_BOUND_MASK);
    val = u32_replace_bits(val, size_cfg->lnk_pge_num,
                   B_AX_WDE_FREE_PAGE_NUM_MASK);
    rtw89_write32(rtwdev, R_AX_WDE_PKTBUF_CFG, val);

    val = rtw89_read32(rtwdev, R_AX_PLE_PKTBUF_CFG);
    bound = (size_cfg->lnk_pge_num + size_cfg->unlnk_pge_num)
                * size_cfg->pge_size / DLE_BOUND_UNIT;
    size_cfg = cfg->ple_size;

    switch (size_cfg->pge_size) {
    default:
    case RTW89_PLE_PG_64:
        rtw89_err(rtwdev, "[ERR]PLE DLE doesn't support 64 byte!\n");
        return -EINVAL;
    case RTW89_PLE_PG_128:
        val = u32_replace_bits(val, S_AX_PLE_PAGE_SEL_128,
                       B_AX_PLE_PAGE_SEL_MASK);
        break;
    case RTW89_PLE_PG_256:
        val = u32_replace_bits(val, S_AX_PLE_PAGE_SEL_256,
                       B_AX_PLE_PAGE_SEL_MASK);
        break;
    }

    val = u32_replace_bits(val, bound, B_AX_PLE_START_BOUND_MASK);
    val = u32_replace_bits(val, size_cfg->lnk_pge_num,
                   B_AX_PLE_FREE_PAGE_NUM_MASK);
    rtw89_write32(rtwdev, R_AX_PLE_PKTBUF_CFG, val);

    return 0;
}

static int chk_dle_rdy_ax(struct rtw89_dev *rtwdev, bool wde_or_ple)
{
    u32 reg, mask;
    u32 ini;

    if (wde_or_ple) {
        reg = R_AX_WDE_INI_STATUS;
        mask = WDE_MGN_INI_RDY;
    } else {
        reg = R_AX_PLE_INI_STATUS;
        mask = PLE_MGN_INI_RDY;
    }

    return read_poll_timeout(rtw89_read32, ini, (ini & mask) == mask, 1,
                2000, false, rtwdev, reg);
}

static void wde_quota_cfg_ax(struct rtw89_dev *rtwdev,
                 const struct rtw89_wde_quota *min_cfg,
                 const struct rtw89_wde_quota *max_cfg,
                 u16 ext_wde_min_qt_wcpu)
{
    u16 min_qt_wcpu = ext_wde_min_qt_wcpu != INVALID_QT_WCPU ?
              ext_wde_min_qt_wcpu : min_cfg->wcpu;
    u32 val;

    SET_QUOTA(hif, WDE, 0);
    SET_QUOTA_VAL(min_qt_wcpu, max_cfg->wcpu, WDE, 1);
    SET_QUOTA(pkt_in, WDE, 3);
    SET_QUOTA(cpu_io, WDE, 4);
}

static void ple_quota_cfg_ax(struct rtw89_dev *rtwdev,
                 const struct rtw89_ple_quota *min_cfg,
                 const struct rtw89_ple_quota *max_cfg)
{
    u32 val;

    SET_QUOTA(cma0_tx, PLE, 0);
    SET_QUOTA(cma1_tx, PLE, 1);
    SET_QUOTA(c2h, PLE, 2);
    SET_QUOTA(h2c, PLE, 3);
    SET_QUOTA(wcpu, PLE, 4);
    SET_QUOTA(mpdu_proc, PLE, 5);
    SET_QUOTA(cma0_dma, PLE, 6);
    SET_QUOTA(cma1_dma, PLE, 7);
    SET_QUOTA(bb_rpt, PLE, 8);
    SET_QUOTA(wd_rel, PLE, 9);
    SET_QUOTA(cpu_io, PLE, 10);
    if (rtwdev->chip->chip_id == RTL8852C)
        SET_QUOTA(tx_rpt, PLE, 11);
}

static void dle_quota_cfg(struct rtw89_dev *rtwdev,
              const struct rtw89_dle_mem *cfg,
              u16 ext_wde_min_qt_wcpu)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;

    mac->wde_quota_cfg(rtwdev, cfg->wde_min_qt, cfg->wde_max_qt, ext_wde_min_qt_wcpu);
    mac->ple_quota_cfg(rtwdev, cfg->ple_min_qt, cfg->ple_max_qt);
}

int rtw89_mac_dle_init(struct rtw89_dev *rtwdev, enum rtw89_qta_mode mode,
               enum rtw89_qta_mode ext_mode)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_dle_mem *cfg, *ext_cfg;
    u16 ext_wde_min_qt_wcpu = INVALID_QT_WCPU;
    int ret;

    ret = rtw89_mac_check_mac_en(rtwdev, RTW89_MAC_0, RTW89_DMAC_SEL);
    if (ret)
        return ret;

    cfg = get_dle_mem_cfg(rtwdev, mode);
    if (!cfg) {
        rtw89_err(rtwdev, "[ERR]get_dle_mem_cfg\n");
        ret = -EINVAL;
        goto error;
    }

    if (mode == RTW89_QTA_DLFW) {
        ext_cfg = get_dle_mem_cfg(rtwdev, ext_mode);
        if (!ext_cfg) {
            rtw89_err(rtwdev, "[ERR]get_dle_ext_mem_cfg %d\n",
                  ext_mode);
            ret = -EINVAL;
            goto error;
        }
        ext_wde_min_qt_wcpu = ext_cfg->wde_min_qt->wcpu;
    }

    if (dle_used_size(cfg) != dle_expected_used_size(rtwdev, mode)) {
        rtw89_err(rtwdev, "[ERR]wd/dle mem cfg\n");
        ret = -EINVAL;
        goto error;
    }

    mac->dle_func_en(rtwdev, false);
    mac->dle_clk_en(rtwdev, true);

    ret = mac->dle_mix_cfg(rtwdev, cfg);
    if (ret) {
        rtw89_err(rtwdev, "[ERR] dle mix cfg\n");
        goto error;
    }
    dle_quota_cfg(rtwdev, cfg, ext_wde_min_qt_wcpu);

    mac->dle_func_en(rtwdev, true);

    ret = mac->chk_dle_rdy(rtwdev, true);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]WDE cfg ready\n");
        return ret;
    }

    ret = mac->chk_dle_rdy(rtwdev, false);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]PLE cfg ready\n");
        return ret;
    }

    return 0;
error:
    mac->dle_func_en(rtwdev, false);
    rtw89_err(rtwdev, "[ERR]trxcfg wde 0x8900 = %x\n",
          rtw89_read32(rtwdev, R_AX_WDE_INI_STATUS));
    rtw89_err(rtwdev, "[ERR]trxcfg ple 0x8D00 = %x\n",
          rtw89_read32(rtwdev, R_AX_PLE_INI_STATUS));

    return ret;
}

static void _patch_ss2f_path(struct rtw89_dev *rtwdev)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;

    if (chip->chip_id == RTL8852A || rtw89_is_rtl885xb(rtwdev))
        return;

    rtw89_write32_mask(rtwdev, R_AX_SS2FINFO_PATH, B_AX_SS_DEST_QUEUE_MASK,
               SS2F_PATH_WLCPU);
}

static int sta_sch_init_ax(struct rtw89_dev *rtwdev)
{
    u32 p_val;
    u8 val;
    int ret;

    ret = rtw89_mac_check_mac_en(rtwdev, RTW89_MAC_0, RTW89_DMAC_SEL);
    if (ret)
        return ret;

    val = rtw89_read8(rtwdev, R_AX_SS_CTRL);
    val |= B_AX_SS_EN;
    rtw89_write8(rtwdev, R_AX_SS_CTRL, val);

    ret = read_poll_timeout(rtw89_read32, p_val, p_val & B_AX_SS_INIT_DONE_1,
                1, TRXCFG_WAIT_CNT, false, rtwdev, R_AX_SS_CTRL);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]STA scheduler init\n");
        return ret;
    }

    rtw89_write32_set(rtwdev, R_AX_SS_CTRL, B_AX_SS_WARM_INIT_FLG);
    rtw89_write32_clr(rtwdev, R_AX_SS_CTRL, B_AX_SS_NONEMPTY_SS2FINFO_EN);

    _patch_ss2f_path(rtwdev);

    return 0;
}

static int mpdu_proc_init_ax(struct rtw89_dev *rtwdev)
{
    int ret;

    ret = rtw89_mac_check_mac_en(rtwdev, RTW89_MAC_0, RTW89_DMAC_SEL);
    if (ret)
        return ret;

    rtw89_write32(rtwdev, R_AX_ACTION_FWD0, TRXCFG_MPDU_PROC_ACT_FRWD);
    rtw89_write32(rtwdev, R_AX_TF_FWD, TRXCFG_MPDU_PROC_TF_FRWD);
    rtw89_write32_set(rtwdev, R_AX_MPDU_PROC,
              B_AX_APPEND_FCS | B_AX_A_ICV_ERR);
    rtw89_write32(rtwdev, R_AX_CUT_AMSDU_CTRL, TRXCFG_MPDU_PROC_CUT_CTRL);

    return 0;
}

static int sec_eng_init_ax(struct rtw89_dev *rtwdev)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    u32 val = 0;
    int ret;

    ret = rtw89_mac_check_mac_en(rtwdev, RTW89_MAC_0, RTW89_DMAC_SEL);
    if (ret)
        return ret;

    val = rtw89_read32(rtwdev, R_AX_SEC_ENG_CTRL);
    /* init clock */
    val |= (B_AX_CLK_EN_CGCMP | B_AX_CLK_EN_WAPI | B_AX_CLK_EN_WEP_TKIP);
    /* init TX encryption */
    val |= (B_AX_SEC_TX_ENC | B_AX_SEC_RX_DEC);
    val |= (B_AX_MC_DEC | B_AX_BC_DEC);
    if (chip->chip_id == RTL8852C)
        val |= B_AX_UC_MGNT_DEC;
    if (chip->chip_id == RTL8852A || chip->chip_id == RTL8852B ||
        chip->chip_id == RTL8851B)
        val &= ~B_AX_TX_PARTIAL_MODE;
    rtw89_write32(rtwdev, R_AX_SEC_ENG_CTRL, val);

    /* init MIC ICV append */
    val = rtw89_read32(rtwdev, R_AX_SEC_MPDU_PROC);
    val |= (B_AX_APPEND_ICV | B_AX_APPEND_MIC);

    /* option init */
    rtw89_write32(rtwdev, R_AX_SEC_MPDU_PROC, val);

    if (chip->chip_id == RTL8852C)
        rtw89_write32_mask(rtwdev, R_AX_SEC_DEBUG1,
                   B_AX_TX_TIMEOUT_SEL_MASK, AX_TX_TO_VAL);

    return 0;
}

static int dmac_init_ax(struct rtw89_dev *rtwdev, u8 mac_idx)
{
    int ret;

    ret = rtw89_mac_dle_init(rtwdev, rtwdev->mac.qta_mode, RTW89_QTA_INVALID);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]DLE init %d\n", ret);
        return ret;
    }


    ret = rtw89_mac_hfc_init(rtwdev, true, true, true);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]HCI FC init %d\n", ret);
        return ret;
    }

    ret = sta_sch_init_ax(rtwdev);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]STA SCH init %d\n", ret);
        return ret;
    }

    ret = mpdu_proc_init_ax(rtwdev);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]MPDU Proc init %d\n", ret);
        return ret;
    }

    ret = sec_eng_init_ax(rtwdev);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]Security Engine init %d\n", ret);
        return ret;
    }

    return ret;
}

static int addr_cam_init_ax(struct rtw89_dev *rtwdev, u8 mac_idx)
{
    u32 val, reg;
    u16 p_val;
    int ret;

    ret = rtw89_mac_check_mac_en(rtwdev, mac_idx, RTW89_CMAC_SEL);
    if (ret)
        return ret;

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_ADDR_CAM_CTRL, mac_idx);

    val = rtw89_read32(rtwdev, reg);
    val |= u32_encode_bits(0x7f, B_AX_ADDR_CAM_RANGE_MASK) |
           B_AX_ADDR_CAM_CLR | B_AX_ADDR_CAM_EN;
    rtw89_write32(rtwdev, reg, val);

    ret = read_poll_timeout(rtw89_read16, p_val, !(p_val & B_AX_ADDR_CAM_CLR),
                1, TRXCFG_WAIT_CNT, false, rtwdev, reg);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]ADDR_CAM reset\n");
        return ret;
    }

    return 0;
}

static int scheduler_init_ax(struct rtw89_dev *rtwdev, u8 mac_idx)
{
    u32 ret;
    u32 reg;
    u32 val;

    ret = rtw89_mac_check_mac_en(rtwdev, mac_idx, RTW89_CMAC_SEL);
    if (ret)
        return ret;

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_PREBKF_CFG_1, mac_idx);
    if (rtwdev->chip->chip_id == RTL8852C)
        rtw89_write32_mask(rtwdev, reg, B_AX_SIFS_MACTXEN_T1_MASK,
                   SIFS_MACTXEN_T1_V1);
    else
        rtw89_write32_mask(rtwdev, reg, B_AX_SIFS_MACTXEN_T1_MASK,
                   SIFS_MACTXEN_T1);

    if (rtw89_is_rtl885xb(rtwdev)) {
        reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_SCH_EXT_CTRL, mac_idx);
        rtw89_write32_set(rtwdev, reg, B_AX_PORT_RST_TSF_ADV);
    }

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_CCA_CFG_0, mac_idx);
    rtw89_write32_clr(rtwdev, reg, B_AX_BTCCA_EN);

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_PREBKF_CFG_0, mac_idx);
    if (rtwdev->chip->chip_id == RTL8852C) {
        val = rtw89_read32_mask(rtwdev, R_AX_SEC_ENG_CTRL,
                    B_AX_TX_PARTIAL_MODE);
        if (!val)
            rtw89_write32_mask(rtwdev, reg, B_AX_PREBKF_TIME_MASK,
                       SCH_PREBKF_24US);
    } else {
        rtw89_write32_mask(rtwdev, reg, B_AX_PREBKF_TIME_MASK,
                   SCH_PREBKF_24US);
    }

    return 0;
}

static int rtw89_mac_typ_fltr_opt_ax(struct rtw89_dev *rtwdev,
                     enum rtw89_machdr_frame_type type,
                     enum rtw89_mac_fwd_target fwd_target,
                     u8 mac_idx)
{
    u32 reg;
    u32 val;

    switch (fwd_target) {
    case RTW89_FWD_DONT_CARE:
        val = RX_FLTR_FRAME_DROP;
        break;
    case RTW89_FWD_TO_HOST:
        val = RX_FLTR_FRAME_TO_HOST;
        break;
    case RTW89_FWD_TO_WLAN_CPU:
        val = RX_FLTR_FRAME_TO_WLCPU;
        break;
    default:
        rtw89_err(rtwdev, "[ERR]set rx filter fwd target err\n");
        return -EINVAL;
    }

    switch (type) {
    case RTW89_MGNT:
        reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_MGNT_FLTR, mac_idx);
        break;
    case RTW89_CTRL:
        reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_CTRL_FLTR, mac_idx);
        break;
    case RTW89_DATA:
        reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_DATA_FLTR, mac_idx);
        break;
    default:
        rtw89_err(rtwdev, "[ERR]set rx filter type err\n");
        return -EINVAL;
    }
    rtw89_write32(rtwdev, reg, val);

    return 0;
}

static int rx_fltr_init_ax(struct rtw89_dev *rtwdev, u8 mac_idx)
{
    int ret, i;
    u32 mac_ftlr, plcp_ftlr;

    ret = rtw89_mac_check_mac_en(rtwdev, mac_idx, RTW89_CMAC_SEL);
    if (ret)
        return ret;

    for (i = RTW89_MGNT; i <= RTW89_DATA; i++) {
        ret = rtw89_mac_typ_fltr_opt_ax(rtwdev, i, RTW89_FWD_TO_HOST,
                        mac_idx);
        if (ret)
            return ret;
    }
    mac_ftlr = rtwdev->hal.rx_fltr;
    plcp_ftlr = B_AX_CCK_CRC_CHK | B_AX_CCK_SIG_CHK |
            B_AX_LSIG_PARITY_CHK_EN | B_AX_SIGA_CRC_CHK |
            B_AX_VHT_SU_SIGB_CRC_CHK | B_AX_VHT_MU_SIGB_CRC_CHK |
            B_AX_HE_SIGB_CRC_CHK;
    rtw89_write32(rtwdev, rtw89_mac_reg_by_idx(rtwdev, R_AX_RX_FLTR_OPT, mac_idx),
              mac_ftlr);
    rtw89_write16(rtwdev, rtw89_mac_reg_by_idx(rtwdev, R_AX_PLCP_HDR_FLTR, mac_idx),
              plcp_ftlr);

    return 0;
}

static void _patch_dis_resp_chk(struct rtw89_dev *rtwdev, u8 mac_idx)
{
    u32 reg, val32;
    u32 b_rsp_chk_nav, b_rsp_chk_cca;

    b_rsp_chk_nav = B_AX_RSP_CHK_TXNAV | B_AX_RSP_CHK_INTRA_NAV |
            B_AX_RSP_CHK_BASIC_NAV;
    b_rsp_chk_cca = B_AX_RSP_CHK_SEC_CCA_80 | B_AX_RSP_CHK_SEC_CCA_40 |
            B_AX_RSP_CHK_SEC_CCA_20 | B_AX_RSP_CHK_BTCCA |
            B_AX_RSP_CHK_EDCCA | B_AX_RSP_CHK_CCA;

    switch (rtwdev->chip->chip_id) {
    case RTL8852A:
    case RTL8852B:
        reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_RSP_CHK_SIG, mac_idx);
        val32 = rtw89_read32(rtwdev, reg) & ~b_rsp_chk_nav;
        rtw89_write32(rtwdev, reg, val32);

        reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_TRXPTCL_RESP_0, mac_idx);
        val32 = rtw89_read32(rtwdev, reg) & ~b_rsp_chk_cca;
        rtw89_write32(rtwdev, reg, val32);
        break;
    default:
        reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_RSP_CHK_SIG, mac_idx);
        val32 = rtw89_read32(rtwdev, reg) | b_rsp_chk_nav;
        rtw89_write32(rtwdev, reg, val32);

        reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_TRXPTCL_RESP_0, mac_idx);
        val32 = rtw89_read32(rtwdev, reg) | b_rsp_chk_cca;
        rtw89_write32(rtwdev, reg, val32);
        break;
    }
}

static int cca_ctrl_init_ax(struct rtw89_dev *rtwdev, u8 mac_idx)
{
    u32 val, reg;
    int ret;

    ret = rtw89_mac_check_mac_en(rtwdev, mac_idx, RTW89_CMAC_SEL);
    if (ret)
        return ret;

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_CCA_CONTROL, mac_idx);
    val = rtw89_read32(rtwdev, reg);
    val |= (B_AX_TB_CHK_BASIC_NAV | B_AX_TB_CHK_BTCCA |
        B_AX_TB_CHK_EDCCA | B_AX_TB_CHK_CCA_P20 |
        B_AX_SIFS_CHK_BTCCA | B_AX_SIFS_CHK_CCA_P20 |
        B_AX_CTN_CHK_INTRA_NAV |
        B_AX_CTN_CHK_BASIC_NAV | B_AX_CTN_CHK_BTCCA |
        B_AX_CTN_CHK_EDCCA | B_AX_CTN_CHK_CCA_S80 |
        B_AX_CTN_CHK_CCA_S40 | B_AX_CTN_CHK_CCA_S20 |
        B_AX_CTN_CHK_CCA_P20);
    val &= ~(B_AX_TB_CHK_TX_NAV | B_AX_TB_CHK_CCA_S80 |
         B_AX_TB_CHK_CCA_S40 | B_AX_TB_CHK_CCA_S20 |
         B_AX_SIFS_CHK_CCA_S80 | B_AX_SIFS_CHK_CCA_S40 |
         B_AX_SIFS_CHK_CCA_S20 | B_AX_CTN_CHK_TXNAV |
         B_AX_SIFS_CHK_EDCCA);

    rtw89_write32(rtwdev, reg, val);

    _patch_dis_resp_chk(rtwdev, mac_idx);

    return 0;
}

static int nav_ctrl_init_ax(struct rtw89_dev *rtwdev)
{
    rtw89_write32_set(rtwdev, R_AX_WMAC_NAV_CTL, B_AX_WMAC_PLCP_UP_NAV_EN |
                             B_AX_WMAC_TF_UP_NAV_EN |
                             B_AX_WMAC_NAV_UPPER_EN);
    rtw89_write32_mask(rtwdev, R_AX_WMAC_NAV_CTL, B_AX_WMAC_NAV_UPPER_MASK, NAV_25MS);

    return 0;
}

static int spatial_reuse_init_ax(struct rtw89_dev *rtwdev, u8 mac_idx)
{
    u32 reg;
    int ret;

    ret = rtw89_mac_check_mac_en(rtwdev, mac_idx, RTW89_CMAC_SEL);
    if (ret)
        return ret;
    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_RX_SR_CTRL, mac_idx);
    rtw89_write8_clr(rtwdev, reg, B_AX_SR_EN);

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_BSSID_SRC_CTRL, mac_idx);
    rtw89_write8_set(rtwdev, reg, B_AX_PLCP_SRC_EN);

    return 0;
}

static int tmac_init_ax(struct rtw89_dev *rtwdev, u8 mac_idx)
{
    u32 reg;
    int ret;

    ret = rtw89_mac_check_mac_en(rtwdev, mac_idx, RTW89_CMAC_SEL);
    if (ret)
        return ret;

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_MAC_LOOPBACK, mac_idx);
    rtw89_write32_clr(rtwdev, reg, B_AX_MACLBK_EN);

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_TCR0, mac_idx);
    rtw89_write32_mask(rtwdev, reg, B_AX_TCR_UDF_THSD_MASK, TCR_UDF_THSD);

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_TXD_FIFO_CTRL, mac_idx);
    rtw89_write32_mask(rtwdev, reg, B_AX_TXDFIFO_HIGH_MCS_THRE_MASK, TXDFIFO_HIGH_MCS_THRE);
    rtw89_write32_mask(rtwdev, reg, B_AX_TXDFIFO_LOW_MCS_THRE_MASK, TXDFIFO_LOW_MCS_THRE);

    return 0;
}

static int trxptcl_init_ax(struct rtw89_dev *rtwdev, u8 mac_idx)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    const struct rtw89_rrsr_cfgs *rrsr = chip->rrsr_cfgs;
    u32 reg, val, sifs;
    int ret;

    ret = rtw89_mac_check_mac_en(rtwdev, mac_idx, RTW89_CMAC_SEL);
    if (ret)
        return ret;

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_TRXPTCL_RESP_0, mac_idx);
    val = rtw89_read32(rtwdev, reg);
    val &= ~B_AX_WMAC_SPEC_SIFS_CCK_MASK;
    val |= FIELD_PREP(B_AX_WMAC_SPEC_SIFS_CCK_MASK, WMAC_SPEC_SIFS_CCK);

    switch (rtwdev->chip->chip_id) {
    case RTL8852A:
        sifs = WMAC_SPEC_SIFS_OFDM_52A;
        break;
    case RTL8851B:
    case RTL8852B:
    case RTL8852BT:
        sifs = WMAC_SPEC_SIFS_OFDM_52B;
        break;
    default:
        sifs = WMAC_SPEC_SIFS_OFDM_52C;
        break;
    }
    val &= ~B_AX_WMAC_SPEC_SIFS_OFDM_MASK;
    val |= FIELD_PREP(B_AX_WMAC_SPEC_SIFS_OFDM_MASK, sifs);
    rtw89_write32(rtwdev, reg, val);

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_RXTRIG_TEST_USER_2, mac_idx);
    rtw89_write32_set(rtwdev, reg, B_AX_RXTRIG_FCSCHK_EN);

    reg = rtw89_mac_reg_by_idx(rtwdev, rrsr->ref_rate.addr, mac_idx);
    rtw89_write32_mask(rtwdev, reg, rrsr->ref_rate.mask, rrsr->ref_rate.data);
    reg = rtw89_mac_reg_by_idx(rtwdev, rrsr->rsc.addr, mac_idx);
    rtw89_write32_mask(rtwdev, reg, rrsr->rsc.mask, rrsr->rsc.data);

    return 0;
}

static void rst_bacam(struct rtw89_dev *rtwdev)
{
    u32 val32;
    int ret;

    rtw89_write32_mask(rtwdev, R_AX_RESPBA_CAM_CTRL, B_AX_BACAM_RST_MASK,
               S_AX_BACAM_RST_ALL);

    ret = read_poll_timeout_atomic(rtw89_read32_mask, val32, val32 == 0,
                       1, 1000, false,
                       rtwdev, R_AX_RESPBA_CAM_CTRL, B_AX_BACAM_RST_MASK);
    if (ret)
        rtw89_warn(rtwdev, "failed to reset BA CAM\n");
}

static int rmac_init_ax(struct rtw89_dev *rtwdev, u8 mac_idx)
{
#define TRXCFG_RMAC_CCA_TO 32
#define TRXCFG_RMAC_DATA_TO 15
#define RX_MAX_LEN_UNIT 512
#define PLD_RLS_MAX_PG 127
#define RX_SPEC_MAX_LEN (11454 + RX_MAX_LEN_UNIT)
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    int ret;
    u32 reg, rx_max_len, rx_qta;
    u16 val;

    ret = rtw89_mac_check_mac_en(rtwdev, mac_idx, RTW89_CMAC_SEL);
    if (ret)
        return ret;

    if (mac_idx == RTW89_MAC_0)
        rst_bacam(rtwdev);

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_RESPBA_CAM_CTRL, mac_idx);
    rtw89_write8_set(rtwdev, reg, B_AX_SSN_SEL);

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_DLK_PROTECT_CTL, mac_idx);
    val = rtw89_read16(rtwdev, reg);
    val = u16_replace_bits(val, TRXCFG_RMAC_DATA_TO,
                   B_AX_RX_DLK_DATA_TIME_MASK);
    val = u16_replace_bits(val, TRXCFG_RMAC_CCA_TO,
                   B_AX_RX_DLK_CCA_TIME_MASK);
    if (chip_id == RTL8852BT)
        val |= B_AX_RX_DLK_RST_EN;
    rtw89_write16(rtwdev, reg, val);

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_RCR, mac_idx);
    rtw89_write8_mask(rtwdev, reg, B_AX_CH_EN_MASK, 0x1);

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_RX_FLTR_OPT, mac_idx);
    if (mac_idx == RTW89_MAC_0)
        rx_qta = rtwdev->mac.dle_info.c0_rx_qta;
    else
        rx_qta = rtwdev->mac.dle_info.c1_rx_qta;
    rx_qta = min_t(u32, rx_qta, PLD_RLS_MAX_PG);
    rx_max_len = rx_qta * rtwdev->mac.dle_info.ple_pg_size;
    rx_max_len = min_t(u32, rx_max_len, RX_SPEC_MAX_LEN);
    rx_max_len /= RX_MAX_LEN_UNIT;
    rtw89_write32_mask(rtwdev, reg, B_AX_RX_MPDU_MAX_LEN_MASK, rx_max_len);

    if (chip_id == RTL8852A && rtwdev->hal.cv == CHIP_CBV) {
        rtw89_write16_mask(rtwdev,
                   rtw89_mac_reg_by_idx(rtwdev, R_AX_DLK_PROTECT_CTL, mac_idx),
                   B_AX_RX_DLK_CCA_TIME_MASK, 0);
        rtw89_write16_set(rtwdev, rtw89_mac_reg_by_idx(rtwdev, R_AX_RCR, mac_idx),
                  BIT(12));
    }

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_PLCP_HDR_FLTR, mac_idx);
    rtw89_write8_clr(rtwdev, reg, B_AX_VHT_SU_SIGB_CRC_CHK);

    return ret;
}

static int cmac_com_init_ax(struct rtw89_dev *rtwdev, u8 mac_idx)
{
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    u32 val, reg;
    int ret;

    ret = rtw89_mac_check_mac_en(rtwdev, mac_idx, RTW89_CMAC_SEL);
    if (ret)
        return ret;

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_TX_SUB_CARRIER_VALUE, mac_idx);
    val = rtw89_read32(rtwdev, reg);
    val = u32_replace_bits(val, 0, B_AX_TXSC_20M_MASK);
    val = u32_replace_bits(val, 0, B_AX_TXSC_40M_MASK);
    val = u32_replace_bits(val, 0, B_AX_TXSC_80M_MASK);
    rtw89_write32(rtwdev, reg, val);

    if (chip_id == RTL8852A || rtw89_is_rtl885xb(rtwdev)) {
        reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_PTCL_RRSR1, mac_idx);
        rtw89_write32_mask(rtwdev, reg, B_AX_RRSR_RATE_EN_MASK, RRSR_OFDM_CCK_EN);
    }

    return 0;
}

bool rtw89_mac_is_qta_dbcc(struct rtw89_dev *rtwdev, enum rtw89_qta_mode mode)
{
    const struct rtw89_dle_mem *cfg;

    cfg = get_dle_mem_cfg(rtwdev, mode);
    if (!cfg) {
        rtw89_err(rtwdev, "[ERR]get_dle_mem_cfg\n");
        return false;
    }

    return (cfg->ple_min_qt->cma1_dma && cfg->ple_max_qt->cma1_dma);
}

static int ptcl_init_ax(struct rtw89_dev *rtwdev, u8 mac_idx)
{
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    u32 val, reg;
    int ret;

    ret = rtw89_mac_check_mac_en(rtwdev, mac_idx, RTW89_CMAC_SEL);
    if (ret)
        return ret;

    if (rtwdev->hci.type == RTW89_HCI_TYPE_PCIE) {
        reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_SIFS_SETTING, mac_idx);
        val = rtw89_read32(rtwdev, reg);
        val = u32_replace_bits(val, S_AX_CTS2S_TH_1K,
                       B_AX_HW_CTS2SELF_PKT_LEN_TH_MASK);
        val = u32_replace_bits(val, S_AX_CTS2S_TH_SEC_256B,
                       B_AX_HW_CTS2SELF_PKT_LEN_TH_TWW_MASK);
        val |= B_AX_HW_CTS2SELF_EN;
        rtw89_write32(rtwdev, reg, val);

        reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_PTCL_FSM_MON, mac_idx);
        val = rtw89_read32(rtwdev, reg);
        val = u32_replace_bits(val, S_AX_PTCL_TO_2MS, B_AX_PTCL_TX_ARB_TO_THR_MASK);
        val &= ~B_AX_PTCL_TX_ARB_TO_MODE;
        rtw89_write32(rtwdev, reg, val);
    }

    if (mac_idx == RTW89_MAC_0) {
        rtw89_write8_set(rtwdev, R_AX_PTCL_COMMON_SETTING_0,
                 B_AX_CMAC_TX_MODE_0 | B_AX_CMAC_TX_MODE_1);
        rtw89_write8_clr(rtwdev, R_AX_PTCL_COMMON_SETTING_0,
                 B_AX_PTCL_TRIGGER_SS_EN_0 |
                 B_AX_PTCL_TRIGGER_SS_EN_1 |
                 B_AX_PTCL_TRIGGER_SS_EN_UL);
        rtw89_write8_mask(rtwdev, R_AX_PTCLRPT_FULL_HDL,
                  B_AX_SPE_RPT_PATH_MASK, FWD_TO_WLCPU);
    } else if (mac_idx == RTW89_MAC_1) {
        rtw89_write8_mask(rtwdev, R_AX_PTCLRPT_FULL_HDL_C1,
                  B_AX_SPE_RPT_PATH_MASK, FWD_TO_WLCPU);
    }

    if (chip_id == RTL8852A || rtw89_is_rtl885xb(rtwdev)) {
        reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_AGG_LEN_VHT_0, mac_idx);
        rtw89_write32_mask(rtwdev, reg,
                   B_AX_AMPDU_MAX_LEN_VHT_MASK, 0x3FF80);
    }

    return 0;
}

static int cmac_dma_init_ax(struct rtw89_dev *rtwdev, u8 mac_idx)
{
    u32 reg;
    int ret;

    if (!rtw89_is_rtl885xb(rtwdev))
        return 0;

    ret = rtw89_mac_check_mac_en(rtwdev, mac_idx, RTW89_CMAC_SEL);
    if (ret)
        return ret;

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_RXDMA_CTRL_0, mac_idx);
    rtw89_write8_clr(rtwdev, reg, RX_FULL_MODE);

    return 0;
}

static int cmac_init_ax(struct rtw89_dev *rtwdev, u8 mac_idx)
{
    int ret;

    ret = scheduler_init_ax(rtwdev, mac_idx);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]CMAC%d SCH init %d\n", mac_idx, ret);
        return ret;
    }

    ret = addr_cam_init_ax(rtwdev, mac_idx);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]CMAC%d ADDR_CAM reset %d\n", mac_idx,
              ret);
        return ret;
    }

    ret = rx_fltr_init_ax(rtwdev, mac_idx);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]CMAC%d RX filter init %d\n", mac_idx,
              ret);
        return ret;
    }

    ret = cca_ctrl_init_ax(rtwdev, mac_idx);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]CMAC%d CCA CTRL init %d\n", mac_idx,
              ret);
        return ret;
    }

    ret = nav_ctrl_init_ax(rtwdev);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]CMAC%d NAV CTRL init %d\n", mac_idx,
              ret);
        return ret;
    }

    ret = spatial_reuse_init_ax(rtwdev, mac_idx);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]CMAC%d Spatial Reuse init %d\n",
              mac_idx, ret);
        return ret;
    }

    ret = tmac_init_ax(rtwdev, mac_idx);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]CMAC%d TMAC init %d\n", mac_idx, ret);
        return ret;
    }

    ret = trxptcl_init_ax(rtwdev, mac_idx);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]CMAC%d TRXPTCL init %d\n", mac_idx, ret);
        return ret;
    }

    ret = rmac_init_ax(rtwdev, mac_idx);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]CMAC%d RMAC init %d\n", mac_idx, ret);
        return ret;
    }

    ret = cmac_com_init_ax(rtwdev, mac_idx);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]CMAC%d Com init %d\n", mac_idx, ret);
        return ret;
    }

    ret = ptcl_init_ax(rtwdev, mac_idx);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]CMAC%d PTCL init %d\n", mac_idx, ret);
        return ret;
    }

    ret = cmac_dma_init_ax(rtwdev, mac_idx);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]CMAC%d DMA init %d\n", mac_idx, ret);
        return ret;
    }

    return ret;
}

static int rtw89_mac_read_phycap(struct rtw89_dev *rtwdev,
                 struct rtw89_mac_c2h_info *c2h_info)
{
    struct rtw89_mac_h2c_info h2c_info = {0};
    u32 ret;

    /* Linux's cnv_efuse_state() around this is a no-op on AX chips. */
    h2c_info.id = RTW89_FWCMD_H2CREG_FUNC_GET_FEATURE;
    h2c_info.content_len = 0;

    ret = rtw89_fw_msg_reg(rtwdev, &h2c_info, c2h_info);
    if (ret)
        goto out;

    if (c2h_info->id != RTW89_FWCMD_C2HREG_FUNC_PHY_CAP)
        ret = -EINVAL;

out:
    return ret;
}

int rtw89_mac_setup_phycap(struct rtw89_dev *rtwdev)
{
    struct rtw89_efuse *efuse = &rtwdev->efuse;
    struct rtw89_hal *hal = &rtwdev->hal;
    const struct rtw89_chip_info *chip = rtwdev->chip;
    struct rtw89_mac_c2h_info c2h_info = {0};
    const struct rtw89_c2hreg_phycap *phycap;
    u8 tx_nss;
    u8 rx_nss;
    u8 tx_ant;
    u8 rx_ant;
    u32 ret;

    ret = rtw89_mac_read_phycap(rtwdev, &c2h_info);
    if (ret)
        return ret;

    phycap = &c2h_info.u.phycap;

    tx_nss = u32_get_bits(phycap->w1, RTW89_C2HREG_PHYCAP_W1_TX_NSS);
    rx_nss = u32_get_bits(phycap->w0, RTW89_C2HREG_PHYCAP_W0_RX_NSS);
    tx_ant = u32_get_bits(phycap->w3, RTW89_C2HREG_PHYCAP_W3_ANT_TX_NUM);
    rx_ant = u32_get_bits(phycap->w3, RTW89_C2HREG_PHYCAP_W3_ANT_RX_NUM);

    hal->tx_nss = tx_nss ? min_t(u8, tx_nss, chip->tx_nss) : chip->tx_nss;
    hal->rx_nss = rx_nss ? min_t(u8, rx_nss, chip->rx_nss) : chip->rx_nss;

    if (tx_ant == 1)
        hal->antenna_tx = RF_B;
    if (rx_ant == 1)
        hal->antenna_rx = RF_B;

    if (tx_nss == 1 && tx_ant == 2 && rx_ant == 2) {
        hal->antenna_tx = RF_B;
        hal->tx_path_diversity = true;
    }

    if (chip->rf_path_num == 1) {
        hal->antenna_tx = RF_A;
        hal->antenna_rx = RF_A;
        if ((efuse->rfe_type % 3) == 2)
            hal->ant_diversity = true;
    }

    rtw89_debug(rtwdev, RTW89_DBG_FW,
            "phycap hal/phy/chip: tx_nss=0x%x/0x%x/0x%x rx_nss=0x%x/0x%x/0x%x\n",
            hal->tx_nss, tx_nss, chip->tx_nss,
            hal->rx_nss, rx_nss, chip->rx_nss);
    rtw89_debug(rtwdev, RTW89_DBG_FW,
            "ant num/bitmap: tx=%d/0x%x rx=%d/0x%x\n",
            tx_ant, hal->antenna_tx, rx_ant, hal->antenna_rx);
    rtw89_debug(rtwdev, RTW89_DBG_FW, "TX path diversity=%d\n", hal->tx_path_diversity);
    rtw89_debug(rtwdev, RTW89_DBG_FW, "Antenna diversity=%d\n", hal->ant_diversity);

    return 0;
}

static int rtw89_hw_sch_tx_en_h2c(struct rtw89_dev *rtwdev, u8 band,
                  u16 tx_en_u16, u16 mask_u16)
{
    u32 ret;
    struct rtw89_mac_c2h_info c2h_info = {0};
    struct rtw89_mac_h2c_info h2c_info = {0};
    struct rtw89_h2creg_sch_tx_en *sch_tx_en = &h2c_info.u.sch_tx_en;

    h2c_info.id = RTW89_FWCMD_H2CREG_FUNC_SCH_TX_EN;
    h2c_info.content_len = sizeof(*sch_tx_en) - RTW89_H2CREG_HDR_LEN;

    u32p_replace_bits(&sch_tx_en->w0, tx_en_u16, RTW89_H2CREG_SCH_TX_EN_W0_EN);
    u32p_replace_bits(&sch_tx_en->w1, mask_u16, RTW89_H2CREG_SCH_TX_EN_W1_MASK);
    u32p_replace_bits(&sch_tx_en->w1, band, RTW89_H2CREG_SCH_TX_EN_W1_BAND);

    ret = rtw89_fw_msg_reg(rtwdev, &h2c_info, &c2h_info);
    if (ret)
        return ret;

    if (c2h_info.id != RTW89_FWCMD_C2HREG_FUNC_TX_PAUSE_RPT)
        return -EINVAL;

    return 0;
}

static int rtw89_set_hw_sch_tx_en(struct rtw89_dev *rtwdev, u8 mac_idx,
                  u16 tx_en, u16 tx_en_mask)
{
    u32 reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_CTN_TXEN, mac_idx);
    u16 val;
    int ret;

    ret = rtw89_mac_check_mac_en(rtwdev, mac_idx, RTW89_CMAC_SEL);
    if (ret)
        return ret;

    if (test_bit(RTW89_FLAG_FW_RDY, rtwdev->flags))
        return rtw89_hw_sch_tx_en_h2c(rtwdev, mac_idx,
                          tx_en, tx_en_mask);

    val = rtw89_read16(rtwdev, reg);
    val = (val & ~tx_en_mask) | (tx_en & tx_en_mask);
    rtw89_write16(rtwdev, reg, val);

    return 0;
}

int rtw89_mac_stop_sch_tx(struct rtw89_dev *rtwdev, u8 mac_idx,
              u32 *tx_en, enum rtw89_sch_tx_sel sel)
{
    int ret;

    *tx_en = rtw89_read16(rtwdev,
                  rtw89_mac_reg_by_idx(rtwdev, R_AX_CTN_TXEN, mac_idx));

    switch (sel) {
    case RTW89_SCH_TX_SEL_ALL:
        ret = rtw89_set_hw_sch_tx_en(rtwdev, mac_idx, 0,
                         B_AX_CTN_TXEN_ALL_MASK);
        if (ret)
            return ret;
        break;
    case RTW89_SCH_TX_SEL_HIQ:
        ret = rtw89_set_hw_sch_tx_en(rtwdev, mac_idx,
                         0, B_AX_CTN_TXEN_HGQ);
        if (ret)
            return ret;
        break;
    case RTW89_SCH_TX_SEL_MG0:
        ret = rtw89_set_hw_sch_tx_en(rtwdev, mac_idx,
                         0, B_AX_CTN_TXEN_MGQ);
        if (ret)
            return ret;
        break;
    case RTW89_SCH_TX_SEL_MACID:
        ret = rtw89_set_hw_sch_tx_en(rtwdev, mac_idx, 0,
                         B_AX_CTN_TXEN_ALL_MASK);
        if (ret)
            return ret;
        break;
    default:
        return 0;
    }

    return 0;
}

int rtw89_mac_resume_sch_tx(struct rtw89_dev *rtwdev, u8 mac_idx, u32 tx_en)
{
    int ret;

    ret = rtw89_set_hw_sch_tx_en(rtwdev, mac_idx, tx_en, B_AX_CTN_TXEN_ALL_MASK);
    if (ret)
        return ret;

    return 0;
}

static void rtw89_wdrls_imr_enable(struct rtw89_dev *rtwdev)
{
    const struct rtw89_imr_info *imr = rtwdev->chip->imr_info;

    rtw89_write32_clr(rtwdev, R_AX_WDRLS_ERR_IMR, B_AX_WDRLS_IMR_EN_CLR);
    rtw89_write32_set(rtwdev, R_AX_WDRLS_ERR_IMR, imr->wdrls_imr_set);
}

static void rtw89_wsec_imr_enable(struct rtw89_dev *rtwdev)
{
    const struct rtw89_imr_info *imr = rtwdev->chip->imr_info;

    rtw89_write32_set(rtwdev, imr->wsec_imr_reg, imr->wsec_imr_set);
}

static void rtw89_mpdu_trx_imr_enable(struct rtw89_dev *rtwdev)
{
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    const struct rtw89_imr_info *imr = rtwdev->chip->imr_info;

    rtw89_write32_clr(rtwdev, R_AX_MPDU_TX_ERR_IMR,
              B_AX_TX_GET_ERRPKTID_INT_EN |
              B_AX_TX_NXT_ERRPKTID_INT_EN |
              B_AX_TX_MPDU_SIZE_ZERO_INT_EN |
              B_AX_TX_OFFSET_ERR_INT_EN |
              B_AX_TX_HDR3_SIZE_ERR_INT_EN);
    if (chip_id == RTL8852C)
        rtw89_write32_clr(rtwdev, R_AX_MPDU_TX_ERR_IMR,
                  B_AX_TX_ETH_TYPE_ERR_EN |
                  B_AX_TX_LLC_PRE_ERR_EN |
                  B_AX_TX_NW_TYPE_ERR_EN |
                  B_AX_TX_KSRCH_ERR_EN);
    rtw89_write32_set(rtwdev, R_AX_MPDU_TX_ERR_IMR,
              imr->mpdu_tx_imr_set);

    rtw89_write32_clr(rtwdev, R_AX_MPDU_RX_ERR_IMR,
              B_AX_GETPKTID_ERR_INT_EN |
              B_AX_MHDRLEN_ERR_INT_EN |
              B_AX_RPT_ERR_INT_EN);
    rtw89_write32_set(rtwdev, R_AX_MPDU_RX_ERR_IMR,
              imr->mpdu_rx_imr_set);
}

static void rtw89_sta_sch_imr_enable(struct rtw89_dev *rtwdev)
{
    const struct rtw89_imr_info *imr = rtwdev->chip->imr_info;

    rtw89_write32_clr(rtwdev, R_AX_STA_SCHEDULER_ERR_IMR,
              B_AX_SEARCH_HANG_TIMEOUT_INT_EN |
              B_AX_RPT_HANG_TIMEOUT_INT_EN |
              B_AX_PLE_B_PKTID_ERR_INT_EN);
    rtw89_write32_set(rtwdev, R_AX_STA_SCHEDULER_ERR_IMR,
              imr->sta_sch_imr_set);
}

static void rtw89_txpktctl_imr_enable(struct rtw89_dev *rtwdev)
{
    const struct rtw89_imr_info *imr = rtwdev->chip->imr_info;

    rtw89_write32_clr(rtwdev, imr->txpktctl_imr_b0_reg,
              imr->txpktctl_imr_b0_clr);
    rtw89_write32_set(rtwdev, imr->txpktctl_imr_b0_reg,
              imr->txpktctl_imr_b0_set);
    rtw89_write32_clr(rtwdev, imr->txpktctl_imr_b1_reg,
              imr->txpktctl_imr_b1_clr);
    rtw89_write32_set(rtwdev, imr->txpktctl_imr_b1_reg,
              imr->txpktctl_imr_b1_set);
}

static void rtw89_wde_imr_enable(struct rtw89_dev *rtwdev)
{
    const struct rtw89_imr_info *imr = rtwdev->chip->imr_info;

    rtw89_write32_clr(rtwdev, R_AX_WDE_ERR_IMR, imr->wde_imr_clr);
    rtw89_write32_set(rtwdev, R_AX_WDE_ERR_IMR, imr->wde_imr_set);
}

static void rtw89_ple_imr_enable(struct rtw89_dev *rtwdev)
{
    const struct rtw89_imr_info *imr = rtwdev->chip->imr_info;

    rtw89_write32_clr(rtwdev, R_AX_PLE_ERR_IMR, imr->ple_imr_clr);
    rtw89_write32_set(rtwdev, R_AX_PLE_ERR_IMR, imr->ple_imr_set);
}

static void rtw89_pktin_imr_enable(struct rtw89_dev *rtwdev)
{
    rtw89_write32_set(rtwdev, R_AX_PKTIN_ERR_IMR,
              B_AX_PKTIN_GETPKTID_ERR_INT_EN);
}

static void rtw89_dispatcher_imr_enable(struct rtw89_dev *rtwdev)
{
    const struct rtw89_imr_info *imr = rtwdev->chip->imr_info;

    rtw89_write32_clr(rtwdev, R_AX_HOST_DISPATCHER_ERR_IMR,
              imr->host_disp_imr_clr);
    rtw89_write32_set(rtwdev, R_AX_HOST_DISPATCHER_ERR_IMR,
              imr->host_disp_imr_set);
    rtw89_write32_clr(rtwdev, R_AX_CPU_DISPATCHER_ERR_IMR,
              imr->cpu_disp_imr_clr);
    rtw89_write32_set(rtwdev, R_AX_CPU_DISPATCHER_ERR_IMR,
              imr->cpu_disp_imr_set);
    rtw89_write32_clr(rtwdev, R_AX_OTHER_DISPATCHER_ERR_IMR,
              imr->other_disp_imr_clr);
    rtw89_write32_set(rtwdev, R_AX_OTHER_DISPATCHER_ERR_IMR,
              imr->other_disp_imr_set);
}

static void rtw89_cpuio_imr_enable(struct rtw89_dev *rtwdev)
{
    rtw89_write32_clr(rtwdev, R_AX_CPUIO_ERR_IMR, B_AX_CPUIO_IMR_CLR);
    rtw89_write32_set(rtwdev, R_AX_CPUIO_ERR_IMR, B_AX_CPUIO_IMR_SET);
}

static void rtw89_bbrpt_imr_enable(struct rtw89_dev *rtwdev)
{
    const struct rtw89_imr_info *imr = rtwdev->chip->imr_info;

    rtw89_write32_set(rtwdev, imr->bbrpt_com_err_imr_reg,
              B_AX_BBRPT_COM_NULL_PLPKTID_ERR_INT_EN);
    rtw89_write32_clr(rtwdev, imr->bbrpt_chinfo_err_imr_reg,
              B_AX_BBRPT_CHINFO_IMR_CLR);
    rtw89_write32_set(rtwdev, imr->bbrpt_chinfo_err_imr_reg,
              imr->bbrpt_err_imr_set);
    rtw89_write32_set(rtwdev, imr->bbrpt_dfs_err_imr_reg,
              B_AX_BBRPT_DFS_TO_ERR_INT_EN);
    rtw89_write32_set(rtwdev, R_AX_LA_ERRFLAG, B_AX_LA_IMR_DATA_LOSS_ERR);
}

static void rtw89_scheduler_imr_enable(struct rtw89_dev *rtwdev, u8 mac_idx)
{
    u32 reg;

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_SCHEDULE_ERR_IMR, mac_idx);
    rtw89_write32_clr(rtwdev, reg, B_AX_SORT_NON_IDLE_ERR_INT_EN |
                       B_AX_FSM_TIMEOUT_ERR_INT_EN);
    rtw89_write32_set(rtwdev, reg, B_AX_FSM_TIMEOUT_ERR_INT_EN);
}

static void rtw89_ptcl_imr_enable(struct rtw89_dev *rtwdev, u8 mac_idx)
{
    const struct rtw89_imr_info *imr = rtwdev->chip->imr_info;
    u32 reg;

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_PTCL_IMR0, mac_idx);
    rtw89_write32_clr(rtwdev, reg, imr->ptcl_imr_clr);
    rtw89_write32_set(rtwdev, reg, imr->ptcl_imr_set);
}

static void rtw89_cdma_imr_enable(struct rtw89_dev *rtwdev, u8 mac_idx)
{
    const struct rtw89_imr_info *imr = rtwdev->chip->imr_info;
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    u32 reg;

    reg = rtw89_mac_reg_by_idx(rtwdev, imr->cdma_imr_0_reg, mac_idx);
    rtw89_write32_clr(rtwdev, reg, imr->cdma_imr_0_clr);
    rtw89_write32_set(rtwdev, reg, imr->cdma_imr_0_set);

    if (chip_id == RTL8852C) {
        reg = rtw89_mac_reg_by_idx(rtwdev, imr->cdma_imr_1_reg, mac_idx);
        rtw89_write32_clr(rtwdev, reg, imr->cdma_imr_1_clr);
        rtw89_write32_set(rtwdev, reg, imr->cdma_imr_1_set);
    }
}

static void rtw89_phy_intf_imr_enable(struct rtw89_dev *rtwdev, u8 mac_idx)
{
    const struct rtw89_imr_info *imr = rtwdev->chip->imr_info;
    u32 reg;

    reg = rtw89_mac_reg_by_idx(rtwdev, imr->phy_intf_imr_reg, mac_idx);
    rtw89_write32_clr(rtwdev, reg, imr->phy_intf_imr_clr);
    rtw89_write32_set(rtwdev, reg, imr->phy_intf_imr_set);
}

static void rtw89_rmac_imr_enable(struct rtw89_dev *rtwdev, u8 mac_idx)
{
    const struct rtw89_imr_info *imr = rtwdev->chip->imr_info;
    u32 reg;

    reg = rtw89_mac_reg_by_idx(rtwdev, imr->rmac_imr_reg, mac_idx);
    rtw89_write32_clr(rtwdev, reg, imr->rmac_imr_clr);
    rtw89_write32_set(rtwdev, reg, imr->rmac_imr_set);
}

static void rtw89_tmac_imr_enable(struct rtw89_dev *rtwdev, u8 mac_idx)
{
    const struct rtw89_imr_info *imr = rtwdev->chip->imr_info;
    u32 reg;

    reg = rtw89_mac_reg_by_idx(rtwdev, imr->tmac_imr_reg, mac_idx);
    rtw89_write32_clr(rtwdev, reg, imr->tmac_imr_clr);
    rtw89_write32_set(rtwdev, reg, imr->tmac_imr_set);
}

static int enable_imr_ax(struct rtw89_dev *rtwdev, u8 mac_idx,
             enum rtw89_mac_hwmod_sel sel)
{
    int ret;

    ret = rtw89_mac_check_mac_en(rtwdev, mac_idx, sel);
    if (ret) {
        rtw89_err(rtwdev, "MAC%d mac_idx%d is not ready\n",
              sel, mac_idx);
        return ret;
    }

    if (sel == RTW89_DMAC_SEL) {
        rtw89_wdrls_imr_enable(rtwdev);
        rtw89_wsec_imr_enable(rtwdev);
        rtw89_mpdu_trx_imr_enable(rtwdev);
        rtw89_sta_sch_imr_enable(rtwdev);
        rtw89_txpktctl_imr_enable(rtwdev);
        rtw89_wde_imr_enable(rtwdev);
        rtw89_ple_imr_enable(rtwdev);
        rtw89_pktin_imr_enable(rtwdev);
        rtw89_dispatcher_imr_enable(rtwdev);
        rtw89_cpuio_imr_enable(rtwdev);
        rtw89_bbrpt_imr_enable(rtwdev);
    } else if (sel == RTW89_CMAC_SEL) {
        rtw89_scheduler_imr_enable(rtwdev, mac_idx);
        rtw89_ptcl_imr_enable(rtwdev, mac_idx);
        rtw89_cdma_imr_enable(rtwdev, mac_idx);
        rtw89_phy_intf_imr_enable(rtwdev, mac_idx);
        rtw89_rmac_imr_enable(rtwdev, mac_idx);
        rtw89_tmac_imr_enable(rtwdev, mac_idx);
    } else {
        return -EINVAL;
    }

    return 0;
}

static void err_imr_ctrl_ax(struct rtw89_dev *rtwdev, bool en)
{
    rtw89_write32(rtwdev, R_AX_DMAC_ERR_IMR,
              en ? DMAC_ERR_IMR_EN : DMAC_ERR_IMR_DIS);
    rtw89_write32(rtwdev, R_AX_CMAC_ERR_IMR,
              en ? CMAC0_ERR_IMR_EN : CMAC0_ERR_IMR_DIS);
    if (!rtw89_is_rtl885xb(rtwdev) && rtwdev->mac.dle_info.c1_rx_qta)
        rtw89_write32(rtwdev, R_AX_CMAC_ERR_IMR_C1,
                  en ? CMAC1_ERR_IMR_EN : CMAC1_ERR_IMR_DIS);
}

static int set_host_rpr_ax(struct rtw89_dev *rtwdev)
{
    if (rtwdev->hci.type == RTW89_HCI_TYPE_PCIE) {
        rtw89_write32_mask(rtwdev, R_AX_WDRLS_CFG,
                   B_AX_WDRLS_MODE_MASK, RTW89_RPR_MODE_POH);
        rtw89_write32_set(rtwdev, R_AX_RLSRPT0_CFG0,
                  B_AX_RLSRPT0_FLTR_MAP_MASK);
    } else {
        rtw89_write32_mask(rtwdev, R_AX_WDRLS_CFG,
                   B_AX_WDRLS_MODE_MASK, RTW89_RPR_MODE_STF);
        rtw89_write32_clr(rtwdev, R_AX_RLSRPT0_CFG0,
                  B_AX_RLSRPT0_FLTR_MAP_MASK);
    }

    rtw89_write32_mask(rtwdev, R_AX_RLSRPT0_CFG1, B_AX_RLSRPT0_AGGNUM_MASK, 30);
    rtw89_write32_mask(rtwdev, R_AX_RLSRPT0_CFG1, B_AX_RLSRPT0_TO_MASK, 255);

    return 0;
}

static int trx_init_ax(struct rtw89_dev *rtwdev)
{
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    enum rtw89_qta_mode qta_mode = rtwdev->mac.qta_mode;
    int ret;

    ret = dmac_init_ax(rtwdev, 0);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]DMAC init %d\n", ret);
        return ret;
    }

    ret = cmac_init_ax(rtwdev, 0);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]CMAC%d init %d\n", 0, ret);
        return ret;
    }

    /* Linux enables the second band here for a DBCC quota mode, which
     * the 8852B is never put in. */
    (void)qta_mode;

    ret = enable_imr_ax(rtwdev, RTW89_MAC_0, RTW89_DMAC_SEL);
    if (ret) {
        rtw89_err(rtwdev, "[ERR] enable DMAC IMR %d\n", ret);
        return ret;
    }

    ret = enable_imr_ax(rtwdev, RTW89_MAC_0, RTW89_CMAC_SEL);
    if (ret) {
        rtw89_err(rtwdev, "[ERR] to enable CMAC0 IMR %d\n", ret);
        return ret;
    }

    err_imr_ctrl_ax(rtwdev, true);

    ret = set_host_rpr_ax(rtwdev);
    if (ret) {
        rtw89_err(rtwdev, "[ERR] set host rpr %d\n", ret);
        return ret;
    }

    if (chip_id == RTL8852C)
        rtw89_write32_clr(rtwdev, R_AX_RSP_CHK_SIG,
                  B_AX_RSP_STATIC_RTS_CHK_SERV_BW_EN);

    return 0;
}

static int rtw89_mac_feat_init(struct rtw89_dev *rtwdev)
{
#define BACAM_1024BMP_OCC_ENTRY 4
#define BACAM_MAX_RU_SUPPORT_B0_STA 1
#define BACAM_MAX_RU_SUPPORT_B1_STA 1
    const struct rtw89_chip_info *chip = rtwdev->chip;

    /* Only chips with the V1 BA CAM have anything to do here; the 8852B's
     * is V0. */
    if (chip->bacam_ver != RTW89_BACAM_V1)
        return 0;

    return 0;
}

static void rtw89_disable_fw_watchdog(struct rtw89_dev *rtwdev)
{
    u32 val32;

    if (rtw89_is_rtl885xb(rtwdev)) {
        rtw89_write32_clr(rtwdev, R_AX_PLATFORM_ENABLE, B_AX_APB_WRAP_EN);
        rtw89_write32_set(rtwdev, R_AX_PLATFORM_ENABLE, B_AX_APB_WRAP_EN);
        return;
    }

    rtw89_mac_mem_write(rtwdev, R_AX_WDT_CTRL,
                WDT_CTRL_ALL_DIS, RTW89_MAC_MEM_CPU_LOCAL);

    val32 = rtw89_mac_mem_read(rtwdev, R_AX_WDT_STATUS, RTW89_MAC_MEM_CPU_LOCAL);
    val32 |= B_AX_FS_WDT_INT;
    val32 &= ~B_AX_FS_WDT_INT_MSK;
    rtw89_mac_mem_write(rtwdev, R_AX_WDT_STATUS, val32, RTW89_MAC_MEM_CPU_LOCAL);
}

static void rtw89_mac_disable_cpu_ax(struct rtw89_dev *rtwdev)
{
    clear_bit(RTW89_FLAG_FW_RDY, rtwdev->flags);

    rtw89_write32_clr(rtwdev, R_AX_PLATFORM_ENABLE, B_AX_WCPU_EN);
    rtw89_write32_clr(rtwdev, R_AX_WCPU_FW_CTRL, B_AX_WCPU_FWDL_EN |
              B_AX_H2C_PATH_RDY | B_AX_FWDL_PATH_RDY);
    rtw89_write32_clr(rtwdev, R_AX_SYS_CLK_CTRL, B_AX_CPU_CLK_EN);

    rtw89_disable_fw_watchdog(rtwdev);

    rtw89_write32_clr(rtwdev, R_AX_PLATFORM_ENABLE, B_AX_PLATFORM_EN);
    rtw89_write32_set(rtwdev, R_AX_PLATFORM_ENABLE, B_AX_PLATFORM_EN);
}

static int rtw89_mac_enable_cpu_ax(struct rtw89_dev *rtwdev, u8 boot_reason,
                   bool dlfw, bool include_bb)
{
    u32 val;
    int ret;

    if (rtw89_read32(rtwdev, R_AX_PLATFORM_ENABLE) & B_AX_WCPU_EN)
        return -EFAULT;

    rtw89_write32(rtwdev, R_AX_UDM1, 0);
    rtw89_write32(rtwdev, R_AX_UDM2, 0);
    rtw89_write32(rtwdev, R_AX_HALT_H2C_CTRL, 0);
    rtw89_write32(rtwdev, R_AX_HALT_C2H_CTRL, 0);
    rtw89_write32(rtwdev, R_AX_HALT_H2C, 0);
    rtw89_write32(rtwdev, R_AX_HALT_C2H, 0);

    rtw89_write32_set(rtwdev, R_AX_SYS_CLK_CTRL, B_AX_CPU_CLK_EN);

    val = rtw89_read32(rtwdev, R_AX_WCPU_FW_CTRL);
    val &= ~(B_AX_WCPU_FWDL_EN | B_AX_H2C_PATH_RDY | B_AX_FWDL_PATH_RDY);
    val = u32_replace_bits(val, RTW89_FWDL_INITIAL_STATE,
                   B_AX_WCPU_FWDL_STS_MASK);

    if (dlfw)
        val |= B_AX_WCPU_FWDL_EN;

    rtw89_write32(rtwdev, R_AX_WCPU_FW_CTRL, val);

    if (rtw89_is_rtl885xb(rtwdev))
        rtw89_write32_mask(rtwdev, R_AX_SEC_CTRL,
                   B_AX_SEC_IDMEM_SIZE_CONFIG_MASK, 0x2);

    rtw89_write16_mask(rtwdev, R_AX_BOOT_REASON, B_AX_BOOT_REASON_MASK,
               boot_reason);
    rtw89_write32_set(rtwdev, R_AX_PLATFORM_ENABLE, B_AX_WCPU_EN);

    if (!dlfw) {
        mdelay(5);

        ret = rtw89_fw_check_rdy(rtwdev, RTW89_FWDL_CHECK_FREERTOS_DONE);
        if (ret)
            return ret;
    }

    return 0;
}

static void rtw89_mac_hci_func_en_ax(struct rtw89_dev *rtwdev)
{
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    u32 val;

    if (chip_id == RTL8852C)
        val = B_AX_MAC_FUNC_EN | B_AX_DMAC_FUNC_EN | B_AX_DISPATCHER_EN |
              B_AX_PKT_BUF_EN | B_AX_H_AXIDMA_EN;
    else
        val = B_AX_MAC_FUNC_EN | B_AX_DMAC_FUNC_EN | B_AX_DISPATCHER_EN |
              B_AX_PKT_BUF_EN;
    rtw89_write32(rtwdev, R_AX_DMAC_FUNC_EN, val);
}

static void rtw89_mac_dmac_func_pre_en_ax(struct rtw89_dev *rtwdev)
{
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    u32 val;

    if (chip_id == RTL8851B || chip_id == RTL8852BT)
        val = B_AX_DISPATCHER_CLK_EN | B_AX_AXIDMA_CLK_EN;
    else
        val = B_AX_DISPATCHER_CLK_EN;
    rtw89_write32(rtwdev, R_AX_DMAC_CLK_EN, val);

    if (chip_id != RTL8852C)
        return;

    val = rtw89_read32(rtwdev, R_AX_HAXI_INIT_CFG1);
    val &= ~(B_AX_DMA_MODE_MASK | B_AX_STOP_AXI_MST);
    val |= FIELD_PREP(B_AX_DMA_MODE_MASK, DMA_MOD_PCIE_1B) |
           B_AX_TXHCI_EN_V1 | B_AX_RXHCI_EN_V1;
    rtw89_write32(rtwdev, R_AX_HAXI_INIT_CFG1, val);

    rtw89_write32_clr(rtwdev, R_AX_HAXI_DMA_STOP1,
              B_AX_STOP_ACH0 | B_AX_STOP_ACH1 | B_AX_STOP_ACH3 |
              B_AX_STOP_ACH4 | B_AX_STOP_ACH5 | B_AX_STOP_ACH6 |
              B_AX_STOP_ACH7 | B_AX_STOP_CH8 | B_AX_STOP_CH9 |
              B_AX_STOP_CH12 | B_AX_STOP_ACH2);
    rtw89_write32_clr(rtwdev, R_AX_HAXI_DMA_STOP2, B_AX_STOP_CH10 | B_AX_STOP_CH11);
    rtw89_write32_set(rtwdev, R_AX_PLATFORM_ENABLE, B_AX_AXIDMA_EN);
}

static int rtw89_mac_dmac_pre_init(struct rtw89_dev *rtwdev)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    int ret;

    mac->hci_func_en(rtwdev);
    mac->dmac_func_pre_en(rtwdev);

    ret = rtw89_mac_dle_init(rtwdev, RTW89_QTA_DLFW, rtwdev->mac.qta_mode);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]DLE pre init %d\n", ret);
        return ret;
    }

    ret = rtw89_mac_hfc_init(rtwdev, true, false, true);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]HCI FC pre init %d\n", ret);
        return ret;
    }

    return ret;
}

int rtw89_mac_partial_init(struct rtw89_dev *rtwdev, bool include_bb)
{
    int ret;

    ret = rtw89_mac_power_switch(rtwdev, true);
    if (ret) {
        rtw89_mac_power_switch(rtwdev, false);
        ret = rtw89_mac_power_switch(rtwdev, true);
        if (ret)
            return ret;
    }

    rtw89_mac_ctrl_hci_dma_trx(rtwdev, true);

    /* No BB pre-init: the 8852B has none (include_bb is for chips with
     * a baseband processor of their own). */
    (void)include_bb;

    ret = rtw89_mac_dmac_pre_init(rtwdev);
    if (ret)
        return ret;

    ret = rtw89_pci_ops_mac_pre_init_ax(rtwdev);
    if (ret)
        return ret;

    ret = rtw89_fw_download(rtwdev, RTW89_FW_NORMAL, include_bb);
    if (ret)
        return ret;

    return 0;
}

int rtw89_mac_init(struct rtw89_dev *rtwdev)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_chip_info *chip = rtwdev->chip;
    bool include_bb = !!chip->bbmcu_nr;
    int ret;

    ret = rtw89_mac_partial_init(rtwdev, include_bb);
    if (ret)
        goto fail;

    ret = rtw89_chip_enable_bb_rf(rtwdev);
    if (ret)
        goto fail;

    ret = mac->sys_init(rtwdev);
    if (ret)
        goto fail;

    ret = mac->trx_init(rtwdev);
    if (ret)
        goto fail;

    ret = rtw89_mac_feat_init(rtwdev);
    if (ret)
        goto fail;

    ret = rtw89_pci_ops_mac_post_init_ax(rtwdev);
    if (ret)
        goto fail;

    /* No early H2Cs: they are what debugfs queues before power-on. */
    rtw89_fw_h2c_set_ofld_cfg(rtwdev);

    return ret;
fail:
    rtw89_mac_power_switch(rtwdev, false);

    return ret;
}

static void rtw89_mac_dmac_tbl_init(struct rtw89_dev *rtwdev, u8 macid)
{
    u8 i;

    if (rtwdev->chip->chip_gen != RTW89_CHIP_AX)
        return;

    for (i = 0; i < 4; i++) {
        rtw89_write32(rtwdev, R_AX_FILTER_MODEL_ADDR,
                  DMAC_TBL_BASE_ADDR + (macid << 4) + (i << 2));
        rtw89_write32(rtwdev, R_AX_INDIR_ACCESS_ENTRY, 0);
    }
}

static void rtw89_mac_cmac_tbl_init(struct rtw89_dev *rtwdev, u8 macid)
{
    if (rtwdev->chip->chip_gen != RTW89_CHIP_AX)
        return;

    rtw89_write32(rtwdev, R_AX_FILTER_MODEL_ADDR,
              CMAC_TBL_BASE_ADDR + macid * CCTL_INFO_SIZE);
    rtw89_write32(rtwdev, R_AX_INDIR_ACCESS_ENTRY, 0x4);
    rtw89_write32(rtwdev, R_AX_INDIR_ACCESS_ENTRY + 4, 0x400A0004);
    rtw89_write32(rtwdev, R_AX_INDIR_ACCESS_ENTRY + 8, 0);
    rtw89_write32(rtwdev, R_AX_INDIR_ACCESS_ENTRY + 12, 0);
    rtw89_write32(rtwdev, R_AX_INDIR_ACCESS_ENTRY + 16, 0);
    rtw89_write32(rtwdev, R_AX_INDIR_ACCESS_ENTRY + 20, 0xE43000B);
    rtw89_write32(rtwdev, R_AX_INDIR_ACCESS_ENTRY + 24, 0);
    rtw89_write32(rtwdev, R_AX_INDIR_ACCESS_ENTRY + 28, 0xB8109);
}

int rtw89_mac_set_macid_pause(struct rtw89_dev *rtwdev, u8 macid, bool pause)
{
    u8 sh =  FIELD_GET(GENMASK(4, 0), macid);
    u8 grp = macid >> 5;
    int ret;

    /* If this is called by change_interface() in the case of P2P, it could
     * be power-off, so ignore this operation.
     */
    if (test_bit(RTW89_FLAG_CHANGING_INTERFACE, rtwdev->flags) &&
        !test_bit(RTW89_FLAG_POWERON, rtwdev->flags))
        return 0;

    ret = rtw89_mac_check_mac_en(rtwdev, RTW89_MAC_0, RTW89_CMAC_SEL);
    if (ret)
        return ret;

    rtw89_fw_h2c_macid_pause(rtwdev, sh, grp, pause);

    return 0;
}

static void rtw89_mac_port_cfg_func_sw(struct rtw89_dev *rtwdev,
                       struct rtw89_vif *rtwvif)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;
    const struct rtw89_chip_info *chip = rtwdev->chip;
    bool need_backup = false;
    u32 backup_val = 0;

    if (!rtw89_read32_port_mask(rtwdev, rtwvif, p->port_cfg, B_AX_PORT_FUNC_EN))
        return;

    if (chip->chip_id == RTL8852A && rtwvif->port != RTW89_PORT_0) {
        need_backup = true;
        backup_val = rtw89_read32_port(rtwdev, rtwvif, p->tbtt_prohib);
    }


    if (chip->chip_id == RTL8852A) {
        rtw89_write32_port_clr(rtwdev, rtwvif, p->tbtt_prohib, B_AX_TBTT_SETUP_MASK);
        rtw89_write32_port_mask(rtwdev, rtwvif, p->tbtt_prohib, B_AX_TBTT_HOLD_MASK, 1);
        rtw89_write16_port_clr(rtwdev, rtwvif, p->tbtt_early, B_AX_TBTTERLY_MASK);
        rtw89_write16_port_clr(rtwdev, rtwvif, p->bcn_early, B_AX_BCNERLY_MASK);
    }

    msleep(rtwvif->beacon_int + 1);
    rtw89_write32_port_clr(rtwdev, rtwvif, p->port_cfg, B_AX_PORT_FUNC_EN |
                                B_AX_BRK_SETUP);
    rtw89_write32_port_set(rtwdev, rtwvif, p->port_cfg, B_AX_TSFTR_RST);
    rtw89_write32_port(rtwdev, rtwvif, p->bcn_cnt_tmr, 0);

    if (need_backup)
        rtw89_write32_port(rtwdev, rtwvif, p->tbtt_prohib, backup_val);
}

static void rtw89_mac_port_cfg_tx_rpt(struct rtw89_dev *rtwdev,
                      struct rtw89_vif *rtwvif, bool en)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;

    if (en)
        rtw89_write32_port_set(rtwdev, rtwvif, p->port_cfg, B_AX_TXBCN_RPT_EN);
    else
        rtw89_write32_port_clr(rtwdev, rtwvif, p->port_cfg, B_AX_TXBCN_RPT_EN);
}

static void rtw89_mac_port_cfg_rx_rpt(struct rtw89_dev *rtwdev,
                      struct rtw89_vif *rtwvif, bool en)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;

    if (en)
        rtw89_write32_port_set(rtwdev, rtwvif, p->port_cfg, B_AX_RXBCN_RPT_EN);
    else
        rtw89_write32_port_clr(rtwdev, rtwvif, p->port_cfg, B_AX_RXBCN_RPT_EN);
}

static void rtw89_mac_port_cfg_net_type(struct rtw89_dev *rtwdev,
                    struct rtw89_vif *rtwvif)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;

    rtw89_write32_port_mask(rtwdev, rtwvif, p->port_cfg, B_AX_NET_TYPE_MASK,
                rtwvif->net_type);
}

static void rtw89_mac_port_cfg_bcn_prct(struct rtw89_dev *rtwdev,
                    struct rtw89_vif *rtwvif)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;
    bool en = rtwvif->net_type != RTW89_NET_TYPE_NO_LINK;
    u32 bits = B_AX_TBTT_PROHIB_EN | B_AX_BRK_SETUP;

    if (en)
        rtw89_write32_port_set(rtwdev, rtwvif, p->port_cfg, bits);
    else
        rtw89_write32_port_clr(rtwdev, rtwvif, p->port_cfg, bits);
}

static void rtw89_mac_port_cfg_rx_sw(struct rtw89_dev *rtwdev,
                     struct rtw89_vif *rtwvif)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;
    bool en = rtwvif->net_type == RTW89_NET_TYPE_INFRA ||
          rtwvif->net_type == RTW89_NET_TYPE_AD_HOC;
    u32 bit = B_AX_RX_BSSID_FIT_EN;

    if (en)
        rtw89_write32_port_set(rtwdev, rtwvif, p->port_cfg, bit);
    else
        rtw89_write32_port_clr(rtwdev, rtwvif, p->port_cfg, bit);
}

void rtw89_mac_port_cfg_rx_sync(struct rtw89_dev *rtwdev,
                struct rtw89_vif *rtwvif, bool en)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;

    if (en)
        rtw89_write32_port_set(rtwdev, rtwvif, p->port_cfg, B_AX_TSF_UDT_EN);
    else
        rtw89_write32_port_clr(rtwdev, rtwvif, p->port_cfg, B_AX_TSF_UDT_EN);
}

static void rtw89_mac_port_cfg_rx_sync_by_nettype(struct rtw89_dev *rtwdev,
                          struct rtw89_vif *rtwvif)
{
    bool en = rtwvif->net_type == RTW89_NET_TYPE_INFRA ||
          rtwvif->net_type == RTW89_NET_TYPE_AD_HOC;

    rtw89_mac_port_cfg_rx_sync(rtwdev, rtwvif, en);
}

static void rtw89_mac_port_cfg_tx_sw(struct rtw89_dev *rtwdev,
                     struct rtw89_vif *rtwvif, bool en)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;

    if (en)
        rtw89_write32_port_set(rtwdev, rtwvif, p->port_cfg, B_AX_BCNTX_EN);
    else
        rtw89_write32_port_clr(rtwdev, rtwvif, p->port_cfg, B_AX_BCNTX_EN);
}

static void rtw89_mac_port_cfg_tx_sw_by_nettype(struct rtw89_dev *rtwdev,
                        struct rtw89_vif *rtwvif)
{
    bool en = rtwvif->net_type == RTW89_NET_TYPE_AP_MODE ||
          rtwvif->net_type == RTW89_NET_TYPE_AD_HOC;

    rtw89_mac_port_cfg_tx_sw(rtwdev, rtwvif, en);
}

static void rtw89_mac_port_cfg_bcn_intv(struct rtw89_dev *rtwdev,
                    struct rtw89_vif *rtwvif)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;
    u16 bcn_int = rtwvif->beacon_int ? rtwvif->beacon_int : BCN_INTERVAL;

    rtw89_write32_port_mask(rtwdev, rtwvif, p->bcn_space, B_AX_BCN_SPACE_MASK,
                bcn_int);
}

static void rtw89_mac_port_cfg_hiq_win(struct rtw89_dev *rtwdev,
                       struct rtw89_vif *rtwvif)
{
    u8 win = rtwvif->net_type == RTW89_NET_TYPE_AP_MODE ? 16 : 0;
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;
    u8 port = rtwvif->port;
    u32 reg;

    reg = rtw89_mac_reg_by_idx(rtwdev, p->hiq_win[port], rtwvif->mac_idx);
    rtw89_write8(rtwdev, reg, win);
}

static void rtw89_mac_port_cfg_hiq_dtim(struct rtw89_dev *rtwdev,
                    struct rtw89_vif *rtwvif)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;
    u32 addr;

    addr = rtw89_mac_reg_by_idx(rtwdev, p->md_tsft, rtwvif->mac_idx);
    rtw89_write8_set(rtwdev, addr, B_AX_UPD_HGQMD | B_AX_UPD_TIMIE);

    rtw89_write16_port_mask(rtwdev, rtwvif, p->dtim_ctrl, B_AX_DTIM_NUM_MASK,
                rtwvif->dtim_period);
}

static void rtw89_mac_port_cfg_bcn_setup_time(struct rtw89_dev *rtwdev,
                          struct rtw89_vif *rtwvif)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;

    rtw89_write32_port_mask(rtwdev, rtwvif, p->tbtt_prohib,
                B_AX_TBTT_SETUP_MASK, BCN_SETUP_DEF);
}

static void rtw89_mac_port_cfg_bcn_hold_time(struct rtw89_dev *rtwdev,
                         struct rtw89_vif *rtwvif)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;

    rtw89_write32_port_mask(rtwdev, rtwvif, p->tbtt_prohib,
                B_AX_TBTT_HOLD_MASK, BCN_HOLD_DEF);
}

static void rtw89_mac_port_cfg_bcn_mask_area(struct rtw89_dev *rtwdev,
                         struct rtw89_vif *rtwvif)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;

    rtw89_write32_port_mask(rtwdev, rtwvif, p->bcn_area,
                B_AX_BCN_MSK_AREA_MASK, BCN_MASK_DEF);
}

static void rtw89_mac_port_cfg_tbtt_early(struct rtw89_dev *rtwdev,
                      struct rtw89_vif *rtwvif)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;

    rtw89_write16_port_mask(rtwdev, rtwvif, p->tbtt_early,
                B_AX_TBTTERLY_MASK, TBTT_ERLY_DEF);
}

static void rtw89_mac_port_cfg_bss_color(struct rtw89_dev *rtwdev,
                     struct rtw89_vif *rtwvif)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;
    static const u32 masks[RTW89_PORT_NUM] = {
        B_AX_BSS_COLOB_AX_PORT_0_MASK, B_AX_BSS_COLOB_AX_PORT_1_MASK,
        B_AX_BSS_COLOB_AX_PORT_2_MASK, B_AX_BSS_COLOB_AX_PORT_3_MASK,
        B_AX_BSS_COLOB_AX_PORT_4_MASK,
    };
    u8 port = rtwvif->port;
    u32 reg_base;
    u32 reg;
    u8 bss_color;

    bss_color = rtwvif->bss_color;
    reg_base = port >= 4 ? p->bss_color + 4 : p->bss_color;
    reg = rtw89_mac_reg_by_idx(rtwdev, reg_base, rtwvif->mac_idx);
    rtw89_write32_mask(rtwdev, reg, masks[port], bss_color);
}

static void rtw89_mac_port_cfg_mbssid(struct rtw89_dev *rtwdev,
                      struct rtw89_vif *rtwvif)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;
    u8 port = rtwvif->port;
    u32 reg;

    if (rtwvif->net_type == RTW89_NET_TYPE_AP_MODE)
        return;

    if (port == 0) {
        reg = rtw89_mac_reg_by_idx(rtwdev, p->mbssid, rtwvif->mac_idx);
        rtw89_write32_clr(rtwdev, reg, B_AX_P0MB_ALL_MASK);
    }
}

static void rtw89_mac_port_cfg_hiq_drop(struct rtw89_dev *rtwdev,
                    struct rtw89_vif *rtwvif)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;
    u8 port = rtwvif->port;
    u32 reg;
    u32 val;

    reg = rtw89_mac_reg_by_idx(rtwdev, p->mbssid_drop, rtwvif->mac_idx);
    val = rtw89_read32(rtwdev, reg);
    val &= ~FIELD_PREP(B_AX_PORT_DROP_4_0_MASK, BIT(port));
    if (port == 0)
        val &= ~BIT(0);
    rtw89_write32(rtwdev, reg, val);
}

static void rtw89_mac_port_cfg_func_en(struct rtw89_dev *rtwdev,
                       struct rtw89_vif *rtwvif, bool enable)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;

    if (enable)
        rtw89_write32_port_set(rtwdev, rtwvif, p->port_cfg,
                       B_AX_PORT_FUNC_EN);
    else
        rtw89_write32_port_clr(rtwdev, rtwvif, p->port_cfg,
                       B_AX_PORT_FUNC_EN);
}

static void rtw89_mac_port_cfg_bcn_early(struct rtw89_dev *rtwdev,
                     struct rtw89_vif *rtwvif)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;

    rtw89_write32_port_mask(rtwdev, rtwvif, p->bcn_early, B_AX_BCNERLY_MASK,
                BCN_ERLY_DEF);
}

static void rtw89_mac_port_cfg_tbtt_shift(struct rtw89_dev *rtwdev,
                      struct rtw89_vif *rtwvif)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;
    u16 val;

    if (rtwdev->chip->chip_id != RTL8852C)
        return;

    if (rtwvif->wifi_role != RTW89_WIFI_ROLE_P2P_CLIENT &&
        rtwvif->wifi_role != RTW89_WIFI_ROLE_STATION)
        return;

    val = FIELD_PREP(B_AX_TBTT_SHIFT_OFST_MAG, 1) |
             B_AX_TBTT_SHIFT_OFST_SIGN;

    rtw89_write16_port_mask(rtwdev, rtwvif, p->tbtt_shift,
                B_AX_TBTT_SHIFT_OFST_MASK, val);
}

void rtw89_mac_port_tsf_sync(struct rtw89_dev *rtwdev,
                 struct rtw89_vif *rtwvif,
                 struct rtw89_vif *rtwvif_src,
                 u16 offset_tu)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    const struct rtw89_port_reg *p = mac->port_base;
    u32 val, reg;

    val = RTW89_PORT_OFFSET_TU_TO_32US(offset_tu);
    reg = rtw89_mac_reg_by_idx(rtwdev, p->tsf_sync + rtwvif->port * 4,
                   rtwvif->mac_idx);

    rtw89_write32_mask(rtwdev, reg, B_AX_SYNC_PORT_SRC, rtwvif_src->port);
    rtw89_write32_mask(rtwdev, reg, B_AX_SYNC_PORT_OFFSET_VAL, val);
    rtw89_write32_set(rtwdev, reg, B_AX_SYNC_NOW);
}

static void rtw89_mac_port_tsf_sync_rand(struct rtw89_dev *rtwdev,
                     struct rtw89_vif *rtwvif,
                     struct rtw89_vif *rtwvif_src,
                     u8 offset, int *n_offset)
{
    if (rtwvif->net_type != RTW89_NET_TYPE_AP_MODE || rtwvif == rtwvif_src)
        return;

    /* adjust offset randomly to avoid beacon conflict (never reached
     * here: there is no AP interface) */
    offset = offset - offset / 4 + (u8)(rtw89_now_us() % (offset / 2));
    rtw89_mac_port_tsf_sync(rtwdev, rtwvif, rtwvif_src,
                (*n_offset) * offset);

    (*n_offset)++;
}

static void rtw89_mac_port_tsf_resync_all(struct rtw89_dev *rtwdev)
{
    struct rtw89_vif *src = NULL, *tmp;
    u8 offset = 100, vif_aps = 0;
    int n_offset = 1;

    /* The one interface there is. */
    tmp = &rtwdev->vif;
    {
        if (!src || tmp->net_type == RTW89_NET_TYPE_INFRA)
            src = tmp;
        if (tmp->net_type == RTW89_NET_TYPE_AP_MODE)
            vif_aps++;
    }

    if (vif_aps == 0)
        return;

    offset /= (vif_aps + 1);

    rtw89_mac_port_tsf_sync_rand(rtwdev, tmp, src, offset, &n_offset);
}

int rtw89_mac_vif_init(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif)
{
    int ret;

    ret = rtw89_mac_port_update(rtwdev, rtwvif);
    if (ret)
        return ret;

    rtw89_mac_dmac_tbl_init(rtwdev, rtwvif->mac_id);
    rtw89_mac_cmac_tbl_init(rtwdev, rtwvif->mac_id);

    ret = rtw89_mac_set_macid_pause(rtwdev, rtwvif->mac_id, false);
    if (ret)
        return ret;

    ret = rtw89_fw_h2c_role_maintain(rtwdev, rtwvif, NULL, RTW89_ROLE_CREATE);
    if (ret)
        return ret;

    ret = rtw89_fw_h2c_join_info(rtwdev, rtwvif, NULL, true);
    if (ret)
        return ret;

    ret = rtw89_cam_init(rtwdev, rtwvif);
    if (ret)
        return ret;

    ret = rtw89_fw_h2c_cam(rtwdev, rtwvif, NULL, NULL);
    if (ret)
        return ret;

    /* The 8852B's ops: rtw89_fw_h2c_default_cmac_tbl, and no DMAC table. */
    ret = rtw89_fw_h2c_default_cmac_tbl(rtwdev, rtwvif, NULL);
    if (ret)
        return ret;

    return 0;
}

int rtw89_mac_port_update(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif)
{
    u8 port = rtwvif->port;

    if (port >= RTW89_PORT_NUM)
        return -EINVAL;

    rtw89_mac_port_cfg_func_sw(rtwdev, rtwvif);
    rtw89_mac_port_cfg_tx_rpt(rtwdev, rtwvif, false);
    rtw89_mac_port_cfg_rx_rpt(rtwdev, rtwvif, false);
    rtw89_mac_port_cfg_net_type(rtwdev, rtwvif);
    rtw89_mac_port_cfg_bcn_prct(rtwdev, rtwvif);
    rtw89_mac_port_cfg_rx_sw(rtwdev, rtwvif);
    rtw89_mac_port_cfg_rx_sync_by_nettype(rtwdev, rtwvif);
    rtw89_mac_port_cfg_tx_sw_by_nettype(rtwdev, rtwvif);
    rtw89_mac_port_cfg_bcn_intv(rtwdev, rtwvif);
    rtw89_mac_port_cfg_hiq_win(rtwdev, rtwvif);
    rtw89_mac_port_cfg_hiq_dtim(rtwdev, rtwvif);
    rtw89_mac_port_cfg_hiq_drop(rtwdev, rtwvif);
    rtw89_mac_port_cfg_bcn_setup_time(rtwdev, rtwvif);
    rtw89_mac_port_cfg_bcn_hold_time(rtwdev, rtwvif);
    rtw89_mac_port_cfg_bcn_mask_area(rtwdev, rtwvif);
    rtw89_mac_port_cfg_tbtt_early(rtwdev, rtwvif);
    rtw89_mac_port_cfg_tbtt_shift(rtwdev, rtwvif);
    rtw89_mac_port_cfg_bss_color(rtwdev, rtwvif);
    rtw89_mac_port_cfg_mbssid(rtwdev, rtwvif);
    rtw89_mac_port_cfg_func_en(rtwdev, rtwvif, true);
    rtw89_mac_port_tsf_resync_all(rtwdev);
    fsleep(BCN_ERLY_SET_DLY);
    rtw89_mac_port_cfg_bcn_early(rtwdev, rtwvif);

    return 0;
}

static
bool rtw89_mac_get_txpwr_cr_ax(struct rtw89_dev *rtwdev,
                   enum rtw89_phy_idx phy_idx,
                   u32 reg_base, u32 *cr)
{
    enum rtw89_qta_mode mode = rtwdev->mac.qta_mode;
    u32 addr = rtw89_mac_reg_by_idx(rtwdev, reg_base, phy_idx);

    if (addr < R_AX_PWR_RATE_CTRL || addr > CMAC1_END_ADDR_AX) {
        rtw89_err(rtwdev, "[TXPWR] addr=0x%x exceed txpwr cr\n",
              addr);
        goto error;
    }

    if (addr >= CMAC1_START_ADDR_AX && addr <= CMAC1_END_ADDR_AX)
        if (mode == RTW89_QTA_SCC) {
            rtw89_err(rtwdev,
                  "[TXPWR] addr=0x%x but hw not enable\n",
                  addr);
            goto error;
        }

    *cr = addr;
    return true;

error:
    rtw89_err(rtwdev, "[TXPWR] check txpwr cr 0x%x(phy%d) fail\n",
          addr, phy_idx);

    return false;
}

static
int rtw89_mac_cfg_ppdu_status_ax(struct rtw89_dev *rtwdev, u8 mac_idx, bool enable)
{
    u32 reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_PPDU_STAT, mac_idx);
    int ret;

    ret = rtw89_mac_check_mac_en(rtwdev, mac_idx, RTW89_CMAC_SEL);
    if (ret)
        return ret;

    if (!enable) {
        rtw89_write32_clr(rtwdev, reg, B_AX_PPDU_STAT_RPT_EN);
        return 0;
    }

    rtw89_write32(rtwdev, reg, B_AX_PPDU_STAT_RPT_EN |
                   B_AX_APP_MAC_INFO_RPT |
                   B_AX_APP_RX_CNT_RPT | B_AX_APP_PLCP_HDR_RPT |
                   B_AX_PPDU_STAT_RPT_CRC32);
    rtw89_write32_mask(rtwdev, R_AX_HW_RPT_FWD, B_AX_FWD_PPDU_STAT_MASK,
               RTW89_PRPT_DEST_HOST);

    return 0;
}

void rtw89_mac_update_rts_threshold(struct rtw89_dev *rtwdev, u8 mac_idx)
{
#define MAC_AX_TIME_TH_SH  5
#define MAC_AX_LEN_TH_SH   4
#define MAC_AX_TIME_TH_MAX 255
#define MAC_AX_LEN_TH_MAX  255
#define MAC_AX_TIME_TH_DEF 88
#define MAC_AX_LEN_TH_DEF  4080
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    u32 rts_threshold = (u32)-1; /* mac80211's default: none set */
    u32 time_th, len_th;
    u32 reg;

    if (rts_threshold == (u32)-1) {
        time_th = MAC_AX_TIME_TH_DEF;
        len_th = MAC_AX_LEN_TH_DEF;
    } else {
        time_th = MAC_AX_TIME_TH_MAX << MAC_AX_TIME_TH_SH;
        len_th = rts_threshold;
    }

    time_th = min_t(u32, time_th >> MAC_AX_TIME_TH_SH, MAC_AX_TIME_TH_MAX);
    len_th = min_t(u32, len_th >> MAC_AX_LEN_TH_SH, MAC_AX_LEN_TH_MAX);

    reg = rtw89_mac_reg_by_idx(rtwdev, mac->agg_len_ht, mac_idx);
    rtw89_write16_mask(rtwdev, reg, B_AX_RTS_TXTIME_TH_MASK, time_th);
    rtw89_write16_mask(rtwdev, reg, B_AX_RTS_LEN_TH_MASK, len_th);
}

int rtw89_mac_coex_init(struct rtw89_dev *rtwdev, const struct rtw89_mac_ax_coex *coex)
{
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    u8 val;
    u16 val16;
    u32 val32;
    int ret;

    rtw89_write8_set(rtwdev, R_AX_GPIO_MUXCFG, B_AX_ENBT);
    if (chip_id != RTL8851B && chip_id != RTL8852BT)
        rtw89_write8_set(rtwdev, R_AX_BTC_FUNC_EN, B_AX_PTA_WL_TX_EN);
    rtw89_write8_set(rtwdev, R_AX_BT_COEX_CFG_2 + 1, B_AX_GNT_BT_POLARITY >> 8);
    rtw89_write8_set(rtwdev, R_AX_CSR_MODE, B_AX_STATIS_BT_EN | B_AX_WL_ACT_MSK);
    rtw89_write8_set(rtwdev, R_AX_CSR_MODE + 2, B_AX_BT_CNT_RST >> 16);
    if (chip_id != RTL8851B && chip_id != RTL8852BT)
        rtw89_write8_clr(rtwdev, R_AX_TRXPTCL_RESP_0 + 3, B_AX_RSP_CHK_BTCCA >> 24);

    val16 = rtw89_read16(rtwdev, R_AX_CCA_CFG_0);
    val16 = (val16 | B_AX_BTCCA_EN) & ~B_AX_BTCCA_BRK_TXOP_EN;
    rtw89_write16(rtwdev, R_AX_CCA_CFG_0, val16);

    ret = rtw89_mac_read_lte(rtwdev, R_AX_LTE_SW_CFG_2, &val32);
    if (ret) {
        rtw89_err(rtwdev, "Read R_AX_LTE_SW_CFG_2 fail!\n");
        return ret;
    }
    val32 = val32 & B_AX_WL_RX_CTRL;
    ret = rtw89_mac_write_lte(rtwdev, R_AX_LTE_SW_CFG_2, val32);
    if (ret) {
        rtw89_err(rtwdev, "Write R_AX_LTE_SW_CFG_2 fail!\n");
        return ret;
    }

    switch (coex->pta_mode) {
    case RTW89_MAC_AX_COEX_RTK_MODE:
        val = rtw89_read8(rtwdev, R_AX_GPIO_MUXCFG);
        val &= ~B_AX_BTMODE_MASK;
        val |= FIELD_PREP(B_AX_BTMODE_MASK, MAC_AX_BT_MODE_0_3);
        rtw89_write8(rtwdev, R_AX_GPIO_MUXCFG, val);

        val = rtw89_read8(rtwdev, R_AX_TDMA_MODE);
        rtw89_write8(rtwdev, R_AX_TDMA_MODE, val | B_AX_RTK_BT_ENABLE);

        val = rtw89_read8(rtwdev, R_AX_BT_COEX_CFG_5);
        val &= ~B_AX_BT_RPT_SAMPLE_RATE_MASK;
        val |= FIELD_PREP(B_AX_BT_RPT_SAMPLE_RATE_MASK, MAC_AX_RTK_RATE);
        rtw89_write8(rtwdev, R_AX_BT_COEX_CFG_5, val);
        break;
    case RTW89_MAC_AX_COEX_CSR_MODE:
        val = rtw89_read8(rtwdev, R_AX_GPIO_MUXCFG);
        val &= ~B_AX_BTMODE_MASK;
        val |= FIELD_PREP(B_AX_BTMODE_MASK, MAC_AX_BT_MODE_2);
        rtw89_write8(rtwdev, R_AX_GPIO_MUXCFG, val);

        val16 = rtw89_read16(rtwdev, R_AX_CSR_MODE);
        val16 &= ~B_AX_BT_PRI_DETECT_TO_MASK;
        val16 |= FIELD_PREP(B_AX_BT_PRI_DETECT_TO_MASK, MAC_AX_CSR_PRI_TO);
        val16 &= ~B_AX_BT_TRX_INIT_DETECT_MASK;
        val16 |= FIELD_PREP(B_AX_BT_TRX_INIT_DETECT_MASK, MAC_AX_CSR_TRX_TO);
        val16 &= ~B_AX_BT_STAT_DELAY_MASK;
        val16 |= FIELD_PREP(B_AX_BT_STAT_DELAY_MASK, MAC_AX_CSR_DELAY);
        val16 |= B_AX_ENHANCED_BT;
        rtw89_write16(rtwdev, R_AX_CSR_MODE, val16);

        rtw89_write8(rtwdev, R_AX_BT_COEX_CFG_2, MAC_AX_CSR_RATE);
        break;
    default:
        return -EINVAL;
    }

    switch (coex->direction) {
    case RTW89_MAC_AX_COEX_INNER:
        val = rtw89_read8(rtwdev, R_AX_GPIO_MUXCFG + 1);
        val = (val & ~BIT(2)) | BIT(1);
        rtw89_write8(rtwdev, R_AX_GPIO_MUXCFG + 1, val);
        break;
    case RTW89_MAC_AX_COEX_OUTPUT:
        val = rtw89_read8(rtwdev, R_AX_GPIO_MUXCFG + 1);
        val = val | BIT(1) | BIT(0);
        rtw89_write8(rtwdev, R_AX_GPIO_MUXCFG + 1, val);
        break;
    case RTW89_MAC_AX_COEX_INPUT:
        val = rtw89_read8(rtwdev, R_AX_GPIO_MUXCFG + 1);
        val = val & ~(BIT(2) | BIT(1));
        rtw89_write8(rtwdev, R_AX_GPIO_MUXCFG + 1, val);
        break;
    default:
        return -EINVAL;
    }

    return 0;
}

int rtw89_mac_cfg_gnt(struct rtw89_dev *rtwdev,
              const struct rtw89_mac_ax_coex_gnt *gnt_cfg)
{
    u32 val = 0, ret;

    if (gnt_cfg->band[0].gnt_bt)
        val |= B_AX_GNT_BT_RFC_S0_SW_VAL | B_AX_GNT_BT_BB_S0_SW_VAL;

    if (gnt_cfg->band[0].gnt_bt_sw_en)
        val |= B_AX_GNT_BT_RFC_S0_SW_CTRL | B_AX_GNT_BT_BB_S0_SW_CTRL;

    if (gnt_cfg->band[0].gnt_wl)
        val |= B_AX_GNT_WL_RFC_S0_SW_VAL | B_AX_GNT_WL_BB_S0_SW_VAL;

    if (gnt_cfg->band[0].gnt_wl_sw_en)
        val |= B_AX_GNT_WL_RFC_S0_SW_CTRL | B_AX_GNT_WL_BB_S0_SW_CTRL;

    if (gnt_cfg->band[1].gnt_bt)
        val |= B_AX_GNT_BT_RFC_S1_SW_VAL | B_AX_GNT_BT_BB_S1_SW_VAL;

    if (gnt_cfg->band[1].gnt_bt_sw_en)
        val |= B_AX_GNT_BT_RFC_S1_SW_CTRL | B_AX_GNT_BT_BB_S1_SW_CTRL;

    if (gnt_cfg->band[1].gnt_wl)
        val |= B_AX_GNT_WL_RFC_S1_SW_VAL | B_AX_GNT_WL_BB_S1_SW_VAL;

    if (gnt_cfg->band[1].gnt_wl_sw_en)
        val |= B_AX_GNT_WL_RFC_S1_SW_CTRL | B_AX_GNT_WL_BB_S1_SW_CTRL;

    ret = rtw89_mac_write_lte(rtwdev, R_AX_LTE_SW_CFG_1, val);
    if (ret) {
        rtw89_err(rtwdev, "Write LTE fail!\n");
        return ret;
    }

    return 0;
}

static
int rtw89_mac_cfg_plt_ax(struct rtw89_dev *rtwdev, struct rtw89_mac_ax_plt *plt)
{
    u32 reg;
    u16 val;
    int ret;

    ret = rtw89_mac_check_mac_en(rtwdev, plt->band, RTW89_CMAC_SEL);
    if (ret)
        return ret;

    reg = rtw89_mac_reg_by_idx(rtwdev, R_AX_BT_PLT, plt->band);
    val = (plt->tx & RTW89_MAC_AX_PLT_LTE_RX ? B_AX_TX_PLT_GNT_LTE_RX : 0) |
          (plt->tx & RTW89_MAC_AX_PLT_GNT_BT_TX ? B_AX_TX_PLT_GNT_BT_TX : 0) |
          (plt->tx & RTW89_MAC_AX_PLT_GNT_BT_RX ? B_AX_TX_PLT_GNT_BT_RX : 0) |
          (plt->tx & RTW89_MAC_AX_PLT_GNT_WL ? B_AX_TX_PLT_GNT_WL : 0) |
          (plt->rx & RTW89_MAC_AX_PLT_LTE_RX ? B_AX_RX_PLT_GNT_LTE_RX : 0) |
          (plt->rx & RTW89_MAC_AX_PLT_GNT_BT_TX ? B_AX_RX_PLT_GNT_BT_TX : 0) |
          (plt->rx & RTW89_MAC_AX_PLT_GNT_BT_RX ? B_AX_RX_PLT_GNT_BT_RX : 0) |
          (plt->rx & RTW89_MAC_AX_PLT_GNT_WL ? B_AX_RX_PLT_GNT_WL : 0) |
          B_AX_PLT_EN;
    rtw89_write16(rtwdev, reg, val);

    return 0;
}

int rtw89_mac_cfg_ctrl_path(struct rtw89_dev *rtwdev, bool wl)
{
    u8 val = rtw89_read8(rtwdev, R_AX_SYS_SDIO_CTRL + 3);

    val = wl ? val | BIT(2) : val & ~BIT(2);
    rtw89_write8(rtwdev, R_AX_SYS_SDIO_CTRL + 3, val);

    return 0;
}

bool rtw89_mac_get_ctrl_path(struct rtw89_dev *rtwdev)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    u8 val = 0;

    if (chip->chip_id == RTL8852C || chip->chip_id == RTL8922A)
        return false;
    else if (chip->chip_id == RTL8852A || rtw89_is_rtl885xb(rtwdev))
        val = rtw89_read8_mask(rtwdev, R_AX_SYS_SDIO_CTRL + 3,
                       B_AX_LTE_MUX_CTRL_PATH >> 24);

    return !!val;
}

static
int rtw89_mac_write_xtal_si_ax(struct rtw89_dev *rtwdev, u8 offset, u8 val, u8 mask)
{
    u32 val32;
    int ret;

    val32 = FIELD_PREP(B_AX_WL_XTAL_SI_ADDR_MASK, offset) |
        FIELD_PREP(B_AX_WL_XTAL_SI_DATA_MASK, val) |
        FIELD_PREP(B_AX_WL_XTAL_SI_BITMASK_MASK, mask) |
        FIELD_PREP(B_AX_WL_XTAL_SI_MODE_MASK, XTAL_SI_NORMAL_WRITE) |
        FIELD_PREP(B_AX_WL_XTAL_SI_CMD_POLL, 1);
    rtw89_write32(rtwdev, R_AX_WLAN_XTAL_SI_CTRL, val32);

    ret = read_poll_timeout(rtw89_read32, val32, !(val32 & B_AX_WL_XTAL_SI_CMD_POLL),
                50, 50000, false, rtwdev, R_AX_WLAN_XTAL_SI_CTRL);
    if (ret) {
        rtw89_warn(rtwdev, "xtal si not ready(W): offset=%x val=%x mask=%x\n",
               offset, val, mask);
        return ret;
    }

    return 0;
}

static
int rtw89_mac_read_xtal_si_ax(struct rtw89_dev *rtwdev, u8 offset, u8 *val)
{
    u32 val32;
    int ret;

    val32 = FIELD_PREP(B_AX_WL_XTAL_SI_ADDR_MASK, offset) |
        FIELD_PREP(B_AX_WL_XTAL_SI_DATA_MASK, 0x00) |
        FIELD_PREP(B_AX_WL_XTAL_SI_BITMASK_MASK, 0x00) |
        FIELD_PREP(B_AX_WL_XTAL_SI_MODE_MASK, XTAL_SI_NORMAL_READ) |
        FIELD_PREP(B_AX_WL_XTAL_SI_CMD_POLL, 1);
    rtw89_write32(rtwdev, R_AX_WLAN_XTAL_SI_CTRL, val32);

    ret = read_poll_timeout(rtw89_read32, val32, !(val32 & B_AX_WL_XTAL_SI_CMD_POLL),
                50, 50000, false, rtwdev, R_AX_WLAN_XTAL_SI_CTRL);
    if (ret) {
        rtw89_warn(rtwdev, "xtal si not ready(R): offset=%x\n", offset);
        return ret;
    }

    *val = rtw89_read8(rtwdev, R_AX_WLAN_XTAL_SI_CTRL + 1);

    return 0;
}

static u8 rtw89_fw_get_rdy_ax(struct rtw89_dev *rtwdev, enum rtw89_fwdl_check_type type)
{
    u8 val = rtw89_read8(rtwdev, R_AX_WCPU_FW_CTRL);

    return FIELD_GET(B_AX_WCPU_FWDL_STS_MASK, val);
}

static
int rtw89_fwdl_check_path_ready_ax(struct rtw89_dev *rtwdev,
                   bool h2c_or_fwdl)
{
    u8 check = h2c_or_fwdl ? B_AX_H2C_PATH_RDY : B_AX_FWDL_PATH_RDY;
    u8 val;

    return read_poll_timeout_atomic(rtw89_read8, val, val & check,
                    1, FWDL_WAIT_CNT, false,
                    rtwdev, R_AX_WCPU_FW_CTRL);
}

static int rtw89_switch_efuse_bank(struct rtw89_dev *rtwdev,
                   enum rtw89_efuse_bank bank)
{
    u8 val;

    if (rtwdev->chip->chip_id != RTL8852A)
        return 0;

    val = rtw89_read32_mask(rtwdev, R_AX_EFUSE_CTRL_1,
                B_AX_EF_CELL_SEL_MASK);
    if (bank == val)
        return 0;

    rtw89_write32_mask(rtwdev, R_AX_EFUSE_CTRL_1, B_AX_EF_CELL_SEL_MASK,
               bank);

    val = rtw89_read32_mask(rtwdev, R_AX_EFUSE_CTRL_1,
                B_AX_EF_CELL_SEL_MASK);
    if (bank == val)
        return 0;

    return -EBUSY;
}

static void rtw89_enable_otp_burst_mode(struct rtw89_dev *rtwdev, bool en)
{
    if (en)
        rtw89_write32_set(rtwdev, R_AX_EFUSE_CTRL_1_V1, B_AX_EF_BURST);
    else
        rtw89_write32_clr(rtwdev, R_AX_EFUSE_CTRL_1_V1, B_AX_EF_BURST);
}

static void rtw89_enable_efuse_pwr_cut_ddv(struct rtw89_dev *rtwdev)
{
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    struct rtw89_hal *hal = &rtwdev->hal;

    if (chip_id == RTL8852A)
        return;

    rtw89_write8_set(rtwdev, R_AX_PMC_DBG_CTRL2, B_AX_SYSON_DIS_PMCR_AX_WRMSK);
    rtw89_write16_set(rtwdev, R_AX_SYS_ISO_CTRL, B_AX_PWC_EV2EF_B14);

    fsleep(1000);

    rtw89_write16_set(rtwdev, R_AX_SYS_ISO_CTRL, B_AX_PWC_EV2EF_B15);
    rtw89_write16_clr(rtwdev, R_AX_SYS_ISO_CTRL, B_AX_ISO_EB2CORE);
    if (chip_id == RTL8852B && hal->cv == CHIP_CAV)
        rtw89_enable_otp_burst_mode(rtwdev, true);
}

static void rtw89_disable_efuse_pwr_cut_ddv(struct rtw89_dev *rtwdev)
{
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;
    struct rtw89_hal *hal = &rtwdev->hal;

    if (chip_id == RTL8852A)
        return;

    if (chip_id == RTL8852B && hal->cv == CHIP_CAV)
        rtw89_enable_otp_burst_mode(rtwdev, false);

    rtw89_write16_set(rtwdev, R_AX_SYS_ISO_CTRL, B_AX_ISO_EB2CORE);
    rtw89_write16_clr(rtwdev, R_AX_SYS_ISO_CTRL, B_AX_PWC_EV2EF_B15);

    fsleep(1000);

    rtw89_write16_clr(rtwdev, R_AX_SYS_ISO_CTRL, B_AX_PWC_EV2EF_B14);
    rtw89_write8_clr(rtwdev, R_AX_PMC_DBG_CTRL2, B_AX_SYSON_DIS_PMCR_AX_WRMSK);
}

static int rtw89_dump_physical_efuse_map_ddv(struct rtw89_dev *rtwdev, u8 *map,
                         u32 dump_addr, u32 dump_size)
{
    u32 efuse_ctl;
    u32 addr;
    int ret;

    rtw89_enable_efuse_pwr_cut_ddv(rtwdev);

    for (addr = dump_addr; addr < dump_addr + dump_size; addr++) {
        efuse_ctl = u32_encode_bits(addr, B_AX_EF_ADDR_MASK);
        rtw89_write32(rtwdev, R_AX_EFUSE_CTRL, efuse_ctl & ~B_AX_EF_RDY);

        ret = read_poll_timeout_atomic(rtw89_read32, efuse_ctl,
                           efuse_ctl & B_AX_EF_RDY, 1, 1000000,
                           true, rtwdev, R_AX_EFUSE_CTRL);
        if (ret)
            return -EBUSY;

        *map++ = (u8)(efuse_ctl & 0xff);
    }

    rtw89_disable_efuse_pwr_cut_ddv(rtwdev);

    return 0;
}

static int rtw89_dump_physical_efuse_map_dav(struct rtw89_dev *rtwdev, u8 *map,
                         u32 dump_addr, u32 dump_size)
{
    u32 addr;
    u8 val8;
    int err;
    int ret;

    for (addr = dump_addr; addr < dump_addr + dump_size; addr++) {
        ret = rtw89_mac_write_xtal_si(rtwdev, XTAL_SI_CTRL, 0x40, FULL_BIT_MASK);
        if (ret)
            return ret;
        ret = rtw89_mac_write_xtal_si(rtwdev, XTAL_SI_LOW_ADDR,
                          addr & 0xff, XTAL_SI_LOW_ADDR_MASK);
        if (ret)
            return ret;
        ret = rtw89_mac_write_xtal_si(rtwdev, XTAL_SI_CTRL, addr >> 8,
                          XTAL_SI_HIGH_ADDR_MASK);
        if (ret)
            return ret;
        ret = rtw89_mac_write_xtal_si(rtwdev, XTAL_SI_CTRL, 0,
                          XTAL_SI_MODE_SEL_MASK);
        if (ret)
            return ret;

        ret = read_poll_timeout_atomic(rtw89_mac_read_xtal_si, err,
                           !err && (val8 & XTAL_SI_RDY),
                           1, 10000, false,
                           rtwdev, XTAL_SI_CTRL, &val8);
        if (ret) {
            rtw89_warn(rtwdev, "failed to read dav efuse\n");
            return ret;
        }

        ret = rtw89_mac_read_xtal_si(rtwdev, XTAL_SI_READ_VAL, &val8);
        if (ret)
            return ret;
        *map++ = val8;
    }

    return 0;
}

static int rtw89_dump_physical_efuse_map(struct rtw89_dev *rtwdev, u8 *map,
                     u32 dump_addr, u32 dump_size, bool dav)
{
    int ret;

    if (!map || dump_size == 0)
        return 0;

    rtw89_switch_efuse_bank(rtwdev, RTW89_EFUSE_BANK_WIFI);

    if (dav) {
        ret = rtw89_dump_physical_efuse_map_dav(rtwdev, map, dump_addr, dump_size);
        if (ret)
            return ret;
    } else {
        ret = rtw89_dump_physical_efuse_map_ddv(rtwdev, map, dump_addr, dump_size);
        if (ret)
            return ret;
    }

    return 0;
}

#define invalid_efuse_header(hdr1, hdr2) \
    ((hdr1) == 0xff || (hdr2) == 0xff)
#define invalid_efuse_content(word_en, i) \
    (((word_en) & BIT(i)) != 0x0)
#define get_efuse_blk_idx(hdr1, hdr2) \
    ((((hdr2) & 0xf0) >> 4) | (((hdr1) & 0x0f) << 4))
#define block_idx_to_logical_idx(blk_idx, i) \
    (((blk_idx) << 3) + ((i) << 1))
static int rtw89_dump_logical_efuse_map(struct rtw89_dev *rtwdev, u8 *phy_map,
                    u8 *log_map)
{
    u32 physical_size = rtwdev->chip->physical_efuse_size;
    u32 logical_size = rtwdev->chip->logical_efuse_size;
    u8 sec_ctrl_size = rtwdev->chip->sec_ctrl_efuse_size;
    u32 phy_idx = sec_ctrl_size;
    u32 log_idx;
    u8 hdr1, hdr2;
    u8 blk_idx;
    u8 word_en;
    int i;

    if (!phy_map)
        return 0;

    while (phy_idx < physical_size - sec_ctrl_size) {
        hdr1 = phy_map[phy_idx];
        hdr2 = phy_map[phy_idx + 1];
        if (invalid_efuse_header(hdr1, hdr2))
            break;

        blk_idx = get_efuse_blk_idx(hdr1, hdr2);
        word_en = hdr2 & 0xf;
        phy_idx += 2;

        for (i = 0; i < 4; i++) {
            if (invalid_efuse_content(word_en, i))
                continue;

            log_idx = block_idx_to_logical_idx(blk_idx, i);
            if (phy_idx + 1 > physical_size - sec_ctrl_size - 1 ||
                log_idx + 1 > logical_size)
                return -EINVAL;

            log_map[log_idx] = phy_map[phy_idx];
            log_map[log_idx + 1] = phy_map[phy_idx + 1];
            phy_idx += 2;
        }
    }
    return 0;
}

int rtw89_parse_efuse_map_ax(struct rtw89_dev *rtwdev)
{
    u32 phy_size = rtwdev->chip->physical_efuse_size;
    u32 log_size = rtwdev->chip->logical_efuse_size;
    u32 dav_phy_size = rtwdev->chip->dav_phy_efuse_size;
    u32 dav_log_size = rtwdev->chip->dav_log_efuse_size;
    u32 full_log_size = log_size + dav_log_size;
    u8 *phy_map = NULL;
    u8 *log_map = NULL;
    u8 *dav_phy_map = NULL;
    u8 *dav_log_map = NULL;
    int ret;

    if (rtw89_read16(rtwdev, R_AX_SYS_WL_EFUSE_CTRL) & B_AX_AUTOLOAD_SUS)
        rtwdev->efuse.valid = true;
    else
        rtw89_warn(rtwdev, "failed to check efuse autoload\n");

    phy_map = kmalloc(phy_size, GFP_KERNEL);
    log_map = kmalloc(full_log_size, GFP_KERNEL);
    if (dav_phy_size && dav_log_size) {
        dav_phy_map = kmalloc(dav_phy_size, GFP_KERNEL);
        dav_log_map = log_map + log_size;
    }

    if (!phy_map || !log_map || (dav_phy_size && !dav_phy_map)) {
        ret = -ENOMEM;
        goto out_free;
    }

    ret = rtw89_dump_physical_efuse_map(rtwdev, phy_map, 0, phy_size, false);
    if (ret) {
        rtw89_warn(rtwdev, "failed to dump efuse physical map\n");
        goto out_free;
    }
    ret = rtw89_dump_physical_efuse_map(rtwdev, dav_phy_map, 0, dav_phy_size, true);
    if (ret) {
        rtw89_warn(rtwdev, "failed to dump efuse dav physical map\n");
        goto out_free;
    }

    memset(log_map, 0xff, full_log_size);
    ret = rtw89_dump_logical_efuse_map(rtwdev, phy_map, log_map);
    if (ret) {
        rtw89_warn(rtwdev, "failed to dump efuse logical map\n");
        goto out_free;
    }
    ret = rtw89_dump_logical_efuse_map(rtwdev, dav_phy_map, dav_log_map);
    if (ret) {
        rtw89_warn(rtwdev, "failed to dump efuse dav logical map\n");
        goto out_free;
    }

    rtw89_hex_dump(rtwdev, RTW89_DBG_FW, "log_map: ", log_map, full_log_size);

    ret = rtwdev->chip->ops->read_efuse(rtwdev, log_map, RTW89_EFUSE_BLOCK_IGNORE);
    if (ret) {
        rtw89_warn(rtwdev, "failed to read efuse map\n");
        goto out_free;
    }

out_free:
    kfree(dav_phy_map);
    kfree(log_map);
    kfree(phy_map);

    return ret;
}

int rtw89_parse_phycap_map_ax(struct rtw89_dev *rtwdev)
{
    u32 phycap_addr = rtwdev->chip->phycap_addr;
    u32 phycap_size = rtwdev->chip->phycap_size;
    u8 *phycap_map = NULL;
    int ret = 0;

    if (!phycap_size)
        return 0;

    phycap_map = kmalloc(phycap_size, GFP_KERNEL);
    if (!phycap_map)
        return -ENOMEM;

    ret = rtw89_dump_physical_efuse_map(rtwdev, phycap_map,
                        phycap_addr, phycap_size, false);
    if (ret) {
        rtw89_warn(rtwdev, "failed to dump phycap map\n");
        goto out_free;
    }

    ret = rtwdev->chip->ops->read_phycap(rtwdev, phycap_map);
    if (ret) {
        rtw89_warn(rtwdev, "failed to read phycap map\n");
        goto out_free;
    }

out_free:
    kfree(phycap_map);

    return ret;
}


/* The AX generation's MAC, as Linux's rtw89_mac_gen_ax describes it: the
 * members core.h keeps. */
const struct rtw89_mac_gen_def rtw89_mac_gen_ax = {
    .band1_offset = RTW89_MAC_AX_BAND_REG_OFFSET,
    .filter_model_addr = R_AX_FILTER_MODEL_ADDR,
    .indir_access_addr = R_AX_INDIR_ACCESS_ENTRY,
    .mem_base_addrs = rtw89_mac_mem_base_addrs_ax,
    .rx_fltr = R_AX_RX_FLTR_OPT,
    .port_base = &rtw89_port_base_ax,
    .agg_len_ht = R_AX_AGG_LEN_HT_0,
    .ps_status = R_AX_PPWRBIT_SETTING,

    .muedca_ctrl = {
        .addr = R_AX_MUEDCA_EN,
        .mask = B_AX_MUEDCA_EN_0 | B_AX_SET_MUEDCATIMER_TF_0,
    },
    .bfee_ctrl = {
        .addr = R_AX_BFMEE_RESP_OPTION,
        .mask = B_AX_BFMEE_HT_NDPA_EN | B_AX_BFMEE_VHT_NDPA_EN |
            B_AX_BFMEE_HE_NDPA_EN,
    },
    .narrow_bw_ru_dis = {
        .addr = R_AX_RXTRIG_TEST_USER_2,
        .mask = B_AX_RXTRIG_RU26_DIS,
    },
    .wow_ctrl = {.addr = R_AX_WOW_CTRL, .mask = B_AX_WOW_WOWEN,},

    .check_mac_en = rtw89_mac_check_mac_en_ax,
    .sys_init = sys_init_ax,
    .trx_init = trx_init_ax,
    .hci_func_en = rtw89_mac_hci_func_en_ax,
    .dmac_func_pre_en = rtw89_mac_dmac_func_pre_en_ax,
    .dle_func_en = dle_func_en_ax,
    .dle_clk_en = dle_clk_en_ax,

    .typ_fltr_opt = rtw89_mac_typ_fltr_opt_ax,
    .cfg_ppdu_status = rtw89_mac_cfg_ppdu_status_ax,

    .dle_mix_cfg = dle_mix_cfg_ax,
    .chk_dle_rdy = chk_dle_rdy_ax,
    .hfc_func_en = hfc_func_en_ax,
    .hfc_h2c_cfg = hfc_h2c_cfg_ax,
    .hfc_mix_cfg = hfc_mix_cfg_ax,
    .hfc_get_mix_info = hfc_get_mix_info_ax,
    .wde_quota_cfg = wde_quota_cfg_ax,
    .ple_quota_cfg = ple_quota_cfg_ax,

    .disable_cpu = rtw89_mac_disable_cpu_ax,
    .fwdl_enable_wcpu = rtw89_mac_enable_cpu_ax,
    .fwdl_get_status = rtw89_fw_get_rdy_ax,
    .fwdl_check_path_ready = rtw89_fwdl_check_path_ready_ax,
    .parse_efuse_map = rtw89_parse_efuse_map_ax,
    .parse_phycap_map = rtw89_parse_phycap_map_ax,

    .cfg_plt = rtw89_mac_cfg_plt_ax,

    .get_txpwr_cr = rtw89_mac_get_txpwr_cr_ax,

    .write_xtal_si = rtw89_mac_write_xtal_si_ax,
    .read_xtal_si = rtw89_mac_read_xtal_si_ax,
};
