/* Linux rtw89's small inline helpers, as they are there, for the
 * functions ported here: taken from Linux's headers (v6.12) by a script
 * during the port, each unchanged but for its tabs, in an order where each
 * comes after what it calls. Included at the end of core.h, once the
 * structures they reach into are defined.
 *
 * Copyright(c) 2019-2024  Realtek Corporation
 *
 * Dual-licensed GPL-2.0 OR BSD-3-Clause by Realtek; used here under the
 * BSD-3-Clause terms, whose text is in rtw89.h. */
#ifndef NYRF_RTW89_INLINE_H
#define NYRF_RTW89_INLINE_H

static inline u8 rtw89_core_get_ch_dma(struct rtw89_dev *rtwdev, u8 qsel)
{
    switch (qsel) {
    default:
        rtw89_warn(rtwdev, "Cannot map qsel to dma: %d\n", qsel);
        fallthrough;
    case RTW89_TX_QSEL_BE_0:
        return RTW89_TXCH_ACH0;
    case RTW89_TX_QSEL_BK_0:
        return RTW89_TXCH_ACH1;
    case RTW89_TX_QSEL_VI_0:
        return RTW89_TXCH_ACH2;
    case RTW89_TX_QSEL_VO_0:
        return RTW89_TXCH_ACH3;
    case RTW89_TX_QSEL_B0_MGMT:
        return RTW89_TXCH_CH8;
    case RTW89_TX_QSEL_B0_HI:
        return RTW89_TXCH_CH9;
    case RTW89_TX_QSEL_B1_MGMT:
        return RTW89_TXCH_CH10;
    case RTW89_TX_QSEL_B1_HI:
        return RTW89_TXCH_CH11;
    }
}

static inline void rtw89_pci_clr_idx_all(struct rtw89_dev *rtwdev)
{
    const struct rtw89_pci_info *info = rtwdev->pci_info;
    const struct rtw89_pci_gen_def *gen_def = info->gen_def;

    gen_def->clr_idx_all(rtwdev);
}

static inline bool rtw89_pci_ltr_is_err_reg_val(u32 val)
{
    return val == 0xffffffff || val == 0xeaeaeaea;
}

static inline void rtw89_chip_convert_rpl_to_rssi(struct rtw89_dev *rtwdev,
                          struct rtw89_rx_phy_ppdu *phy_ppdu)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;

    if (chip->ops->convert_rpl_to_rssi)
        chip->ops->convert_rpl_to_rssi(rtwdev, phy_ppdu);
}

static inline
void rtw8852bx_bb_backup_tssi(struct rtw89_dev *rtwdev, enum rtw89_phy_idx idx,
                  struct rtw8852bx_bb_tssi_bak *bak)
{
    rtw8852bx_info.bb_backup_tssi(rtwdev, idx, bak);
}

static inline
void rtw8852bx_bb_cfg_tx_path(struct rtw89_dev *rtwdev, u8 tx_path)
{
    rtw8852bx_info.bb_cfg_tx_path(rtwdev, tx_path);
}

static inline
void rtw8852bx_bb_restore_tssi(struct rtw89_dev *rtwdev, enum rtw89_phy_idx idx,
                   const struct rtw8852bx_bb_tssi_bak *bak)
{
    rtw8852bx_info.bb_restore_tssi(rtwdev, idx, bak);
}

static inline
void rtw8852bx_bb_set_plcp_tx(struct rtw89_dev *rtwdev)
{
    rtw8852bx_info.bb_set_plcp_tx(rtwdev);
}

static inline
void rtw8852bx_bb_set_pmac_pkt_tx(struct rtw89_dev *rtwdev, u8 enable,
                  u16 tx_cnt, u16 period, u16 tx_time,
                  enum rtw89_phy_idx idx, const struct rtw89_chan *chan)
{
    rtw8852bx_info.bb_set_pmac_pkt_tx(rtwdev, enable, tx_cnt, period, tx_time, idx,
                      chan);
}

static inline
void rtw8852bx_bb_set_power(struct rtw89_dev *rtwdev, s16 pwr_dbm,
                enum rtw89_phy_idx idx)
{
    rtw8852bx_info.bb_set_power(rtwdev, pwr_dbm, idx);
}

static inline
void rtw8852bx_bb_tx_mode_switch(struct rtw89_dev *rtwdev,
                 enum rtw89_phy_idx idx, u8 mode)
{
    rtw8852bx_info.bb_tx_mode_switch(rtwdev, idx, mode);
}

static inline
void rtw8852bx_bb_cfg_txrx_path(struct rtw89_dev *rtwdev)
{
    rtw8852bx_info.bb_cfg_txrx_path(rtwdev);
}

static inline
void rtw8852bx_bb_sethw(struct rtw89_dev *rtwdev)
{
    rtw8852bx_info.bb_sethw(rtwdev);
}

static inline
void rtw8852bx_convert_rpl_to_rssi(struct rtw89_dev *rtwdev,
                   struct rtw89_rx_phy_ppdu *phy_ppdu)
{
    rtw8852bx_info.convert_rpl_to_rssi(rtwdev, phy_ppdu);
}

static inline
void rtw8852bx_ctrl_nbtg_bt_tx(struct rtw89_dev *rtwdev, bool en,
                   enum rtw89_phy_idx phy_idx)
{
    rtw8852bx_info.ctrl_nbtg_bt_tx(rtwdev, en, phy_idx);
}

static inline
u8 rtw8852bx_get_thermal(struct rtw89_dev *rtwdev, enum rtw89_rf_path rf_path)
{
    return rtw8852bx_info.get_thermal(rtwdev, rf_path);
}

static inline
int rtw8852bx_init_txpwr_unit(struct rtw89_dev *rtwdev, enum rtw89_phy_idx phy_idx)
{
    return rtw8852bx_info.init_txpwr_unit(rtwdev, phy_idx);
}

static inline
int rtw8852bx_mac_disable_bb_rf(struct rtw89_dev *rtwdev)
{
    return rtw8852bx_info.mac_disable_bb_rf(rtwdev);
}

static inline
int rtw8852bx_mac_enable_bb_rf(struct rtw89_dev *rtwdev)
{
    return rtw8852bx_info.mac_enable_bb_rf(rtwdev);
}

static inline
void rtw8852bx_power_trim(struct rtw89_dev *rtwdev)
{
    rtw8852bx_info.power_trim(rtwdev);
}

static inline
void rtw8852bx_query_ppdu(struct rtw89_dev *rtwdev,
              struct rtw89_rx_phy_ppdu *phy_ppdu,
              struct ieee80211_rx_status *status)
{
    rtw8852bx_info.query_ppdu(rtwdev, phy_ppdu, status);
}

static inline
int rtw8852bx_read_efuse(struct rtw89_dev *rtwdev, u8 *log_map,
             enum rtw89_efuse_block block)
{
    return rtw8852bx_info.read_efuse(rtwdev, log_map, block);
}

static inline
int rtw8852bx_read_phycap(struct rtw89_dev *rtwdev, u8 *phycap_map)
{
    return rtw8852bx_info.read_phycap(rtwdev, phycap_map);
}

static inline
void rtw8852bx_set_txpwr(struct rtw89_dev *rtwdev,
             const struct rtw89_chan *chan,
             enum rtw89_phy_idx phy_idx)
{
    rtw8852bx_info.set_txpwr(rtwdev, chan, phy_idx);
}

static inline
void rtw8852bx_set_txpwr_ctrl(struct rtw89_dev *rtwdev,
                  enum rtw89_phy_idx phy_idx)
{
    rtw8852bx_info.set_txpwr_ctrl(rtwdev, phy_idx);
}

static inline s32 s32_div_u32_round_down(s32 dividend, u32 divisor, s32 *remainder)
{
    s32 i_divisor = (s32)divisor;
    s32 i_remainder;
    s32 quotient;

    quotient = dividend / i_divisor;
    i_remainder = dividend % i_divisor;

    if (i_remainder < 0) {
        quotient--;
        i_remainder += i_divisor;
    }

    if (remainder)
        *remainder = i_remainder;
    return quotient;
}

static inline s32 s32_div_u32_round_closest(s32 dividend, u32 divisor)
{
    return s32_div_u32_round_down(dividend + divisor / 2, divisor, NULL);
}

static inline
void rtw8852bx_bb_ctrl_rx_path(struct rtw89_dev *rtwdev,
                   enum rtw89_rf_path_bit rx_path,
                   const struct rtw89_chan *chan)
{
    rtw8852bx_info.bb_ctrl_rx_path(rtwdev, rx_path, chan);
}

static inline
void rtw8852bx_bb_reset_all(struct rtw89_dev *rtwdev, enum rtw89_phy_idx phy_idx)
{
    rtw8852bx_info.bb_reset_all(rtwdev, phy_idx);
}

static inline
void rtw8852bx_ctrl_btg_bt_rx(struct rtw89_dev *rtwdev, bool en,
                  enum rtw89_phy_idx phy_idx)
{
    rtw8852bx_info.ctrl_btg_bt_rx(rtwdev, en, phy_idx);
}

static inline
void rtw8852bx_set_channel_bb(struct rtw89_dev *rtwdev, const struct rtw89_chan *chan,
                  enum rtw89_phy_idx phy_idx)
{
    rtw8852bx_info.set_channel_bb(rtwdev, chan, phy_idx);
}

static inline
void rtw8852bx_set_channel_mac(struct rtw89_dev *rtwdev,
                   const struct rtw89_chan *chan, u8 mac_idx)
{
    rtw8852bx_info.set_channel_mac(rtwdev, chan, mac_idx);
}

static inline
void rtw8852bx_set_txpwr_ul_tb_offset(struct rtw89_dev *rtwdev,
                      s8 pw_ofst, enum rtw89_mac_idx mac_idx)
{
    rtw8852bx_info.set_txpwr_ul_tb_offset(rtwdev, pw_ofst, mac_idx);
}

static inline
int rtw89_chip_resume_sch_tx(struct rtw89_dev *rtwdev, u8 mac_idx, u32 tx_en)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;

    return chip->ops->resume_sch_tx(rtwdev, mac_idx, tx_en);
}

static inline
int rtw89_chip_stop_sch_tx(struct rtw89_dev *rtwdev, u8 mac_idx,
               u32 *tx_en, enum rtw89_sch_tx_sel sel)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;

    return chip->ops->stop_sch_tx(rtwdev, mac_idx, tx_en, sel);
}

static inline
int rtw89_mac_cfg_ppdu_status(struct rtw89_dev *rtwdev, u8 mac_idx, bool enable)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;

    return mac->cfg_ppdu_status(rtwdev, mac_idx, enable);
}

static inline
void rtw89_phy_set_txpwr_byrate(struct rtw89_dev *rtwdev,
                const struct rtw89_chan *chan,
                enum rtw89_phy_idx phy_idx)
{
    const struct rtw89_phy_gen_def *phy = rtwdev->chip->phy_def;

    phy->set_txpwr_byrate(rtwdev, chan, phy_idx);
}

static inline
void rtw89_phy_set_txpwr_limit(struct rtw89_dev *rtwdev,
                   const struct rtw89_chan *chan,
                   enum rtw89_phy_idx phy_idx)
{
    const struct rtw89_phy_gen_def *phy = rtwdev->chip->phy_def;

    phy->set_txpwr_limit(rtwdev, chan, phy_idx);
}

static inline
void rtw89_phy_set_txpwr_limit_ru(struct rtw89_dev *rtwdev,
                  const struct rtw89_chan *chan,
                  enum rtw89_phy_idx phy_idx)
{
    const struct rtw89_phy_gen_def *phy = rtwdev->chip->phy_def;

    phy->set_txpwr_limit_ru(rtwdev, chan, phy_idx);
}

static inline
void rtw89_phy_set_txpwr_offset(struct rtw89_dev *rtwdev,
                const struct rtw89_chan *chan,
                enum rtw89_phy_idx phy_idx)
{
    const struct rtw89_phy_gen_def *phy = rtwdev->chip->phy_def;

    phy->set_txpwr_offset(rtwdev, chan, phy_idx);
}

static inline
enum rtw89_phy_bb_gain_band rtw89_subband_to_bb_gain_band(enum rtw89_subband subband)
{
    switch (subband) {
    default:
    case RTW89_CH_2G:
        return RTW89_BB_GAIN_BAND_2G;
    case RTW89_CH_5G_BAND_1:
        return RTW89_BB_GAIN_BAND_5G_L;
    case RTW89_CH_5G_BAND_3:
        return RTW89_BB_GAIN_BAND_5G_M;
    case RTW89_CH_5G_BAND_4:
        return RTW89_BB_GAIN_BAND_5G_H;
    case RTW89_CH_6G_BAND_IDX0:
    case RTW89_CH_6G_BAND_IDX1:
        return RTW89_BB_GAIN_BAND_6G_L;
    case RTW89_CH_6G_BAND_IDX2:
    case RTW89_CH_6G_BAND_IDX3:
        return RTW89_BB_GAIN_BAND_6G_M;
    case RTW89_CH_6G_BAND_IDX4:
    case RTW89_CH_6G_BAND_IDX5:
        return RTW89_BB_GAIN_BAND_6G_H;
    case RTW89_CH_6G_BAND_IDX6:
    case RTW89_CH_6G_BAND_IDX7:
        return RTW89_BB_GAIN_BAND_6G_UH;
    }
}

static inline
enum rtw89_gain_offset rtw89_subband_to_gain_offset_band_of_ofdm(enum rtw89_subband subband)
{
    switch (subband) {
    default:
    case RTW89_CH_2G:
        return RTW89_GAIN_OFFSET_2G_OFDM;
    case RTW89_CH_5G_BAND_1:
        return RTW89_GAIN_OFFSET_5G_LOW;
    case RTW89_CH_5G_BAND_3:
        return RTW89_GAIN_OFFSET_5G_MID;
    case RTW89_CH_5G_BAND_4:
        return RTW89_GAIN_OFFSET_5G_HIGH;
    case RTW89_CH_6G_BAND_IDX0:
        return RTW89_GAIN_OFFSET_6G_L0;
    case RTW89_CH_6G_BAND_IDX1:
        return RTW89_GAIN_OFFSET_6G_L1;
    case RTW89_CH_6G_BAND_IDX2:
        return RTW89_GAIN_OFFSET_6G_M0;
    case RTW89_CH_6G_BAND_IDX3:
        return RTW89_GAIN_OFFSET_6G_M1;
    case RTW89_CH_6G_BAND_IDX4:
        return RTW89_GAIN_OFFSET_6G_H0;
    case RTW89_CH_6G_BAND_IDX5:
        return RTW89_GAIN_OFFSET_6G_H1;
    case RTW89_CH_6G_BAND_IDX6:
        return RTW89_GAIN_OFFSET_6G_UH0;
    case RTW89_CH_6G_BAND_IDX7:
        return RTW89_GAIN_OFFSET_6G_UH1;
    }
}

static inline void rtw89_chip_init_txpwr_unit(struct rtw89_dev *rtwdev,
                          enum rtw89_phy_idx phy_idx)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;

    if (chip->ops->init_txpwr_unit)
        chip->ops->init_txpwr_unit(rtwdev, phy_idx);
}

static inline int rtw89_mac_txpwr_write32(struct rtw89_dev *rtwdev,
                      enum rtw89_phy_idx phy_idx,
                      u32 reg_base, u32 val)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    u32 cr;

    if (!mac->get_txpwr_cr(rtwdev, phy_idx, reg_base, &cr))
        return -EINVAL;

    rtw89_write32(rtwdev, cr, val);
    return 0;
}

static inline int rtw89_mac_txpwr_write32_mask(struct rtw89_dev *rtwdev,
                           enum rtw89_phy_idx phy_idx,
                           u32 reg_base, u32 mask, u32 val)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    u32 cr;

    if (!mac->get_txpwr_cr(rtwdev, phy_idx, reg_base, &cr))
        return -EINVAL;

    rtw89_write32_mask(rtwdev, cr, mask, val);
    return 0;
}

static inline void rtw89_phy_preinit_rf_nctl(struct rtw89_dev *rtwdev)
{
    const struct rtw89_phy_gen_def *phy = rtwdev->chip->phy_def;

    phy->preinit_rf_nctl(rtwdev);
}

static inline u32 rtw89_phy_read32(struct rtw89_dev *rtwdev, u32 addr)
{
    const struct rtw89_phy_gen_def *phy = rtwdev->chip->phy_def;

    return rtw89_read32(rtwdev, addr + phy->cr_base);
}

static inline u32 rtw89_phy_read32_mask(struct rtw89_dev *rtwdev,
                    u32 addr, u32 mask)
{
    const struct rtw89_phy_gen_def *phy = rtwdev->chip->phy_def;

    return rtw89_read32_mask(rtwdev, addr + phy->cr_base, mask);
}

static inline void rtw89_phy_write32(struct rtw89_dev *rtwdev,
                     u32 addr, u32 data)
{
    const struct rtw89_phy_gen_def *phy = rtwdev->chip->phy_def;

    rtw89_write32(rtwdev, addr + phy->cr_base, data);
}

static inline void rtw89_phy_write32_clr(struct rtw89_dev *rtwdev,
                     u32 addr, u32 bits)
{
    const struct rtw89_phy_gen_def *phy = rtwdev->chip->phy_def;

    rtw89_write32_clr(rtwdev, addr + phy->cr_base, bits);
}

static inline void rtw89_phy_write32_mask(struct rtw89_dev *rtwdev,
                      u32 addr, u32 mask, u32 data)
{
    const struct rtw89_phy_gen_def *phy = rtwdev->chip->phy_def;

    rtw89_write32_mask(rtwdev, addr + phy->cr_base, mask, data);
}

static inline void rtw89_phy_write32_set(struct rtw89_dev *rtwdev,
                     u32 addr, u32 bits)
{
    const struct rtw89_phy_gen_def *phy = rtwdev->chip->phy_def;

    rtw89_write32_set(rtwdev, addr + phy->cr_base, bits);
}

static inline void FWCMD_SET_ADDR_ADDR_MASK(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 2, value, GENMASK(13, 8));
}

static inline void FWCMD_SET_ADDR_AID12(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 9, value, GENMASK(11, 0));
}

static inline void FWCMD_SET_ADDR_BB_SEL(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 2, value, BIT(7));
}

static inline void FWCMD_SET_ADDR_BCN_HIT_COND(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 2, value, GENMASK(4, 3));
}

static inline void FWCMD_SET_ADDR_BSSID_BB_SEL(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 13, value, BIT(1));
}

static inline void FWCMD_SET_ADDR_BSSID_BSSID0(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 13, value, GENMASK(23, 16));
}

static inline void FWCMD_SET_ADDR_BSSID_BSSID1(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 13, value, GENMASK(31, 24));
}

static inline void FWCMD_SET_ADDR_BSSID_BSSID2(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 14, value, GENMASK(7, 0));
}

static inline void FWCMD_SET_ADDR_BSSID_BSSID3(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 14, value, GENMASK(15, 8));
}

static inline void FWCMD_SET_ADDR_BSSID_BSSID4(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 14, value, GENMASK(23, 16));
}

static inline void FWCMD_SET_ADDR_BSSID_BSSID5(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 14, value, GENMASK(31, 24));
}

static inline void FWCMD_SET_ADDR_BSSID_BSS_COLOR(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 13, value, GENMASK(13, 8));
}

static inline void FWCMD_SET_ADDR_BSSID_CAM_IDX(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 3, value, GENMASK(5, 0));
}

static inline void FWCMD_SET_ADDR_BSSID_IDX(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 12, value, GENMASK(7, 0));
}

static inline void FWCMD_SET_ADDR_BSSID_LEN(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 12, value, GENMASK(23, 16));
}

static inline void FWCMD_SET_ADDR_BSSID_MASK(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 13, value, GENMASK(7, 2));
}

static inline void FWCMD_SET_ADDR_BSSID_OFFSET(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 12, value, GENMASK(15, 8));
}

static inline void FWCMD_SET_ADDR_BSSID_VALID(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 13, value, BIT(0));
}

static inline void FWCMD_SET_ADDR_FRM_TGT_IND(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 8, value, GENMASK(29, 27));
}

static inline void FWCMD_SET_ADDR_HIT_RULE(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 2, value, GENMASK(6, 5));
}

static inline void FWCMD_SET_ADDR_IDX(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 1, value, GENMASK(7, 0));
}

static inline void FWCMD_SET_ADDR_LEN(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 1, value, GENMASK(23, 16));
}

static inline void FWCMD_SET_ADDR_LSIG_TXOP(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 8, value, BIT(15));
}

static inline void FWCMD_SET_ADDR_MACID(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 8, value, GENMASK(7, 0));
}

static inline void FWCMD_SET_ADDR_MASK_SEL(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 2, value, GENMASK(15, 14));
}

static inline void FWCMD_SET_ADDR_NET_TYPE(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 2, value, GENMASK(2, 1));
}

static inline void FWCMD_SET_ADDR_OFFSET(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 1, value, GENMASK(15, 8));
}

static inline void FWCMD_SET_ADDR_PORT_INT(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 8, value, GENMASK(10, 8));
}

static inline void FWCMD_SET_ADDR_SEC_ENT0(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 10, value, GENMASK(15, 8));
}

static inline void FWCMD_SET_ADDR_SEC_ENT0_KEYID(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 9, value, GENMASK(19, 18));
}

static inline void FWCMD_SET_ADDR_SEC_ENT1(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 10, value, GENMASK(23, 16));
}

static inline void FWCMD_SET_ADDR_SEC_ENT1_KEYID(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 9, value, GENMASK(21, 20));
}

static inline void FWCMD_SET_ADDR_SEC_ENT2(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 10, value, GENMASK(31, 24));
}

static inline void FWCMD_SET_ADDR_SEC_ENT2_KEYID(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 9, value, GENMASK(23, 22));
}

static inline void FWCMD_SET_ADDR_SEC_ENT3(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 11, value, GENMASK(7, 0));
}

static inline void FWCMD_SET_ADDR_SEC_ENT3_KEYID(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 9, value, GENMASK(25, 24));
}

static inline void FWCMD_SET_ADDR_SEC_ENT4(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 11, value, GENMASK(15, 8));
}

static inline void FWCMD_SET_ADDR_SEC_ENT4_KEYID(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 9, value, GENMASK(27, 26));
}

static inline void FWCMD_SET_ADDR_SEC_ENT5(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 11, value, GENMASK(23, 16));
}

static inline void FWCMD_SET_ADDR_SEC_ENT5_KEYID(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 9, value, GENMASK(29, 28));
}

static inline void FWCMD_SET_ADDR_SEC_ENT6(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 11, value, GENMASK(31, 24));
}

static inline void FWCMD_SET_ADDR_SEC_ENT6_KEYID(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 9, value, GENMASK(31, 30));
}

static inline void FWCMD_SET_ADDR_SEC_ENT_MODE(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 9, value, GENMASK(17, 16));
}

static inline void FWCMD_SET_ADDR_SEC_ENT_VALID(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 10, value, GENMASK(7, 0));
}

static inline void FWCMD_SET_ADDR_SMA0(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 4, value, GENMASK(7, 0));
}

static inline void FWCMD_SET_ADDR_SMA1(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 4, value, GENMASK(15, 8));
}

static inline void FWCMD_SET_ADDR_SMA2(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 4, value, GENMASK(23, 16));
}

static inline void FWCMD_SET_ADDR_SMA3(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 4, value, GENMASK(31, 24));
}

static inline void FWCMD_SET_ADDR_SMA4(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 5, value, GENMASK(7, 0));
}

static inline void FWCMD_SET_ADDR_SMA5(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 5, value, GENMASK(15, 8));
}

static inline void FWCMD_SET_ADDR_SMA_HASH(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 2, value, GENMASK(23, 16));
}

static inline void FWCMD_SET_ADDR_TF_TRS(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 8, value, BIT(14));
}

static inline void FWCMD_SET_ADDR_TGT_IND(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 8, value, GENMASK(26, 24));
}

static inline void FWCMD_SET_ADDR_TMA0(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 5, value, GENMASK(23, 16));
}

static inline void FWCMD_SET_ADDR_TMA1(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 5, value, GENMASK(31, 24));
}

static inline void FWCMD_SET_ADDR_TMA2(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 6, value, GENMASK(7, 0));
}

static inline void FWCMD_SET_ADDR_TMA3(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 6, value, GENMASK(15, 8));
}

static inline void FWCMD_SET_ADDR_TMA4(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 6, value, GENMASK(23, 16));
}

static inline void FWCMD_SET_ADDR_TMA5(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 6, value, GENMASK(31, 24));
}

static inline void FWCMD_SET_ADDR_TMA_HASH(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 2, value, GENMASK(31, 24));
}

static inline void FWCMD_SET_ADDR_TSF_SYNC(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 8, value, GENMASK(13, 11));
}

static inline void FWCMD_SET_ADDR_VALID(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 2, value, BIT(0));
}

static inline void FWCMD_SET_ADDR_WAPI(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 9, value, BIT(15));
}

static inline void FWCMD_SET_ADDR_WOL_MAGIC(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 9, value, BIT(14));
}

static inline void FWCMD_SET_ADDR_WOL_PATTERN(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 9, value, BIT(12));
}

static inline void FWCMD_SET_ADDR_WOL_UC(void *cmd, u32 value)
{
    le32p_replace_bits((__le32 *)(cmd) + 9, value, BIT(13));
}

static inline void SET_CMC_TBL_ANTSEL_A(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 6, val, BIT(28));
    le32p_replace_bits((__le32 *)(table) + 14, SET_CMC_TBL_MASK_ANTSEL_A,
               BIT(28));
}

static inline void SET_CMC_TBL_ANTSEL_B(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 6, val, BIT(29));
    le32p_replace_bits((__le32 *)(table) + 14, SET_CMC_TBL_MASK_ANTSEL_B,
               BIT(29));
}

static inline void SET_CMC_TBL_ANTSEL_C(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 6, val, BIT(30));
    le32p_replace_bits((__le32 *)(table) + 14, SET_CMC_TBL_MASK_ANTSEL_C,
               BIT(30));
}

static inline void SET_CMC_TBL_ANTSEL_D(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 6, val, BIT(31));
    le32p_replace_bits((__le32 *)(table) + 14, SET_CMC_TBL_MASK_ANTSEL_D,
               BIT(31));
}

static inline void SET_CMC_TBL_BSR_QUEUE_SIZE_FORMAT(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 6, val, BIT(13));
    le32p_replace_bits((__le32 *)(table) + 14, SET_CMC_TBL_MASK_BSR_QUEUE_SIZE_FORMAT,
               BIT(13));
}

static inline void SET_CMC_TBL_DATA_DCM(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 5, val, BIT(12));
    le32p_replace_bits((__le32 *)(table) + 13, SET_CMC_TBL_MASK_DATA_DCM,
               BIT(12));
}

static inline void SET_CMC_TBL_DATA_TXCNT_LMT_SEL(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 3, val, BIT(6));
    le32p_replace_bits((__le32 *)(table) + 11, SET_CMC_TBL_MASK_DATA_TXCNT_LMT_SEL,
               BIT(6));
}

static inline void SET_CMC_TBL_DISDATAFB(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 1, val, BIT(26));
    le32p_replace_bits((__le32 *)(table) + 9, SET_CMC_TBL_MASK_DISDATAFB,
               BIT(26));
}

static inline void SET_CMC_TBL_DISRTSFB(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 1, val, BIT(25));
    le32p_replace_bits((__le32 *)(table) + 9, SET_CMC_TBL_MASK_DISRTSFB,
               BIT(25));
}

static inline void SET_CMC_TBL_DOPPLER_CTRL(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 7, val, GENMASK(19, 18));
    le32p_replace_bits((__le32 *)(table) + 15, SET_CMC_TBL_MASK_DOPPLER_CTRL,
               GENMASK(19, 18));
}

static inline void SET_CMC_TBL_MULTI_PORT_ID(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 5, val, GENMASK(2, 0));
    le32p_replace_bits((__le32 *)(table) + 13, SET_CMC_TBL_MASK_MULTI_PORT_ID,
               GENMASK(2, 0));
}

static inline void SET_CMC_TBL_NOMINAL_PKT_PADDING(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 7, val, GENMASK(21, 20));
    le32p_replace_bits((__le32 *)(table) + 15, SET_CMC_TBL_MASK_NOMINAL_PKT_PADDING,
               GENMASK(21, 20));
}

static inline void SET_CMC_TBL_NOMINAL_PKT_PADDING160(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 8, val, GENMASK(29, 28));
    le32p_replace_bits((__le32 *)(table) + 16, SET_CMC_TBL_MASK_NOMINAL_PKT_PADDING,
               GENMASK(29, 28));
}

static inline void SET_CMC_TBL_NOMINAL_PKT_PADDING160_V1(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 7, val, GENMASK(7, 6));
    le32p_replace_bits((__le32 *)(table) + 15, SET_CMC_TBL_MASK_NOMINAL_PKT_PADDING,
               GENMASK(7, 6));
}

static inline void SET_CMC_TBL_NOMINAL_PKT_PADDING40(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 7, val, GENMASK(23, 22));
    le32p_replace_bits((__le32 *)(table) + 15, SET_CMC_TBL_MASK_NOMINAL_PKT_PADDING,
               GENMASK(23, 22));
}

static inline void SET_CMC_TBL_NOMINAL_PKT_PADDING40_V1(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 7, val, GENMASK(3, 2));
    le32p_replace_bits((__le32 *)(table) + 15, SET_CMC_TBL_MASK_NOMINAL_PKT_PADDING,
               GENMASK(3, 2));
}

static inline void SET_CMC_TBL_NOMINAL_PKT_PADDING80(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 7, val, GENMASK(31, 30));
    le32p_replace_bits((__le32 *)(table) + 15, SET_CMC_TBL_MASK_NOMINAL_PKT_PADDING,
               GENMASK(31, 30));
}

static inline void SET_CMC_TBL_NOMINAL_PKT_PADDING80_V1(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 7, val, GENMASK(5, 4));
    le32p_replace_bits((__le32 *)(table) + 15, SET_CMC_TBL_MASK_NOMINAL_PKT_PADDING,
               GENMASK(5, 4));
}

static inline void SET_CMC_TBL_NOMINAL_PKT_PADDING_V1(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 7, val, GENMASK(1, 0));
    le32p_replace_bits((__le32 *)(table) + 15, SET_CMC_TBL_MASK_NOMINAL_PKT_PADDING,
               GENMASK(1, 0));
}

static inline void SET_CMC_TBL_NTX_PATH_EN(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 6, val, GENMASK(19, 16));
    le32p_replace_bits((__le32 *)(table) + 14, SET_CMC_TBL_MASK_NTX_PATH_EN,
               GENMASK(19, 16));
}

static inline void SET_CMC_TBL_PATH_MAP_A(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 6, val, GENMASK(21, 20));
    le32p_replace_bits((__le32 *)(table) + 14, SET_CMC_TBL_MASK_PATH_MAP_A,
               GENMASK(21, 20));
}

static inline void SET_CMC_TBL_PATH_MAP_B(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 6, val, GENMASK(23, 22));
    le32p_replace_bits((__le32 *)(table) + 14, SET_CMC_TBL_MASK_PATH_MAP_B,
               GENMASK(23, 22));
}

static inline void SET_CMC_TBL_PATH_MAP_C(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 6, val, GENMASK(25, 24));
    le32p_replace_bits((__le32 *)(table) + 14, SET_CMC_TBL_MASK_PATH_MAP_C,
               GENMASK(25, 24));
}

static inline void SET_CMC_TBL_PATH_MAP_D(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 6, val, GENMASK(27, 26));
    le32p_replace_bits((__le32 *)(table) + 14, SET_CMC_TBL_MASK_PATH_MAP_D,
               GENMASK(27, 26));
}

static inline void SET_CMC_TBL_RTS_RTY_LOWEST_RATE(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 2, val, GENMASK(31, 28));
    le32p_replace_bits((__le32 *)(table) + 10, SET_CMC_TBL_MASK_RTS_RTY_LOWEST_RATE,
               GENMASK(31, 28));
}

static inline void SET_CMC_TBL_RTS_TXCNT_LMT_SEL(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 2, val, BIT(11));
    le32p_replace_bits((__le32 *)(table) + 10, SET_CMC_TBL_MASK_RTS_TXCNT_LMT_SEL,
               BIT(11));
}

static inline void SET_CMC_TBL_TXPWR_MODE(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 5, val, GENMASK(11, 9));
    le32p_replace_bits((__le32 *)(table) + 13, SET_CMC_TBL_MASK_TXPWR_MODE,
               GENMASK(11, 9));
}

static inline void SET_CMC_TBL_TXPWR_TOLERENCE(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 7, val, GENMASK(27, 24));
    le32p_replace_bits((__le32 *)(table) + 15, SET_CMC_TBL_MASK_TXPWR_TOLERENCE,
               GENMASK(27, 24));
}

static inline void SET_CMC_TBL_ULDL(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 7, val, BIT(17));
    le32p_replace_bits((__le32 *)(table) + 15, SET_CMC_TBL_MASK_ULDL,
               BIT(17));
}

static inline void SET_CTRL_INFO_MACID(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 0, val, GENMASK(6, 0));
}

static inline void SET_CTRL_INFO_OPERATION(void *table, u32 val)
{
    le32p_replace_bits((__le32 *)(table) + 0, val, BIT(7));
}

static inline void SET_FWROLE_MAINTAIN_MACID(void *h2c, u32 val)
{
    le32p_replace_bits((__le32 *)h2c, val, GENMASK(7, 0));
}

static inline void SET_FWROLE_MAINTAIN_SELF_ROLE(void *h2c, u32 val)
{
    le32p_replace_bits((__le32 *)h2c, val, GENMASK(9, 8));
}

static inline void SET_FWROLE_MAINTAIN_UPD_MODE(void *h2c, u32 val)
{
    le32p_replace_bits((__le32 *)h2c, val, GENMASK(12, 10));
}

static inline void SET_FWROLE_MAINTAIN_WIFI_ROLE(void *h2c, u32 val)
{
    le32p_replace_bits((__le32 *)h2c, val, GENMASK(16, 13));
}

static inline void SET_LOG_CFG_COMP(void *h2c, u32 val)
{
    le32p_replace_bits((__le32 *)(h2c) + 1, val, GENMASK(31, 0));
}

static inline void SET_LOG_CFG_COMP_EXT(void *h2c, u32 val)
{
    le32p_replace_bits((__le32 *)(h2c) + 2, val, GENMASK(31, 0));
}

static inline void SET_LOG_CFG_LEVEL(void *h2c, u32 val)
{
    le32p_replace_bits((__le32 *)h2c, val, GENMASK(7, 0));
}

static inline void SET_LOG_CFG_PATH(void *h2c, u32 val)
{
    le32p_replace_bits((__le32 *)h2c, val, GENMASK(15, 8));
}

static inline
int rtw89_mac_check_mac_en(struct rtw89_dev *rtwdev, u8 band,
               enum rtw89_mac_hwmod_sel sel)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;

    return mac->check_mac_en(rtwdev, band, sel);
}

static inline
int rtw89_mac_read_xtal_si(struct rtw89_dev *rtwdev, u8 offset, u8 *val)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;

    return mac->read_xtal_si(rtwdev, offset, val);
}

static inline
u32 rtw89_mac_reg_by_idx(struct rtw89_dev *rtwdev, u32 reg_base, u8 band)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;

    return band == 0 ? reg_base : (reg_base + mac->band1_offset);
}

static inline
int rtw89_mac_write_xtal_si(struct rtw89_dev *rtwdev, u8 offset, u8 val, u8 mask)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;

    return mac->write_xtal_si(rtwdev, offset, val, mask);
}

static inline
u32 rtw89_mac_reg_by_port(struct rtw89_dev *rtwdev, u32 base, u8 port, u8 mac_idx)
{
    return rtw89_mac_reg_by_idx(rtwdev, base + port * 0x40, mac_idx);
}

static inline u32
rtw89_read32_port(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif, u32 base)
{
    u32 reg;

    reg = rtw89_mac_reg_by_port(rtwdev, base, rtwvif->port, rtwvif->mac_idx);
    return rtw89_read32(rtwdev, reg);
}

static inline u32
rtw89_read32_port_mask(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif,
               u32 base, u32 mask)
{
    u32 reg;

    reg = rtw89_mac_reg_by_port(rtwdev, base, rtwvif->port, rtwvif->mac_idx);
    return rtw89_read32_mask(rtwdev, reg, mask);
}

static inline void
rtw89_write32_port(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif, u32 base,
           u32 data)
{
    u32 reg;

    reg = rtw89_mac_reg_by_port(rtwdev, base, rtwvif->port, rtwvif->mac_idx);
    rtw89_write32(rtwdev, reg, data);
}

static inline void
rtw89_write32_port_mask(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif,
            u32 base, u32 mask, u32 data)
{
    u32 reg;

    reg = rtw89_mac_reg_by_port(rtwdev, base, rtwvif->port, rtwvif->mac_idx);
    rtw89_write32_mask(rtwdev, reg, mask, data);
}

static inline void
rtw89_write32_port_set(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif,
               u32 base, u32 bit)
{
    u32 reg;

    reg = rtw89_mac_reg_by_port(rtwdev, base, rtwvif->port, rtwvif->mac_idx);
    rtw89_write32_set(rtwdev, reg, bit);
}

static inline void
rtw89_write32_port_clr(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif,
               u32 base, u32 bit)
{
    u32 reg;

    reg = rtw89_mac_reg_by_port(rtwdev, base, rtwvif->port, rtwvif->mac_idx);
    rtw89_write32_clr(rtwdev, reg, bit);
}

static inline void
rtw89_write16_port_mask(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif,
            u32 base, u32 mask, u16 data)
{
    u32 reg;

    reg = rtw89_mac_reg_by_port(rtwdev, base, rtwvif->port, rtwvif->mac_idx);
    rtw89_write16_mask(rtwdev, reg, mask, data);
}

static inline void
rtw89_write16_port_clr(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif,
               u32 base, u16 bit)
{
    u32 reg;

    reg = rtw89_mac_reg_by_port(rtwdev, base, rtwvif->port, rtwvif->mac_idx);
    rtw89_write16_clr(rtwdev, reg, bit);
}

static inline void rtw89_mac_ctrl_hci_dma_trx(struct rtw89_dev *rtwdev,
                          bool enable)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;

    if (enable)
        rtw89_write32_set(rtwdev, chip->hci_func_en_addr,
                  B_AX_HCI_TXDMA_EN | B_AX_HCI_RXDMA_EN);
    else
        rtw89_write32_clr(rtwdev, chip->hci_func_en_addr,
                  B_AX_HCI_TXDMA_EN | B_AX_HCI_RXDMA_EN);
}

static inline int rtw89_chip_enable_bb_rf(struct rtw89_dev *rtwdev)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;

    return chip->ops->enable_bb_rf(rtwdev);
}

static inline void rtw89_chip_bb_sethw(struct rtw89_dev *rtwdev)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;

    if (chip->ops->bb_sethw)
        chip->ops->bb_sethw(rtwdev);
}

static inline void rtw89_chip_cfg_txrx_path(struct rtw89_dev *rtwdev)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;

    if (chip->ops->cfg_txrx_path)
        chip->ops->cfg_txrx_path(rtwdev);
}

static inline void rtw89_chip_power_trim(struct rtw89_dev *rtwdev)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;

    if (chip->ops->power_trim)
        chip->ops->power_trim(rtwdev);
}

static inline void rtw89_chip_set_txpwr_ctrl(struct rtw89_dev *rtwdev)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;

    if (chip->ops->set_txpwr_ctrl)
        chip->ops->set_txpwr_ctrl(rtwdev,  RTW89_PHY_0);
}

static inline void rtw89_chip_rfk_init(struct rtw89_dev *rtwdev)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;

    if (chip->ops->rfk_init)
        chip->ops->rfk_init(rtwdev);
}

static inline
int rtw89_mac_cfg_plt(struct rtw89_dev *rtwdev, struct rtw89_mac_ax_plt *plt)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;

    return mac->cfg_plt(rtwdev, plt);
}

static inline
void rtw8852bx_btc_set_wl_pri(struct rtw89_dev *rtwdev, u8 map, bool state)
{
    rtw8852bx_info.btc_set_wl_pri(rtwdev, map, state);
}

static inline
void rtw8852bx_btc_init_cfg(struct rtw89_dev *rtwdev)
{
    rtw8852bx_info.btc_init_cfg(rtwdev);
}

static inline u8 rtw89_btc_phymap(struct rtw89_dev *rtwdev,
                  enum rtw89_phy_idx phy_idx,
                  enum rtw89_rf_path_bit paths,
                  enum rtw89_chanctx_idx chanctx_idx)
{
    const struct rtw89_chan *chan = rtw89_chan_get(rtwdev, chanctx_idx);
    u8 phy_map;

    phy_map = FIELD_PREP(BTC_RFK_PATH_MAP, paths) |
          FIELD_PREP(BTC_RFK_PHY_MAP, BIT(phy_idx)) |
          FIELD_PREP(BTC_RFK_BAND_MAP, chan->band_type);

    return phy_map;
}

static inline u8 rtw89_core_get_qsel(struct rtw89_dev *rtwdev, u8 tid)
{
    switch (tid) {
    default:
        rtw89_warn(rtwdev, "Should use tag 1d: %d\n", tid);
        fallthrough;
    case 0:
    case 3:
        return RTW89_TX_QSEL_BE_0;
    case 1:
    case 2:
        return RTW89_TX_QSEL_BK_0;
    case 4:
    case 5:
        return RTW89_TX_QSEL_VI_0;
    case 6:
    case 7:
        return RTW89_TX_QSEL_VO_0;
    }
}

static inline u8 rtw89_core_get_tid_indicate(struct rtw89_dev *rtwdev, u8 tid)
{
    switch (tid) {
    case 3:
    case 2:
    case 5:
    case 7:
        return 1;
    default:
        rtw89_warn(rtwdev, "Should use tag 1d: %d\n", tid);
        fallthrough;
    case 0:
    case 1:
    case 4:
    case 6:
        return 0;
    }
}


#endif /* NYRF_RTW89_INLINE_H */
