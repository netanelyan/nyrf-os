/* The baseband and the radio, from the MAC's side: their registers (the
 * radio's through the baseband's serial interface or directly), the
 * tables that set them up, transmit power, and the baseband's start.
 *
 * Linux's phy.c (v6.12), the AX generation's paths for the RTL8852B:
 * register access; the tables, with their conditional headlines picked by
 * RFE type and chip version (rtw89_phy_sel_headline), the radio's sent to
 * the firmware as well (rtw89_phy_config_rf_reg_v1); the baseband gain
 * tables; the NCTL engine the calibrations use; transmit power by rate,
 * its offsets and limits, the limits being the world-wide domain's alone
 * (table.c has that column only; Linux picks the country's column and
 * falls back to it) and no SAR limit; the crystal's initial trim; which
 * PHY status reports the baseband writes; the gain's and EDCCA's initial
 * set-up; and the calibration tables' interpreter (rtw89_rfk_parser).
 *
 * What runs from Linux's rtw89_phy_dm_init() is rtw89_phy_dm_init_nyrf()
 * below: the same calls less the dynamic mechanisms this driver does not
 * run (environment monitoring, dynamic gain, frequency offset and rate
 * tracking, antenna diversity, uplink trigger-based tracking). The
 * thermal meter's average, for DPK's tracking, is kept as Linux keeps it.
 *
 * Copyright(c) 2019-2020  Realtek Corporation
 *
 * Dual-licensed GPL-2.0 OR BSD-3-Clause by Realtek; used here under the
 * BSD-3-Clause terms, whose text is in rtw89.h. */

#include "core.h"

u32 rtw89_phy0_phy1_offset(struct rtw89_dev *rtwdev, u32 addr)
{
    const struct rtw89_phy_gen_def *phy = rtwdev->chip->phy_def;

    return phy->phy0_phy1_offset(rtwdev, addr);
}

u8 rtw89_phy_get_txsc(struct rtw89_dev *rtwdev,
              const struct rtw89_chan *chan,
              enum rtw89_bandwidth dbw)
{
    enum rtw89_bandwidth cbw = chan->band_width;
    u8 pri_ch = chan->primary_channel;
    u8 central_ch = chan->channel;
    u8 txsc_idx = 0;
    u8 tmp = 0;

    if (cbw == dbw || cbw == RTW89_CHANNEL_WIDTH_20)
        return txsc_idx;

    switch (cbw) {
    case RTW89_CHANNEL_WIDTH_40:
        txsc_idx = pri_ch > central_ch ? 1 : 2;
        break;
    case RTW89_CHANNEL_WIDTH_80:
        if (dbw == RTW89_CHANNEL_WIDTH_20) {
            if (pri_ch > central_ch)
                txsc_idx = (pri_ch - central_ch) >> 1;
            else
                txsc_idx = ((central_ch - pri_ch) >> 1) + 1;
        } else {
            txsc_idx = pri_ch > central_ch ? 9 : 10;
        }
        break;
    case RTW89_CHANNEL_WIDTH_160:
        if (pri_ch > central_ch)
            tmp = (pri_ch - central_ch) >> 1;
        else
            tmp = ((central_ch - pri_ch) >> 1) + 1;

        if (dbw == RTW89_CHANNEL_WIDTH_20) {
            txsc_idx = tmp;
        } else if (dbw == RTW89_CHANNEL_WIDTH_40) {
            if (tmp == 1 || tmp == 3)
                txsc_idx = 9;
            else if (tmp == 5 || tmp == 7)
                txsc_idx = 11;
            else if (tmp == 2 || tmp == 4)
                txsc_idx = 10;
            else if (tmp == 6 || tmp == 8)
                txsc_idx = 12;
            else
                return 0xff;
        } else {
            txsc_idx = pri_ch > central_ch ? 13 : 14;
        }
        break;
    case RTW89_CHANNEL_WIDTH_80_80:
        if (dbw == RTW89_CHANNEL_WIDTH_20) {
            if (pri_ch > central_ch)
                txsc_idx = (10 - (pri_ch - central_ch)) >> 1;
            else
                txsc_idx = ((central_ch - pri_ch) >> 1) + 5;
        } else if (dbw == RTW89_CHANNEL_WIDTH_40) {
            txsc_idx = pri_ch > central_ch ? 10 : 12;
        } else {
            txsc_idx = 14;
        }
        break;
    default:
        break;
    }

    return txsc_idx;
}

static bool rtw89_phy_check_swsi_busy(struct rtw89_dev *rtwdev)
{
    return !!rtw89_phy_read32_mask(rtwdev, R_SWSI_V1, B_SWSI_W_BUSY_V1) ||
           !!rtw89_phy_read32_mask(rtwdev, R_SWSI_V1, B_SWSI_R_BUSY_V1);
}

u32 rtw89_phy_read_rf(struct rtw89_dev *rtwdev, enum rtw89_rf_path rf_path,
              u32 addr, u32 mask)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    const u32 *base_addr = chip->rf_base_addr;
    u32 val, direct_addr;

    if (rf_path >= rtwdev->chip->rf_path_num) {
        rtw89_err(rtwdev, "unsupported rf path (%d)\n", rf_path);
        return INV_RF_DATA;
    }

    addr &= 0xff;
    direct_addr = base_addr[rf_path] + (addr << 2);
    mask &= RFREG_MASK;

    val = rtw89_phy_read32_mask(rtwdev, direct_addr, mask);

    return val;
}

static u32 rtw89_phy_read_rf_a(struct rtw89_dev *rtwdev,
                   enum rtw89_rf_path rf_path, u32 addr, u32 mask)
{
    bool busy;
    bool done;
    u32 val;
    int ret;

    ret = read_poll_timeout_atomic(rtw89_phy_check_swsi_busy, busy, !busy,
                       1, 30, false, rtwdev);
    if (ret) {
        rtw89_err(rtwdev, "read rf busy swsi\n");
        return INV_RF_DATA;
    }

    mask &= RFREG_MASK;

    val = FIELD_PREP(B_SWSI_READ_ADDR_PATH_V1, rf_path) |
          FIELD_PREP(B_SWSI_READ_ADDR_ADDR_V1, addr);
    rtw89_phy_write32_mask(rtwdev, R_SWSI_READ_ADDR_V1, B_SWSI_READ_ADDR_V1, val);
    udelay(2);

    ret = read_poll_timeout_atomic(rtw89_phy_read32_mask, done, done, 1,
                       30, false, rtwdev, R_SWSI_V1,
                       B_SWSI_R_DATA_DONE_V1);
    if (ret) {
        rtw89_err(rtwdev, "read swsi busy\n");
        return INV_RF_DATA;
    }

    return rtw89_phy_read32_mask(rtwdev, R_SWSI_V1, mask);
}

u32 rtw89_phy_read_rf_v1(struct rtw89_dev *rtwdev, enum rtw89_rf_path rf_path,
             u32 addr, u32 mask)
{
    bool ad_sel = FIELD_GET(RTW89_RF_ADDR_ADSEL_MASK, addr);

    if (rf_path >= rtwdev->chip->rf_path_num) {
        rtw89_err(rtwdev, "unsupported rf path (%d)\n", rf_path);
        return INV_RF_DATA;
    }

    if (ad_sel)
        return rtw89_phy_read_rf(rtwdev, rf_path, addr, mask);
    else
        return rtw89_phy_read_rf_a(rtwdev, rf_path, addr, mask);
}

bool rtw89_phy_write_rf(struct rtw89_dev *rtwdev, enum rtw89_rf_path rf_path,
            u32 addr, u32 mask, u32 data)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    const u32 *base_addr = chip->rf_base_addr;
    u32 direct_addr;

    if (rf_path >= rtwdev->chip->rf_path_num) {
        rtw89_err(rtwdev, "unsupported rf path (%d)\n", rf_path);
        return false;
    }

    addr &= 0xff;
    direct_addr = base_addr[rf_path] + (addr << 2);
    mask &= RFREG_MASK;

    rtw89_phy_write32_mask(rtwdev, direct_addr, mask, data);

    /* delay to ensure writing properly */
    udelay(1);

    return true;
}

static bool rtw89_phy_write_rf_a(struct rtw89_dev *rtwdev,
                 enum rtw89_rf_path rf_path, u32 addr, u32 mask,
                 u32 data)
{
    u8 bit_shift;
    u32 val;
    bool busy, b_msk_en = false;
    int ret;

    ret = read_poll_timeout_atomic(rtw89_phy_check_swsi_busy, busy, !busy,
                       1, 30, false, rtwdev);
    if (ret) {
        rtw89_err(rtwdev, "write rf busy swsi\n");
        return false;
    }

    data &= RFREG_MASK;
    mask &= RFREG_MASK;

    if (mask != RFREG_MASK) {
        b_msk_en = true;
        rtw89_phy_write32_mask(rtwdev, R_SWSI_BIT_MASK_V1, RFREG_MASK,
                       mask);
        bit_shift = __ffs(mask);
        data = (data << bit_shift) & RFREG_MASK;
    }

    val = FIELD_PREP(B_SWSI_DATA_BIT_MASK_EN_V1, b_msk_en) |
          FIELD_PREP(B_SWSI_DATA_PATH_V1, rf_path) |
          FIELD_PREP(B_SWSI_DATA_ADDR_V1, addr) |
          FIELD_PREP(B_SWSI_DATA_VAL_V1, data);

    rtw89_phy_write32_mask(rtwdev, R_SWSI_DATA_V1, MASKDWORD, val);

    return true;
}

bool rtw89_phy_write_rf_v1(struct rtw89_dev *rtwdev, enum rtw89_rf_path rf_path,
               u32 addr, u32 mask, u32 data)
{
    bool ad_sel = FIELD_GET(RTW89_RF_ADDR_ADSEL_MASK, addr);

    if (rf_path >= rtwdev->chip->rf_path_num) {
        rtw89_err(rtwdev, "unsupported rf path (%d)\n", rf_path);
        return false;
    }

    if (ad_sel)
        return rtw89_phy_write_rf(rtwdev, rf_path, addr, mask, data);
    else
        return rtw89_phy_write_rf_a(rtwdev, rf_path, addr, mask, data);
}

static void rtw89_phy_bb_reset(struct rtw89_dev *rtwdev,
                   enum rtw89_phy_idx phy_idx)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;

    chip->ops->bb_reset(rtwdev, phy_idx);
}

static void rtw89_phy_config_bb_reg(struct rtw89_dev *rtwdev,
                    const struct rtw89_reg2_def *reg,
                    enum rtw89_rf_path rf_path,
                    void *extra_data)
{
    u32 addr;

    if (reg->addr == 0xfe) {
        mdelay(50);
    } else if (reg->addr == 0xfd) {
        mdelay(5);
    } else if (reg->addr == 0xfc) {
        mdelay(1);
    } else if (reg->addr == 0xfb) {
        udelay(50);
    } else if (reg->addr == 0xfa) {
        udelay(5);
    } else if (reg->addr == 0xf9) {
        udelay(1);
    } else if (reg->data == BYPASS_CR_DATA) {
        rtw89_debug(rtwdev, RTW89_DBG_PHY_TRACK, "Bypass CR 0x%x\n", reg->addr);
    } else {
        addr = reg->addr;

        if ((uintptr_t)extra_data == RTW89_PHY_1)
            addr += rtw89_phy0_phy1_offset(rtwdev, reg->addr);

        rtw89_phy_write32(rtwdev, addr, reg->data);
    }
}

union rtw89_phy_bb_gain_arg {
    u32 addr;
    struct {
        union {
            u8 type;
            struct {
                u8 rxsc_start:4;
                u8 bw:4;
            };
        };
        u8 path;
        u8 gain_band;
        u8 cfg_type;
    };
} __packed;
static void
rtw89_phy_cfg_bb_gain_error(struct rtw89_dev *rtwdev,
                union rtw89_phy_bb_gain_arg arg, u32 data)
{
    struct rtw89_phy_bb_gain_info *gain = &rtwdev->bb_gain.ax;
    u8 type = arg.type;
    u8 path = arg.path;
    u8 gband = arg.gain_band;
    int i;

    switch (type) {
    case 0:
        for (i = 0; i < 4; i++, data >>= 8)
            gain->lna_gain[gband][path][i] = data & 0xff;
        break;
    case 1:
        for (i = 4; i < 7; i++, data >>= 8)
            gain->lna_gain[gband][path][i] = data & 0xff;
        break;
    case 2:
        for (i = 0; i < 2; i++, data >>= 8)
            gain->tia_gain[gband][path][i] = data & 0xff;
        break;
    default:
        rtw89_warn(rtwdev,
               "bb gain error {0x%x:0x%x} with unknown type: %d\n",
               arg.addr, data, type);
        break;
    }
}

enum rtw89_phy_bb_rxsc_start_idx {
    RTW89_BB_RXSC_START_IDX_FULL = 0,
    RTW89_BB_RXSC_START_IDX_20 = 1,
    RTW89_BB_RXSC_START_IDX_20_1 = 5,
    RTW89_BB_RXSC_START_IDX_40 = 9,
    RTW89_BB_RXSC_START_IDX_80 = 13,
};
static void
rtw89_phy_cfg_bb_rpl_ofst(struct rtw89_dev *rtwdev,
              union rtw89_phy_bb_gain_arg arg, u32 data)
{
    struct rtw89_phy_bb_gain_info *gain = &rtwdev->bb_gain.ax;
    u8 rxsc_start = arg.rxsc_start;
    u8 bw = arg.bw;
    u8 path = arg.path;
    u8 gband = arg.gain_band;
    u8 rxsc;
    s8 ofst;
    int i;

    switch (bw) {
    case RTW89_CHANNEL_WIDTH_20:
        gain->rpl_ofst_20[gband][path] = (s8)data;
        break;
    case RTW89_CHANNEL_WIDTH_40:
        if (rxsc_start == RTW89_BB_RXSC_START_IDX_FULL) {
            gain->rpl_ofst_40[gband][path][0] = (s8)data;
        } else if (rxsc_start == RTW89_BB_RXSC_START_IDX_20) {
            for (i = 0; i < 2; i++, data >>= 8) {
                rxsc = RTW89_BB_RXSC_START_IDX_20 + i;
                ofst = (s8)(data & 0xff);
                gain->rpl_ofst_40[gband][path][rxsc] = ofst;
            }
        }
        break;
    case RTW89_CHANNEL_WIDTH_80:
        if (rxsc_start == RTW89_BB_RXSC_START_IDX_FULL) {
            gain->rpl_ofst_80[gband][path][0] = (s8)data;
        } else if (rxsc_start == RTW89_BB_RXSC_START_IDX_20) {
            for (i = 0; i < 4; i++, data >>= 8) {
                rxsc = RTW89_BB_RXSC_START_IDX_20 + i;
                ofst = (s8)(data & 0xff);
                gain->rpl_ofst_80[gband][path][rxsc] = ofst;
            }
        } else if (rxsc_start == RTW89_BB_RXSC_START_IDX_40) {
            for (i = 0; i < 2; i++, data >>= 8) {
                rxsc = RTW89_BB_RXSC_START_IDX_40 + i;
                ofst = (s8)(data & 0xff);
                gain->rpl_ofst_80[gband][path][rxsc] = ofst;
            }
        }
        break;
    case RTW89_CHANNEL_WIDTH_160:
        if (rxsc_start == RTW89_BB_RXSC_START_IDX_FULL) {
            gain->rpl_ofst_160[gband][path][0] = (s8)data;
        } else if (rxsc_start == RTW89_BB_RXSC_START_IDX_20) {
            for (i = 0; i < 4; i++, data >>= 8) {
                rxsc = RTW89_BB_RXSC_START_IDX_20 + i;
                ofst = (s8)(data & 0xff);
                gain->rpl_ofst_160[gband][path][rxsc] = ofst;
            }
        } else if (rxsc_start == RTW89_BB_RXSC_START_IDX_20_1) {
            for (i = 0; i < 4; i++, data >>= 8) {
                rxsc = RTW89_BB_RXSC_START_IDX_20_1 + i;
                ofst = (s8)(data & 0xff);
                gain->rpl_ofst_160[gband][path][rxsc] = ofst;
            }
        } else if (rxsc_start == RTW89_BB_RXSC_START_IDX_40) {
            for (i = 0; i < 4; i++, data >>= 8) {
                rxsc = RTW89_BB_RXSC_START_IDX_40 + i;
                ofst = (s8)(data & 0xff);
                gain->rpl_ofst_160[gband][path][rxsc] = ofst;
            }
        } else if (rxsc_start == RTW89_BB_RXSC_START_IDX_80) {
            for (i = 0; i < 2; i++, data >>= 8) {
                rxsc = RTW89_BB_RXSC_START_IDX_80 + i;
                ofst = (s8)(data & 0xff);
                gain->rpl_ofst_160[gband][path][rxsc] = ofst;
            }
        }
        break;
    default:
        rtw89_warn(rtwdev,
               "bb rpl ofst {0x%x:0x%x} with unknown bw: %d\n",
               arg.addr, data, bw);
        break;
    }
}

static void
rtw89_phy_cfg_bb_gain_bypass(struct rtw89_dev *rtwdev,
                 union rtw89_phy_bb_gain_arg arg, u32 data)
{
    struct rtw89_phy_bb_gain_info *gain = &rtwdev->bb_gain.ax;
    u8 type = arg.type;
    u8 path = arg.path;
    u8 gband = arg.gain_band;
    int i;

    switch (type) {
    case 0:
        for (i = 0; i < 4; i++, data >>= 8)
            gain->lna_gain_bypass[gband][path][i] = data & 0xff;
        break;
    case 1:
        for (i = 4; i < 7; i++, data >>= 8)
            gain->lna_gain_bypass[gband][path][i] = data & 0xff;
        break;
    default:
        rtw89_warn(rtwdev,
               "bb gain bypass {0x%x:0x%x} with unknown type: %d\n",
               arg.addr, data, type);
        break;
    }
}

static void
rtw89_phy_cfg_bb_gain_op1db(struct rtw89_dev *rtwdev,
                union rtw89_phy_bb_gain_arg arg, u32 data)
{
    struct rtw89_phy_bb_gain_info *gain = &rtwdev->bb_gain.ax;
    u8 type = arg.type;
    u8 path = arg.path;
    u8 gband = arg.gain_band;
    int i;

    switch (type) {
    case 0:
        for (i = 0; i < 4; i++, data >>= 8)
            gain->lna_op1db[gband][path][i] = data & 0xff;
        break;
    case 1:
        for (i = 4; i < 7; i++, data >>= 8)
            gain->lna_op1db[gband][path][i] = data & 0xff;
        break;
    case 2:
        for (i = 0; i < 4; i++, data >>= 8)
            gain->tia_lna_op1db[gband][path][i] = data & 0xff;
        break;
    case 3:
        for (i = 4; i < 8; i++, data >>= 8)
            gain->tia_lna_op1db[gband][path][i] = data & 0xff;
        break;
    default:
        rtw89_warn(rtwdev,
               "bb gain op1db {0x%x:0x%x} with unknown type: %d\n",
               arg.addr, data, type);
        break;
    }
}

static void rtw89_phy_config_bb_gain_ax(struct rtw89_dev *rtwdev,
                    const struct rtw89_reg2_def *reg,
                    enum rtw89_rf_path rf_path,
                    void *extra_data)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    union rtw89_phy_bb_gain_arg arg = { .addr = reg->addr };
    struct rtw89_efuse *efuse = &rtwdev->efuse;

    if (arg.gain_band >= RTW89_BB_GAIN_BAND_NR)
        return;

    if (arg.path >= chip->rf_path_num)
        return;

    if (arg.addr >= 0xf9 && arg.addr <= 0xfe) {
        rtw89_warn(rtwdev, "bb gain table with flow ctrl\n");
        return;
    }

    switch (arg.cfg_type) {
    case 0:
        rtw89_phy_cfg_bb_gain_error(rtwdev, arg, reg->data);
        break;
    case 1:
        rtw89_phy_cfg_bb_rpl_ofst(rtwdev, arg, reg->data);
        break;
    case 2:
        rtw89_phy_cfg_bb_gain_bypass(rtwdev, arg, reg->data);
        break;
    case 3:
        rtw89_phy_cfg_bb_gain_op1db(rtwdev, arg, reg->data);
        break;
    case 4:
        /* This cfg_type is only used by rfe_type >= 50 with eFEM */
        if (efuse->rfe_type < 50)
            break;
        fallthrough;
    default:
        rtw89_warn(rtwdev,
               "bb gain {0x%x:0x%x} with unknown cfg type: %d\n",
               arg.addr, reg->data, arg.cfg_type);
        break;
    }
}

static void
rtw89_phy_cofig_rf_reg_store(struct rtw89_dev *rtwdev,
                 const struct rtw89_reg2_def *reg,
                 enum rtw89_rf_path rf_path,
                 struct rtw89_fw_h2c_rf_reg_info *info)
{
    u16 idx = info->curr_idx % RTW89_H2C_RF_PAGE_SIZE;
    u8 page = info->curr_idx / RTW89_H2C_RF_PAGE_SIZE;

    if (page >= RTW89_H2C_RF_PAGE_NUM) {
        rtw89_warn(rtwdev, "RF parameters exceed size. path=%d, idx=%d",
               rf_path, info->curr_idx);
        return;
    }

    info->rtw89_phy_config_rf_h2c[page][idx] =
        cpu_to_le32((reg->addr << 20) | reg->data);
    info->curr_idx++;
}

static int rtw89_phy_config_rf_reg_fw(struct rtw89_dev *rtwdev,
                      struct rtw89_fw_h2c_rf_reg_info *info)
{
    u16 remain = info->curr_idx;
    u16 len = 0;
    u8 i;
    int ret = 0;

    if (remain > RTW89_H2C_RF_PAGE_NUM * RTW89_H2C_RF_PAGE_SIZE) {
        rtw89_warn(rtwdev,
               "rf reg h2c total len %d larger than %d\n",
               remain, RTW89_H2C_RF_PAGE_NUM * RTW89_H2C_RF_PAGE_SIZE);
        ret = -EINVAL;
        goto out;
    }

    for (i = 0; i < RTW89_H2C_RF_PAGE_NUM && remain; i++, remain -= len) {
        len = remain > RTW89_H2C_RF_PAGE_SIZE ? RTW89_H2C_RF_PAGE_SIZE : remain;
        ret = rtw89_fw_h2c_rf_reg(rtwdev, info, len * 4, i);
        if (ret)
            goto out;
    }
out:
    info->curr_idx = 0;

    return ret;
}

static bool rtw89_chip_rf_v1(struct rtw89_dev *rtwdev)
{
    return rtwdev->chip->ops->write_rf == rtw89_phy_write_rf_v1;
}

static void rtw89_phy_config_rf_reg_noio(struct rtw89_dev *rtwdev,
                     const struct rtw89_reg2_def *reg,
                     enum rtw89_rf_path rf_path,
                     void *extra_data)
{
    u32 addr = reg->addr;

    if (addr == 0xfe || addr == 0xfd || addr == 0xfc || addr == 0xfb ||
        addr == 0xfa || addr == 0xf9)
        return;

    if (rtw89_chip_rf_v1(rtwdev) && addr < 0x100)
        return;

    rtw89_phy_cofig_rf_reg_store(rtwdev, reg, rf_path,
                     (struct rtw89_fw_h2c_rf_reg_info *)extra_data);
}

static void rtw89_phy_config_rf_reg(struct rtw89_dev *rtwdev,
                    const struct rtw89_reg2_def *reg,
                    enum rtw89_rf_path rf_path,
                    void *extra_data)
{
    if (reg->addr == 0xfe) {
        mdelay(50);
    } else if (reg->addr == 0xfd) {
        mdelay(5);
    } else if (reg->addr == 0xfc) {
        mdelay(1);
    } else if (reg->addr == 0xfb) {
        udelay(50);
    } else if (reg->addr == 0xfa) {
        udelay(5);
    } else if (reg->addr == 0xf9) {
        udelay(1);
    } else {
        rtw89_write_rf(rtwdev, rf_path, reg->addr, 0xfffff, reg->data);
        rtw89_phy_cofig_rf_reg_store(rtwdev, reg, rf_path,
                         (struct rtw89_fw_h2c_rf_reg_info *)extra_data);
    }
}

void rtw89_phy_config_rf_reg_v1(struct rtw89_dev *rtwdev,
                const struct rtw89_reg2_def *reg,
                enum rtw89_rf_path rf_path,
                void *extra_data)
{
    rtw89_write_rf(rtwdev, rf_path, reg->addr, RFREG_MASK, reg->data);

    if (reg->addr < 0x100)
        return;

    rtw89_phy_cofig_rf_reg_store(rtwdev, reg, rf_path,
                     (struct rtw89_fw_h2c_rf_reg_info *)extra_data);
}

static int rtw89_phy_sel_headline(struct rtw89_dev *rtwdev,
                  const struct rtw89_phy_table *table,
                  u32 *headline_size, u32 *headline_idx,
                  u8 rfe, u8 cv)
{
    const struct rtw89_reg2_def *reg;
    u32 headline;
    u32 compare, target;
    u8 rfe_para, cv_para;
    u8 cv_max = 0;
    bool case_matched = false;
    u32 i;

    for (i = 0; i < table->n_regs; i++) {
        reg = &table->regs[i];
        headline = get_phy_headline(reg->addr);
        if (headline != PHY_HEADLINE_VALID)
            break;
    }
    *headline_size = i;
    if (*headline_size == 0)
        return 0;

    /* case 1: RFE match, CV match */
    compare = get_phy_compare(rfe, cv);
    for (i = 0; i < *headline_size; i++) {
        reg = &table->regs[i];
        target = get_phy_target(reg->addr);
        if (target == compare) {
            *headline_idx = i;
            return 0;
        }
    }

    /* case 2: RFE match, CV don't care */
    compare = get_phy_compare(rfe, PHY_COND_DONT_CARE);
    for (i = 0; i < *headline_size; i++) {
        reg = &table->regs[i];
        target = get_phy_target(reg->addr);
        if (target == compare) {
            *headline_idx = i;
            return 0;
        }
    }

    /* case 3: RFE match, CV max in table */
    for (i = 0; i < *headline_size; i++) {
        reg = &table->regs[i];
        rfe_para = get_phy_cond_rfe(reg->addr);
        cv_para = get_phy_cond_cv(reg->addr);
        if (rfe_para == rfe) {
            if (cv_para >= cv_max) {
                cv_max = cv_para;
                *headline_idx = i;
                case_matched = true;
            }
        }
    }

    if (case_matched)
        return 0;

    /* case 4: RFE don't care, CV max in table */
    for (i = 0; i < *headline_size; i++) {
        reg = &table->regs[i];
        rfe_para = get_phy_cond_rfe(reg->addr);
        cv_para = get_phy_cond_cv(reg->addr);
        if (rfe_para == PHY_COND_DONT_CARE) {
            if (cv_para >= cv_max) {
                cv_max = cv_para;
                *headline_idx = i;
                case_matched = true;
            }
        }
    }

    if (case_matched)
        return 0;

    return -EINVAL;
}

static void rtw89_phy_init_reg(struct rtw89_dev *rtwdev,
                   const struct rtw89_phy_table *table,
                   void (*config)(struct rtw89_dev *rtwdev,
                          const struct rtw89_reg2_def *reg,
                          enum rtw89_rf_path rf_path,
                          void *data),
                   void *extra_data)
{
    const struct rtw89_reg2_def *reg;
    enum rtw89_rf_path rf_path = table->rf_path;
    u8 rfe = rtwdev->efuse.rfe_type;
    u8 cv = rtwdev->hal.cv;
    u32 i;
    u32 headline_size = 0, headline_idx = 0;
    u32 target = 0, cfg_target;
    u8 cond;
    bool is_matched = true;
    bool target_found = false;
    int ret;

    ret = rtw89_phy_sel_headline(rtwdev, table, &headline_size,
                     &headline_idx, rfe, cv);
    if (ret) {
        rtw89_err(rtwdev, "invalid PHY package: %d/%d\n", rfe, cv);
        return;
    }

    cfg_target = get_phy_target(table->regs[headline_idx].addr);
    for (i = headline_size; i < table->n_regs; i++) {
        reg = &table->regs[i];
        cond = get_phy_cond(reg->addr);
        switch (cond) {
        case PHY_COND_BRANCH_IF:
        case PHY_COND_BRANCH_ELIF:
            target = get_phy_target(reg->addr);
            break;
        case PHY_COND_BRANCH_ELSE:
            is_matched = false;
            if (!target_found) {
                rtw89_warn(rtwdev, "failed to load CR %x/%x\n",
                       reg->addr, reg->data);
                return;
            }
            break;
        case PHY_COND_BRANCH_END:
            is_matched = true;
            target_found = false;
            break;
        case PHY_COND_CHECK:
            if (target_found) {
                is_matched = false;
                break;
            }

            if (target == cfg_target) {
                is_matched = true;
                target_found = true;
            } else {
                is_matched = false;
                target_found = false;
            }
            break;
        default:
            if (is_matched)
                config(rtwdev, reg, rf_path, extra_data);
            break;
        }
    }
}

/* The tables come from table.c: Linux takes them from the firmware file's
 * "elements" when it has them, which the 8852B's file does not. */
void rtw89_phy_init_bb_reg(struct rtw89_dev *rtwdev)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    const struct rtw89_phy_table *bb_table;
    const struct rtw89_phy_table *bb_gain_table;

    bb_table = chip->bb_table;
    rtw89_phy_init_reg(rtwdev, bb_table, rtw89_phy_config_bb_reg, NULL);
    if (rtwdev->dbcc_en)
        rtw89_phy_init_reg(rtwdev, bb_table, rtw89_phy_config_bb_reg,
                   (void *)RTW89_PHY_1);
    rtw89_chip_init_txpwr_unit(rtwdev, RTW89_PHY_0);

    bb_gain_table = chip->bb_gain_table;
    if (bb_gain_table)
        rtw89_phy_init_reg(rtwdev, bb_gain_table,
                   chip->phy_def->config_bb_gain, NULL);
    rtw89_phy_bb_reset(rtwdev, RTW89_PHY_0);
}

void rtw89_phy_init_rf_reg(struct rtw89_dev *rtwdev, bool noio)
{
    void (*config)(struct rtw89_dev *rtwdev, const struct rtw89_reg2_def *reg,
               enum rtw89_rf_path rf_path, void *data);
    const struct rtw89_chip_info *chip = rtwdev->chip;
    const struct rtw89_phy_table *rf_table;
    struct rtw89_fw_h2c_rf_reg_info *rf_reg_info;
    u8 path;

    rf_reg_info = kzalloc(sizeof(*rf_reg_info), GFP_KERNEL);
    if (!rf_reg_info)
        return;

    for (path = RF_PATH_A; path < chip->rf_path_num; path++) {
        rf_table = chip->rf_table[path];
        rf_reg_info->rf_path = rf_table->rf_path;
        if (noio)
            config = rtw89_phy_config_rf_reg_noio;
        else
            config = rf_table->config ? rf_table->config :
                 rtw89_phy_config_rf_reg;
        rtw89_phy_init_reg(rtwdev, rf_table, config, (void *)rf_reg_info);
        if (rtw89_phy_config_rf_reg_fw(rtwdev, rf_reg_info))
            rtw89_warn(rtwdev, "rf path %d reg h2c config failed\n",
                   rf_reg_info->rf_path);
    }
    kfree(rf_reg_info);
}

static u32 rtw89_phy_nctl_poll(struct rtw89_dev *rtwdev)
{
    rtw89_phy_write32(rtwdev, 0x8080, 0x4);
    udelay(1);
    return rtw89_phy_read32(rtwdev, 0x8080);
}

static void rtw89_phy_preinit_rf_nctl_ax(struct rtw89_dev *rtwdev)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    u32 val;
    int ret;

    /* IQK/DPK clock & reset */
    rtw89_phy_write32_set(rtwdev, R_IOQ_IQK_DPK, 0x3);
    rtw89_phy_write32_set(rtwdev, R_GNT_BT_WGT_EN, 0x1);
    rtw89_phy_write32_set(rtwdev, R_P0_PATH_RST, 0x8000000);
    if (chip->chip_id != RTL8851B)
        rtw89_phy_write32_set(rtwdev, R_P1_PATH_RST, 0x8000000);
    if (chip->chip_id == RTL8852B || chip->chip_id == RTL8852BT)
        rtw89_phy_write32_set(rtwdev, R_IOQ_IQK_DPK, 0x2);

    /* check 0x8080 */
    rtw89_phy_write32(rtwdev, R_NCTL_CFG, 0x8);

    ret = read_poll_timeout(rtw89_phy_nctl_poll, val, val == 0x4, 10,
                1000, false, rtwdev);
    if (ret)
        rtw89_err(rtwdev, "failed to poll nctl block\n");
}

static void rtw89_phy_init_rf_nctl(struct rtw89_dev *rtwdev)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    const struct rtw89_phy_table *nctl_table;

    rtw89_phy_preinit_rf_nctl(rtwdev);

    nctl_table = chip->nctl_table;
    rtw89_phy_init_reg(rtwdev, nctl_table, rtw89_phy_config_bb_reg, NULL);

    if (chip->nctl_post_table)
        rtw89_rfk_parser(rtwdev, chip->nctl_post_table);
}

static u32 rtw89_phy0_phy1_offset_ax(struct rtw89_dev *rtwdev, u32 addr)
{
    u32 phy_page = addr >> 8;
    u32 ofst = 0;

    switch (phy_page) {
    case 0x6:
    case 0x7:
    case 0x8:
    case 0x9:
    case 0xa:
    case 0xb:
    case 0xc:
    case 0xd:
    case 0x19:
    case 0x1a:
    case 0x1b:
        ofst = 0x2000;
        break;
    default:
        /* warning case */
        ofst = 0;
        break;
    }

    if (phy_page >= 0x40 && phy_page <= 0x4f)
        ofst = 0x2000;

    return ofst;
}

u32 rtw89_phy_read32_idx(struct rtw89_dev *rtwdev, u32 addr, u32 mask,
             enum rtw89_phy_idx phy_idx)
{
    if (rtwdev->dbcc_en && phy_idx == RTW89_PHY_1)
        addr += rtw89_phy0_phy1_offset(rtwdev, addr);
    return rtw89_phy_read32_mask(rtwdev, addr, mask);
}

void rtw89_phy_write32_idx(struct rtw89_dev *rtwdev, u32 addr, u32 mask,
               u32 data, enum rtw89_phy_idx phy_idx)
{
    if (rtwdev->dbcc_en && phy_idx == RTW89_PHY_1)
        addr += rtw89_phy0_phy1_offset(rtwdev, addr);
    rtw89_phy_write32_mask(rtwdev, addr, mask, data);
}

void rtw89_phy_set_phy_regs(struct rtw89_dev *rtwdev, u32 addr, u32 mask,
                u32 val)
{
    rtw89_phy_write32_idx(rtwdev, addr, mask, val, RTW89_PHY_0);

    if (!rtwdev->dbcc_en)
        return;

    rtw89_phy_write32_idx(rtwdev, addr, mask, val, RTW89_PHY_1);
}

void rtw89_phy_write_reg3_tbl(struct rtw89_dev *rtwdev,
                  const struct rtw89_phy_reg3_tbl *tbl)
{
    const struct rtw89_reg3_def *reg3;
    int i;

    for (i = 0; i < tbl->size; i++) {
        reg3 = &tbl->reg3[i];
        rtw89_phy_write32_mask(rtwdev, reg3->addr, reg3->mask, reg3->data);
    }
}

static const u8 rtw89_rs_idx_num_ax[] = {
    [RTW89_RS_CCK] = RTW89_RATE_CCK_NUM,
    [RTW89_RS_OFDM] = RTW89_RATE_OFDM_NUM,
    [RTW89_RS_MCS] = RTW89_RATE_MCS_NUM_AX,
    [RTW89_RS_HEDCM] = RTW89_RATE_HEDCM_NUM,
    [RTW89_RS_OFFSET] = RTW89_RATE_OFFSET_NUM_AX,
};

static const u8 rtw89_rs_nss_num_ax[] = {
    [RTW89_RS_CCK] = 1,
    [RTW89_RS_OFDM] = 1,
    [RTW89_RS_MCS] = RTW89_NSS_NUM,
    [RTW89_RS_HEDCM] = RTW89_NSS_HEDCM_NUM,
    [RTW89_RS_OFFSET] = 1,
};
s8 *rtw89_phy_raw_byr_seek(struct rtw89_dev *rtwdev,
               struct rtw89_txpwr_byrate *head,
               const struct rtw89_rate_desc *desc)
{
    switch (desc->rs) {
    case RTW89_RS_CCK:
        return &head->cck[desc->idx];
    case RTW89_RS_OFDM:
        return &head->ofdm[desc->idx];
    case RTW89_RS_MCS:
        return &head->mcs[desc->ofdma][desc->nss][desc->idx];
    case RTW89_RS_HEDCM:
        return &head->hedcm[desc->ofdma][desc->nss][desc->idx];
    case RTW89_RS_OFFSET:
        return &head->offset[desc->idx];
    default:
        rtw89_warn(rtwdev, "unrecognized byr rs: %d\n", desc->rs);
        return &head->trap;
    }
}

void rtw89_phy_load_txpwr_byrate(struct rtw89_dev *rtwdev,
                 const struct rtw89_txpwr_table *tbl)
{
    const struct rtw89_txpwr_byrate_cfg *cfg = tbl->data;
    const struct rtw89_txpwr_byrate_cfg *end = cfg + tbl->size;
    struct rtw89_txpwr_byrate *byr_head;
    struct rtw89_rate_desc desc = {};
    s8 *byr;
    u32 data;
    u8 i;

    for (; cfg < end; cfg++) {
        byr_head = &rtwdev->byr[cfg->band][0];
        desc.rs = cfg->rs;
        desc.nss = cfg->nss;
        data = cfg->data;

        for (i = 0; i < cfg->len; i++, data >>= 8) {
            desc.idx = cfg->shf + i;
            byr = rtw89_phy_raw_byr_seek(rtwdev, byr_head, &desc);
            *byr = data & 0xff;
        }
    }
}

static s8 rtw89_phy_txpwr_rf_to_mac(struct rtw89_dev *rtwdev, s8 txpwr_rf)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;

    return txpwr_rf >> (chip->txpwr_factor_rf - chip->txpwr_factor_mac);
}

s8 rtw89_phy_txpwr_dbm_to_mac(struct rtw89_dev *rtwdev, s8 dbm)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;

    return clamp_t(s16, dbm << chip->txpwr_factor_mac, -64, 63);
}

static s8 rtw89_phy_txpwr_dbm_without_tolerance(s8 dbm)
{
    const u8 tssi_deviation_point = 0;
    const u8 tssi_max_deviation = 2;

    if (dbm <= tssi_deviation_point)
        dbm -= tssi_max_deviation;

    return dbm;
}

/* A transmit power envelope applies in 6 GHz alone, which this chip does
 * not have: no constraint, as Linux finds none outside 6 GHz. */
static s8 rtw89_phy_get_tpe_constraint(struct rtw89_dev *rtwdev, u8 band)
{
    s8 cstr = S8_MAX;

    (void)band;
    (void)rtw89_phy_txpwr_dbm_without_tolerance;

    return rtw89_phy_txpwr_dbm_to_mac(rtwdev, cstr);
}

s8 rtw89_phy_read_txpwr_byrate(struct rtw89_dev *rtwdev, u8 band, u8 bw,
                   const struct rtw89_rate_desc *rate_desc)
{
    struct rtw89_txpwr_byrate *byr_head;
    s8 *byr;

    if (rate_desc->rs == RTW89_RS_CCK)
        band = RTW89_BAND_2G;

    byr_head = &rtwdev->byr[band][bw];
    byr = rtw89_phy_raw_byr_seek(rtwdev, byr_head, rate_desc);

    return rtw89_phy_txpwr_rf_to_mac(rtwdev, *byr);
}

static u8 rtw89_channel_6g_to_idx(struct rtw89_dev *rtwdev, u8 channel_6g)
{
    switch (channel_6g) {
    case 1 ... 29:
        return (channel_6g - 1) / 2;
    case 33 ... 61:
        return (channel_6g - 3) / 2;
    case 65 ... 93:
        return (channel_6g - 5) / 2;
    case 97 ... 125:
        return (channel_6g - 7) / 2;
    case 129 ... 157:
        return (channel_6g - 9) / 2;
    case 161 ... 189:
        return (channel_6g - 11) / 2;
    case 193 ... 221:
        return (channel_6g - 13) / 2;
    case 225 ... 253:
        return (channel_6g - 15) / 2;
    default:
        rtw89_warn(rtwdev, "unknown 6g channel: %d\n", channel_6g);
        return 0;
    }
}

static u8 rtw89_channel_to_idx(struct rtw89_dev *rtwdev, u8 band, u8 channel)
{
    if (band == RTW89_BAND_6G)
        return rtw89_channel_6g_to_idx(rtwdev, channel);

    switch (channel) {
    case 1 ... 14:
        return channel - 1;
    case 36 ... 64:
        return (channel - 36) / 2;
    case 100 ... 144:
        return ((channel - 100) / 2) + 15;
    case 149 ... 177:
        return ((channel - 149) / 2) + 38;
    default:
        rtw89_warn(rtwdev, "unknown channel: %d\n", channel);
        return 0;
    }
}

/* The limit for a rate, with the regulatory domain fixed at world-wide:
 * the tables in table.c hold that domain's column alone (Linux reads the
 * country's column and falls back to this one when it is empty). No SAR
 * limit is configured, which Linux reports as RTW89_SAR_TXPWR_MAC_MAX. */
s8 rtw89_phy_read_txpwr_limit(struct rtw89_dev *rtwdev, u8 band,
                  u8 bw, u8 ntx, u8 rs, u8 bf, u8 ch)
{
    const struct rtw89_rfe_parms *rfe_parms = rtwdev->rfe_parms;
    const struct rtw89_txpwr_rule_2ghz *rule_2ghz = &rfe_parms->rule_2ghz;
    const struct rtw89_txpwr_rule_5ghz *rule_5ghz = &rfe_parms->rule_5ghz;
    u8 ch_idx = rtw89_channel_to_idx(rtwdev, band, ch);
    s8 lmt = 0, sar;
    s8 cstr;

    switch (band) {
    case RTW89_BAND_2G:
        lmt = (*rule_2ghz->lmt)[bw][ntx][rs][bf][ch_idx];
        break;
    case RTW89_BAND_5G:
        lmt = (*rule_5ghz->lmt)[bw][ntx][rs][bf][ch_idx];
        break;
    default:
        rtw89_warn(rtwdev, "unknown band type: %d\n", band);
        return 0;
    }

    lmt = rtw89_phy_txpwr_rf_to_mac(rtwdev, lmt);
    sar = RTW89_SAR_TXPWR_MAC_MAX;
    cstr = rtw89_phy_get_tpe_constraint(rtwdev, band);

    return min3(lmt, sar, cstr);
}

#define __fill_txpwr_limit_nonbf_bf(ptr, band, bw, ntx, rs, ch)  \
    do {        \
        u8 __i;       \
        for (__i = 0; __i < RTW89_BF_NUM; __i++)  \
            ptr[__i] = rtw89_phy_read_txpwr_limit(rtwdev, \
                                  band, \
                                  bw, ntx, \
                                  rs, __i, \
                                  (ch)); \
    } while (0)
static void rtw89_phy_fill_txpwr_limit_20m_ax(struct rtw89_dev *rtwdev,
                          struct rtw89_txpwr_limit_ax *lmt,
                          u8 band, u8 ntx, u8 ch)
{
    __fill_txpwr_limit_nonbf_bf(lmt->cck_20m, band, RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_CCK, ch);
    __fill_txpwr_limit_nonbf_bf(lmt->cck_40m, band, RTW89_CHANNEL_WIDTH_40,
                    ntx, RTW89_RS_CCK, ch);
    __fill_txpwr_limit_nonbf_bf(lmt->ofdm, band, RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_OFDM, ch);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_20m[0], band,
                    RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_MCS, ch);
}

static void rtw89_phy_fill_txpwr_limit_40m_ax(struct rtw89_dev *rtwdev,
                          struct rtw89_txpwr_limit_ax *lmt,
                          u8 band, u8 ntx, u8 ch, u8 pri_ch)
{
    __fill_txpwr_limit_nonbf_bf(lmt->cck_20m, band, RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_CCK, ch - 2);
    __fill_txpwr_limit_nonbf_bf(lmt->cck_40m, band, RTW89_CHANNEL_WIDTH_40,
                    ntx, RTW89_RS_CCK, ch);
    __fill_txpwr_limit_nonbf_bf(lmt->ofdm, band, RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_OFDM, pri_ch);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_20m[0], band,
                    RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_MCS, ch - 2);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_20m[1], band,
                    RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_MCS, ch + 2);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_40m[0], band,
                    RTW89_CHANNEL_WIDTH_40,
                    ntx, RTW89_RS_MCS, ch);
}

static void rtw89_phy_fill_txpwr_limit_80m_ax(struct rtw89_dev *rtwdev,
                          struct rtw89_txpwr_limit_ax *lmt,
                          u8 band, u8 ntx, u8 ch, u8 pri_ch)
{
    s8 val_0p5_n[RTW89_BF_NUM];
    s8 val_0p5_p[RTW89_BF_NUM];
    u8 i;

    __fill_txpwr_limit_nonbf_bf(lmt->ofdm, band, RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_OFDM, pri_ch);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_20m[0], band,
                    RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_MCS, ch - 6);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_20m[1], band,
                    RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_MCS, ch - 2);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_20m[2], band,
                    RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_MCS, ch + 2);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_20m[3], band,
                    RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_MCS, ch + 6);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_40m[0], band,
                    RTW89_CHANNEL_WIDTH_40,
                    ntx, RTW89_RS_MCS, ch - 4);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_40m[1], band,
                    RTW89_CHANNEL_WIDTH_40,
                    ntx, RTW89_RS_MCS, ch + 4);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_80m[0], band,
                    RTW89_CHANNEL_WIDTH_80,
                    ntx, RTW89_RS_MCS, ch);

    __fill_txpwr_limit_nonbf_bf(val_0p5_n, band, RTW89_CHANNEL_WIDTH_40,
                    ntx, RTW89_RS_MCS, ch - 4);
    __fill_txpwr_limit_nonbf_bf(val_0p5_p, band, RTW89_CHANNEL_WIDTH_40,
                    ntx, RTW89_RS_MCS, ch + 4);

    for (i = 0; i < RTW89_BF_NUM; i++)
        lmt->mcs_40m_0p5[i] = min_t(s8, val_0p5_n[i], val_0p5_p[i]);
}

static void rtw89_phy_fill_txpwr_limit_160m_ax(struct rtw89_dev *rtwdev,
                           struct rtw89_txpwr_limit_ax *lmt,
                           u8 band, u8 ntx, u8 ch, u8 pri_ch)
{
    s8 val_0p5_n[RTW89_BF_NUM];
    s8 val_0p5_p[RTW89_BF_NUM];
    s8 val_2p5_n[RTW89_BF_NUM];
    s8 val_2p5_p[RTW89_BF_NUM];
    u8 i;

    /* fill ofdm section */
    __fill_txpwr_limit_nonbf_bf(lmt->ofdm, band, RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_OFDM, pri_ch);

    /* fill mcs 20m section */
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_20m[0], band,
                    RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_MCS, ch - 14);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_20m[1], band,
                    RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_MCS, ch - 10);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_20m[2], band,
                    RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_MCS, ch - 6);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_20m[3], band,
                    RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_MCS, ch - 2);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_20m[4], band,
                    RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_MCS, ch + 2);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_20m[5], band,
                    RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_MCS, ch + 6);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_20m[6], band,
                    RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_MCS, ch + 10);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_20m[7], band,
                    RTW89_CHANNEL_WIDTH_20,
                    ntx, RTW89_RS_MCS, ch + 14);

    /* fill mcs 40m section */
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_40m[0], band,
                    RTW89_CHANNEL_WIDTH_40,
                    ntx, RTW89_RS_MCS, ch - 12);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_40m[1], band,
                    RTW89_CHANNEL_WIDTH_40,
                    ntx, RTW89_RS_MCS, ch - 4);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_40m[2], band,
                    RTW89_CHANNEL_WIDTH_40,
                    ntx, RTW89_RS_MCS, ch + 4);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_40m[3], band,
                    RTW89_CHANNEL_WIDTH_40,
                    ntx, RTW89_RS_MCS, ch + 12);

    /* fill mcs 80m section */
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_80m[0], band,
                    RTW89_CHANNEL_WIDTH_80,
                    ntx, RTW89_RS_MCS, ch - 8);
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_80m[1], band,
                    RTW89_CHANNEL_WIDTH_80,
                    ntx, RTW89_RS_MCS, ch + 8);

    /* fill mcs 160m section */
    __fill_txpwr_limit_nonbf_bf(lmt->mcs_160m, band,
                    RTW89_CHANNEL_WIDTH_160,
                    ntx, RTW89_RS_MCS, ch);

    /* fill mcs 40m 0p5 section */
    __fill_txpwr_limit_nonbf_bf(val_0p5_n, band, RTW89_CHANNEL_WIDTH_40,
                    ntx, RTW89_RS_MCS, ch - 4);
    __fill_txpwr_limit_nonbf_bf(val_0p5_p, band, RTW89_CHANNEL_WIDTH_40,
                    ntx, RTW89_RS_MCS, ch + 4);

    for (i = 0; i < RTW89_BF_NUM; i++)
        lmt->mcs_40m_0p5[i] = min_t(s8, val_0p5_n[i], val_0p5_p[i]);

    /* fill mcs 40m 2p5 section */
    __fill_txpwr_limit_nonbf_bf(val_2p5_n, band, RTW89_CHANNEL_WIDTH_40,
                    ntx, RTW89_RS_MCS, ch - 8);
    __fill_txpwr_limit_nonbf_bf(val_2p5_p, band, RTW89_CHANNEL_WIDTH_40,
                    ntx, RTW89_RS_MCS, ch + 8);

    for (i = 0; i < RTW89_BF_NUM; i++)
        lmt->mcs_40m_2p5[i] = min_t(s8, val_2p5_n[i], val_2p5_p[i]);
}

static
void rtw89_phy_fill_txpwr_limit_ax(struct rtw89_dev *rtwdev,
                   const struct rtw89_chan *chan,
                   struct rtw89_txpwr_limit_ax *lmt,
                   u8 ntx)
{
    u8 band = chan->band_type;
    u8 pri_ch = chan->primary_channel;
    u8 ch = chan->channel;
    u8 bw = chan->band_width;

    memset(lmt, 0, sizeof(*lmt));

    switch (bw) {
    case RTW89_CHANNEL_WIDTH_20:
        rtw89_phy_fill_txpwr_limit_20m_ax(rtwdev, lmt, band, ntx, ch);
        break;
    case RTW89_CHANNEL_WIDTH_40:
        rtw89_phy_fill_txpwr_limit_40m_ax(rtwdev, lmt, band, ntx, ch,
                          pri_ch);
        break;
    case RTW89_CHANNEL_WIDTH_80:
        rtw89_phy_fill_txpwr_limit_80m_ax(rtwdev, lmt, band, ntx, ch,
                          pri_ch);
        break;
    case RTW89_CHANNEL_WIDTH_160:
        rtw89_phy_fill_txpwr_limit_160m_ax(rtwdev, lmt, band, ntx, ch,
                           pri_ch);
        break;
    }
}

/* As rtw89_phy_read_txpwr_limit(), for the OFDMA resource units. */
s8 rtw89_phy_read_txpwr_limit_ru(struct rtw89_dev *rtwdev, u8 band,
                 u8 ru, u8 ntx, u8 ch)
{
    const struct rtw89_rfe_parms *rfe_parms = rtwdev->rfe_parms;
    const struct rtw89_txpwr_rule_2ghz *rule_2ghz = &rfe_parms->rule_2ghz;
    const struct rtw89_txpwr_rule_5ghz *rule_5ghz = &rfe_parms->rule_5ghz;
    u8 ch_idx = rtw89_channel_to_idx(rtwdev, band, ch);
    s8 lmt_ru = 0, sar;
    s8 cstr;

    switch (band) {
    case RTW89_BAND_2G:
        lmt_ru = (*rule_2ghz->lmt_ru)[ru][ntx][ch_idx];
        break;
    case RTW89_BAND_5G:
        lmt_ru = (*rule_5ghz->lmt_ru)[ru][ntx][ch_idx];
        break;
    default:
        rtw89_warn(rtwdev, "unknown band type: %d\n", band);
        return 0;
    }

    lmt_ru = rtw89_phy_txpwr_rf_to_mac(rtwdev, lmt_ru);
    sar = RTW89_SAR_TXPWR_MAC_MAX;
    cstr = rtw89_phy_get_tpe_constraint(rtwdev, band);

    return min3(lmt_ru, sar, cstr);
}

static void
rtw89_phy_fill_txpwr_limit_ru_20m_ax(struct rtw89_dev *rtwdev,
                     struct rtw89_txpwr_limit_ru_ax *lmt_ru,
                     u8 band, u8 ntx, u8 ch)
{
    lmt_ru->ru26[0] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                            RTW89_RU26,
                            ntx, ch);
    lmt_ru->ru52[0] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                            RTW89_RU52,
                            ntx, ch);
    lmt_ru->ru106[0] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                             RTW89_RU106,
                             ntx, ch);
}

static void
rtw89_phy_fill_txpwr_limit_ru_40m_ax(struct rtw89_dev *rtwdev,
                     struct rtw89_txpwr_limit_ru_ax *lmt_ru,
                     u8 band, u8 ntx, u8 ch)
{
    lmt_ru->ru26[0] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                            RTW89_RU26,
                            ntx, ch - 2);
    lmt_ru->ru26[1] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                            RTW89_RU26,
                            ntx, ch + 2);
    lmt_ru->ru52[0] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                            RTW89_RU52,
                            ntx, ch - 2);
    lmt_ru->ru52[1] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                            RTW89_RU52,
                            ntx, ch + 2);
    lmt_ru->ru106[0] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                             RTW89_RU106,
                             ntx, ch - 2);
    lmt_ru->ru106[1] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                             RTW89_RU106,
                             ntx, ch + 2);
}

static void
rtw89_phy_fill_txpwr_limit_ru_80m_ax(struct rtw89_dev *rtwdev,
                     struct rtw89_txpwr_limit_ru_ax *lmt_ru,
                     u8 band, u8 ntx, u8 ch)
{
    lmt_ru->ru26[0] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                            RTW89_RU26,
                            ntx, ch - 6);
    lmt_ru->ru26[1] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                            RTW89_RU26,
                            ntx, ch - 2);
    lmt_ru->ru26[2] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                            RTW89_RU26,
                            ntx, ch + 2);
    lmt_ru->ru26[3] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                            RTW89_RU26,
                            ntx, ch + 6);
    lmt_ru->ru52[0] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                            RTW89_RU52,
                            ntx, ch - 6);
    lmt_ru->ru52[1] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                            RTW89_RU52,
                            ntx, ch - 2);
    lmt_ru->ru52[2] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                            RTW89_RU52,
                            ntx, ch + 2);
    lmt_ru->ru52[3] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                            RTW89_RU52,
                            ntx, ch + 6);
    lmt_ru->ru106[0] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                             RTW89_RU106,
                             ntx, ch - 6);
    lmt_ru->ru106[1] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                             RTW89_RU106,
                             ntx, ch - 2);
    lmt_ru->ru106[2] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                             RTW89_RU106,
                             ntx, ch + 2);
    lmt_ru->ru106[3] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                             RTW89_RU106,
                             ntx, ch + 6);
}

static void
rtw89_phy_fill_txpwr_limit_ru_160m_ax(struct rtw89_dev *rtwdev,
                      struct rtw89_txpwr_limit_ru_ax *lmt_ru,
                      u8 band, u8 ntx, u8 ch)
{
    static const int ofst[] = { -14, -10, -6, -2, 2, 6, 10, 14 };
    int i;

    BUILD_BUG_ON(ARRAY_SIZE(ofst) != RTW89_RU_SEC_NUM_AX);
    for (i = 0; i < RTW89_RU_SEC_NUM_AX; i++) {
        lmt_ru->ru26[i] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                                RTW89_RU26,
                                ntx,
                                ch + ofst[i]);
        lmt_ru->ru52[i] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                                RTW89_RU52,
                                ntx,
                                ch + ofst[i]);
        lmt_ru->ru106[i] = rtw89_phy_read_txpwr_limit_ru(rtwdev, band,
                                 RTW89_RU106,
                                 ntx,
                                 ch + ofst[i]);
    }
}

static
void rtw89_phy_fill_txpwr_limit_ru_ax(struct rtw89_dev *rtwdev,
                      const struct rtw89_chan *chan,
                      struct rtw89_txpwr_limit_ru_ax *lmt_ru,
                      u8 ntx)
{
    u8 band = chan->band_type;
    u8 ch = chan->channel;
    u8 bw = chan->band_width;

    memset(lmt_ru, 0, sizeof(*lmt_ru));

    switch (bw) {
    case RTW89_CHANNEL_WIDTH_20:
        rtw89_phy_fill_txpwr_limit_ru_20m_ax(rtwdev, lmt_ru, band, ntx,
                             ch);
        break;
    case RTW89_CHANNEL_WIDTH_40:
        rtw89_phy_fill_txpwr_limit_ru_40m_ax(rtwdev, lmt_ru, band, ntx,
                             ch);
        break;
    case RTW89_CHANNEL_WIDTH_80:
        rtw89_phy_fill_txpwr_limit_ru_80m_ax(rtwdev, lmt_ru, band, ntx,
                             ch);
        break;
    case RTW89_CHANNEL_WIDTH_160:
        rtw89_phy_fill_txpwr_limit_ru_160m_ax(rtwdev, lmt_ru, band, ntx,
                              ch);
        break;
    }
}

static void rtw89_phy_set_txpwr_byrate_ax(struct rtw89_dev *rtwdev,
                      const struct rtw89_chan *chan,
                      enum rtw89_phy_idx phy_idx)
{
    u8 max_nss_num = rtwdev->chip->rf_path_num;
    static const u8 rs[] = {
        RTW89_RS_CCK,
        RTW89_RS_OFDM,
        RTW89_RS_MCS,
        RTW89_RS_HEDCM,
    };
    struct rtw89_rate_desc cur = {};
    u8 band = chan->band_type;
    u8 ch = chan->channel;
    u32 addr, val;
    s8 v[4] = {};
    u8 i;

    rtw89_debug(rtwdev, RTW89_DBG_TXPWR,
            "[TXPWR] set txpwr byrate with ch=%d\n", ch);

    BUILD_BUG_ON(rtw89_rs_idx_num_ax[RTW89_RS_CCK] % 4);
    BUILD_BUG_ON(rtw89_rs_idx_num_ax[RTW89_RS_OFDM] % 4);
    BUILD_BUG_ON(rtw89_rs_idx_num_ax[RTW89_RS_MCS] % 4);
    BUILD_BUG_ON(rtw89_rs_idx_num_ax[RTW89_RS_HEDCM] % 4);

    addr = R_AX_PWR_BY_RATE;
    for (cur.nss = 0; cur.nss < max_nss_num; cur.nss++) {
        for (i = 0; i < ARRAY_SIZE(rs); i++) {
            if (cur.nss >= rtw89_rs_nss_num_ax[rs[i]])
                continue;

            cur.rs = rs[i];
            for (cur.idx = 0; cur.idx < rtw89_rs_idx_num_ax[rs[i]];
                 cur.idx++) {
                v[cur.idx % 4] =
                    rtw89_phy_read_txpwr_byrate(rtwdev,
                                    band, 0,
                                    &cur);

                if ((cur.idx + 1) % 4)
                    continue;

                val = FIELD_PREP(GENMASK(7, 0), v[0]) |
                      FIELD_PREP(GENMASK(15, 8), v[1]) |
                      FIELD_PREP(GENMASK(23, 16), v[2]) |
                      FIELD_PREP(GENMASK(31, 24), v[3]);

                rtw89_mac_txpwr_write32(rtwdev, phy_idx, addr,
                            val);
                addr += 4;
            }
        }
    }
}

static
void rtw89_phy_set_txpwr_offset_ax(struct rtw89_dev *rtwdev,
                   const struct rtw89_chan *chan,
                   enum rtw89_phy_idx phy_idx)
{
    struct rtw89_rate_desc desc = {
        .nss = RTW89_NSS_1,
        .rs = RTW89_RS_OFFSET,
    };
    u8 band = chan->band_type;
    s8 v[RTW89_RATE_OFFSET_NUM_AX] = {};
    u32 val;

    rtw89_debug(rtwdev, RTW89_DBG_TXPWR, "[TXPWR] set txpwr offset\n");

    for (desc.idx = 0; desc.idx < RTW89_RATE_OFFSET_NUM_AX; desc.idx++)
        v[desc.idx] = rtw89_phy_read_txpwr_byrate(rtwdev, band, 0, &desc);

    BUILD_BUG_ON(RTW89_RATE_OFFSET_NUM_AX != 5);
    val = FIELD_PREP(GENMASK(3, 0), v[0]) |
          FIELD_PREP(GENMASK(7, 4), v[1]) |
          FIELD_PREP(GENMASK(11, 8), v[2]) |
          FIELD_PREP(GENMASK(15, 12), v[3]) |
          FIELD_PREP(GENMASK(19, 16), v[4]);

    rtw89_mac_txpwr_write32_mask(rtwdev, phy_idx, R_AX_PWR_RATE_OFST_CTRL,
                     GENMASK(19, 0), val);
}

static void rtw89_phy_set_txpwr_limit_ax(struct rtw89_dev *rtwdev,
                     const struct rtw89_chan *chan,
                     enum rtw89_phy_idx phy_idx)
{
    u8 max_ntx_num = rtwdev->chip->rf_path_num;
    struct rtw89_txpwr_limit_ax lmt;
    u8 ch = chan->channel;
    u8 bw = chan->band_width;
    const s8 *ptr;
    u32 addr, val;
    u8 i, j;

    rtw89_debug(rtwdev, RTW89_DBG_TXPWR,
            "[TXPWR] set txpwr limit with ch=%d bw=%d\n", ch, bw);

    BUILD_BUG_ON(sizeof(struct rtw89_txpwr_limit_ax) !=
             RTW89_TXPWR_LMT_PAGE_SIZE_AX);

    addr = R_AX_PWR_LMT;
    for (i = 0; i < max_ntx_num; i++) {
        rtw89_phy_fill_txpwr_limit_ax(rtwdev, chan, &lmt, i);

        ptr = (s8 *)&lmt;
        for (j = 0; j < RTW89_TXPWR_LMT_PAGE_SIZE_AX;
             j += 4, addr += 4, ptr += 4) {
            val = FIELD_PREP(GENMASK(7, 0), ptr[0]) |
                  FIELD_PREP(GENMASK(15, 8), ptr[1]) |
                  FIELD_PREP(GENMASK(23, 16), ptr[2]) |
                  FIELD_PREP(GENMASK(31, 24), ptr[3]);

            rtw89_mac_txpwr_write32(rtwdev, phy_idx, addr, val);
        }
    }
}

static void rtw89_phy_set_txpwr_limit_ru_ax(struct rtw89_dev *rtwdev,
                        const struct rtw89_chan *chan,
                        enum rtw89_phy_idx phy_idx)
{
    u8 max_ntx_num = rtwdev->chip->rf_path_num;
    struct rtw89_txpwr_limit_ru_ax lmt_ru;
    u8 ch = chan->channel;
    u8 bw = chan->band_width;
    const s8 *ptr;
    u32 addr, val;
    u8 i, j;

    rtw89_debug(rtwdev, RTW89_DBG_TXPWR,
            "[TXPWR] set txpwr limit ru with ch=%d bw=%d\n", ch, bw);

    BUILD_BUG_ON(sizeof(struct rtw89_txpwr_limit_ru_ax) !=
             RTW89_TXPWR_LMT_RU_PAGE_SIZE_AX);

    addr = R_AX_PWR_RU_LMT;
    for (i = 0; i < max_ntx_num; i++) {
        rtw89_phy_fill_txpwr_limit_ru_ax(rtwdev, chan, &lmt_ru, i);

        ptr = (s8 *)&lmt_ru;
        for (j = 0; j < RTW89_TXPWR_LMT_RU_PAGE_SIZE_AX;
             j += 4, addr += 4, ptr += 4) {
            val = FIELD_PREP(GENMASK(7, 0), ptr[0]) |
                  FIELD_PREP(GENMASK(15, 8), ptr[1]) |
                  FIELD_PREP(GENMASK(23, 16), ptr[2]) |
                  FIELD_PREP(GENMASK(31, 24), ptr[3]);

            rtw89_mac_txpwr_write32(rtwdev, phy_idx, addr, val);
        }
    }
}

static void rtw89_phy_cfo_set_crystal_cap(struct rtw89_dev *rtwdev,
                      u8 crystal_cap, bool force)
{
    struct rtw89_cfo_tracking_info *cfo = &rtwdev->cfo_tracking;
    const struct rtw89_chip_info *chip = rtwdev->chip;
    u8 sc_xi_val, sc_xo_val;

    if (!force && cfo->crystal_cap == crystal_cap)
        return;
    crystal_cap = clamp_t(u8, crystal_cap, 0, 127);
    /* (the 8852A and 8851B set it through BB registers; the 8852B through
     * the crystal's SI bus) */
    (void)chip;
    {
        rtw89_mac_write_xtal_si(rtwdev, XTAL_SI_XTAL_SC_XO,
                    crystal_cap, XTAL_SC_XO_MASK);
        rtw89_mac_write_xtal_si(rtwdev, XTAL_SI_XTAL_SC_XI,
                    crystal_cap, XTAL_SC_XI_MASK);
        rtw89_mac_read_xtal_si(rtwdev, XTAL_SI_XTAL_SC_XO, &sc_xo_val);
        rtw89_mac_read_xtal_si(rtwdev, XTAL_SI_XTAL_SC_XI, &sc_xi_val);
    }
    cfo->crystal_cap = sc_xi_val;
    cfo->x_cap_ofst = (s8)((int)cfo->crystal_cap - cfo->def_x_cap);

    rtw89_debug(rtwdev, RTW89_DBG_CFO, "Set sc_xi=0x%x\n", sc_xi_val);
    rtw89_debug(rtwdev, RTW89_DBG_CFO, "Set sc_xo=0x%x\n", sc_xo_val);
    rtw89_debug(rtwdev, RTW89_DBG_CFO, "Get xcap_ofst=%d\n",
            cfo->x_cap_ofst);
    rtw89_debug(rtwdev, RTW89_DBG_CFO, "Set xcap OK\n");
}

static void rtw89_dcfo_comp_init(struct rtw89_dev *rtwdev)
{
    const struct rtw89_phy_gen_def *phy = rtwdev->chip->phy_def;
    const struct rtw89_chip_info *chip = rtwdev->chip;
    const struct rtw89_cfo_regs *cfo = phy->cfo;

    rtw89_phy_set_phy_regs(rtwdev, cfo->comp_seg0, cfo->valid_0_mask, 1);
    rtw89_phy_set_phy_regs(rtwdev, cfo->comp, cfo->weighting_mask, 8);

    if (chip->chip_gen == RTW89_CHIP_AX) {
        if (chip->cfo_hw_comp) {
            rtw89_write32_mask(rtwdev, R_AX_PWR_UL_CTRL2,
                       B_AX_PWR_UL_CFO_MASK, 0x6);
        } else {
            rtw89_phy_set_phy_regs(rtwdev, R_DCFO, B_DCFO, 1);
            rtw89_write32_clr(rtwdev, R_AX_PWR_UL_CTRL2,
                      B_AX_PWR_UL_CFO_MASK);
        }
    }
}

static void rtw89_phy_cfo_init(struct rtw89_dev *rtwdev)
{
    struct rtw89_cfo_tracking_info *cfo = &rtwdev->cfo_tracking;
    struct rtw89_efuse *efuse = &rtwdev->efuse;

    cfo->crystal_cap_default = efuse->xtal_cap & B_AX_XTAL_SC_MASK;
    cfo->crystal_cap = cfo->crystal_cap_default;
    cfo->def_x_cap = cfo->crystal_cap;
    cfo->x_cap_ub = min_t(int, cfo->def_x_cap + CFO_BOUND, 0x7f);
    cfo->x_cap_lb = max_t(int, cfo->def_x_cap - CFO_BOUND, 0x1);
    cfo->is_adjust = false;
    cfo->divergence_lock_en = false;
    cfo->x_cap_ofst = 0;
    cfo->lock_cnt = 0;
    cfo->rtw89_multi_cfo_mode = RTW89_TP_BASED_AVG_MODE;
    cfo->apply_compensation = false;
    cfo->residual_cfo_acc = 0;
    rtw89_debug(rtwdev, RTW89_DBG_CFO, "Default xcap=%0x\n",
            cfo->crystal_cap_default);
    rtw89_phy_cfo_set_crystal_cap(rtwdev, cfo->crystal_cap_default, true);
    rtw89_dcfo_comp_init(rtwdev);
    cfo->cfo_timer_ms = 2000;
    cfo->cfo_trig_by_timer_en = false;
    cfo->phy_cfo_trk_cnt = 0;
    cfo->phy_cfo_status = RTW89_PHY_DCFO_STATE_NORMAL;
    cfo->cfo_ul_ofdma_acc_mode = RTW89_CFO_UL_OFDMA_ACC_ENABLE;
}

static bool rtw89_physts_ie_page_valid(enum rtw89_phy_status_bitmap *ie_page)
{
    if (*ie_page >= RTW89_PHYSTS_BITMAP_NUM ||
        *ie_page == RTW89_RSVD_9)
        return false;
    else if (*ie_page > RTW89_RSVD_9)
        *ie_page -= 1;

    return true;
}

static u32 rtw89_phy_get_ie_bitmap_addr(enum rtw89_phy_status_bitmap ie_page)
{
    static const u8 ie_page_shift = 2;

    return R_PHY_STS_BITMAP_ADDR_START + (ie_page << ie_page_shift);
}

static u32 rtw89_physts_get_ie_bitmap(struct rtw89_dev *rtwdev,
                      enum rtw89_phy_status_bitmap ie_page)
{
    u32 addr;

    if (!rtw89_physts_ie_page_valid(&ie_page))
        return 0;

    addr = rtw89_phy_get_ie_bitmap_addr(ie_page);

    return rtw89_phy_read32(rtwdev, addr);
}

static void rtw89_physts_set_ie_bitmap(struct rtw89_dev *rtwdev,
                       enum rtw89_phy_status_bitmap ie_page,
                       u32 val)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    u32 addr;

    if (!rtw89_physts_ie_page_valid(&ie_page))
        return;

    if (chip->chip_id == RTL8852A)
        val &= B_PHY_STS_BITMAP_MSK_52A;

    addr = rtw89_phy_get_ie_bitmap_addr(ie_page);
    rtw89_phy_write32(rtwdev, addr, val);
}

static void rtw89_physts_enable_ie_bitmap(struct rtw89_dev *rtwdev,
                      enum rtw89_phy_status_bitmap bitmap,
                      enum rtw89_phy_status_ie_type ie,
                      bool enable)
{
    u32 val = rtw89_physts_get_ie_bitmap(rtwdev, bitmap);

    if (enable)
        val |= BIT(ie);
    else
        val &= ~BIT(ie);

    rtw89_physts_set_ie_bitmap(rtwdev, bitmap, val);
}

static void rtw89_physts_enable_fail_report(struct rtw89_dev *rtwdev,
                        bool enable,
                        enum rtw89_phy_idx phy_idx)
{
    const struct rtw89_phy_gen_def *phy = rtwdev->chip->phy_def;
    const struct rtw89_physts_regs *physts = phy->physts;

    if (enable) {
        rtw89_phy_write32_clr(rtwdev, physts->setting_addr,
                      physts->dis_trigger_fail_mask);
        rtw89_phy_write32_clr(rtwdev, physts->setting_addr,
                      physts->dis_trigger_brk_mask);
    } else {
        rtw89_phy_write32_set(rtwdev, physts->setting_addr,
                      physts->dis_trigger_fail_mask);
        rtw89_phy_write32_set(rtwdev, physts->setting_addr,
                      physts->dis_trigger_brk_mask);
    }
}

static void rtw89_physts_parsing_init(struct rtw89_dev *rtwdev)
{
    u8 i;

    rtw89_physts_enable_fail_report(rtwdev, false, RTW89_PHY_0);

    for (i = 0; i < RTW89_PHYSTS_BITMAP_NUM; i++) {
        if (i >= RTW89_CCK_PKT)
            rtw89_physts_enable_ie_bitmap(rtwdev, i,
                              RTW89_PHYSTS_IE09_FTR_0,
                              true);
        if ((i >= RTW89_CCK_BRK && i <= RTW89_VHT_MU) ||
            (i >= RTW89_RSVD_9 && i <= RTW89_CCK_PKT))
            continue;
        rtw89_physts_enable_ie_bitmap(rtwdev, i,
                          RTW89_PHYSTS_IE24_OFDM_TD_PATH_A,
                          true);
    }
    rtw89_physts_enable_ie_bitmap(rtwdev, RTW89_VHT_PKT,
                      RTW89_PHYSTS_IE13_DL_MU_DEF, true);
    rtw89_physts_enable_ie_bitmap(rtwdev, RTW89_HE_PKT,
                      RTW89_PHYSTS_IE13_DL_MU_DEF, true);

    /* force IE01 for channel index, only channel field is valid */
    rtw89_physts_enable_ie_bitmap(rtwdev, RTW89_CCK_PKT,
                      RTW89_PHYSTS_IE01_CMN_OFDM, true);
}

static const u8 rssi_nolink = 22;
static const u8 igi_rssi_th[IGI_RSSI_TH_NUM] = {68, 84, 90, 98, 104};
static const u16 fa_th_2g[FA_TH_NUM] = {22, 44, 66, 88};
static const u16 fa_th_5g[FA_TH_NUM] = {4, 8, 12, 16};
static const u16 fa_th_nolink[FA_TH_NUM] = {196, 352, 440, 528};
static void rtw89_phy_dig_update_para(struct rtw89_dev *rtwdev)
{
    struct rtw89_dig_info *dig = &rtwdev->dig;
    const struct rtw89_chan *chan = rtw89_chan_get(rtwdev, RTW89_CHANCTX_0);
    bool is_linked = rtwdev->total_sta_assoc > 0;
    const u16 *fa_th_src = NULL;

    switch (chan->band_type) {
    case RTW89_BAND_2G:
        dig->lna_gain = dig->lna_gain_g;
        dig->tia_gain = dig->tia_gain_g;
        fa_th_src = is_linked ? fa_th_2g : fa_th_nolink;
        dig->force_gaincode_idx_en = false;
        dig->dyn_pd_th_en = true;
        break;
    case RTW89_BAND_5G:
    default:
        dig->lna_gain = dig->lna_gain_a;
        dig->tia_gain = dig->tia_gain_a;
        fa_th_src = is_linked ? fa_th_5g : fa_th_nolink;
        dig->force_gaincode_idx_en = true;
        dig->dyn_pd_th_en = true;
        break;
    }
    memcpy(dig->fa_th, fa_th_src, sizeof(dig->fa_th));
    memcpy(dig->igi_rssi_th, igi_rssi_th, sizeof(dig->igi_rssi_th));
}

static const u8 pd_low_th_offset = 16, dynamic_igi_min = 0x20;
static const u8 igi_max_performance_mode = 0x5a;
static const u8 dynamic_pd_threshold_max;
static void rtw89_phy_dig_para_reset(struct rtw89_dev *rtwdev)
{
    struct rtw89_dig_info *dig = &rtwdev->dig;

    dig->cur_gaincode.lna_idx = LNA_IDX_MAX;
    dig->cur_gaincode.tia_idx = TIA_IDX_MAX;
    dig->cur_gaincode.rxb_idx = RXB_IDX_MAX;
    dig->force_gaincode.lna_idx = LNA_IDX_MAX;
    dig->force_gaincode.tia_idx = TIA_IDX_MAX;
    dig->force_gaincode.rxb_idx = RXB_IDX_MAX;

    dig->dyn_igi_max = igi_max_performance_mode;
    dig->dyn_igi_min = dynamic_igi_min;
    dig->dyn_pd_th_max = dynamic_pd_threshold_max;
    dig->pd_low_th_ofst = pd_low_th_offset;
    dig->is_linked_pre = false;
}

static void rtw89_phy_dig_set_igi_cr(struct rtw89_dev *rtwdev,
                     const struct rtw89_agc_gaincode_set set)
{
    /* Only the 8852A's first cuts set the initial gain by hand
     * (support_igi); the 8852B leaves it to the hardware's AGC. */
    if (!rtwdev->hal.support_igi)
        return;

    (void)set;
}

static void rtw89_phy_dig_sdagc_follow_pagc_config(struct rtw89_dev *rtwdev,
                           bool enable)
{
    const struct rtw89_dig_regs *dig_regs = rtwdev->chip->dig_regs;

    rtw89_phy_write32_mask(rtwdev, dig_regs->p0_p20_pagcugc_en.addr,
                   dig_regs->p0_p20_pagcugc_en.mask, enable);
    rtw89_phy_write32_mask(rtwdev, dig_regs->p0_s20_pagcugc_en.addr,
                   dig_regs->p0_s20_pagcugc_en.mask, enable);
    rtw89_phy_write32_mask(rtwdev, dig_regs->p1_p20_pagcugc_en.addr,
                   dig_regs->p1_p20_pagcugc_en.mask, enable);
    rtw89_phy_write32_mask(rtwdev, dig_regs->p1_s20_pagcugc_en.addr,
                   dig_regs->p1_s20_pagcugc_en.mask, enable);

    rtw89_debug(rtwdev, RTW89_DBG_DIG, "sdagc_follow_pagc=%d\n", enable);
}

static void rtw89_phy_dig_dyn_pd_th(struct rtw89_dev *rtwdev, u8 rssi,
                    bool enable)
{
    const struct rtw89_chan *chan = rtw89_chan_get(rtwdev, RTW89_CHANCTX_0);
    const struct rtw89_dig_regs *dig_regs = rtwdev->chip->dig_regs;
    enum rtw89_bandwidth cbw = chan->band_width;
    struct rtw89_dig_info *dig = &rtwdev->dig;
    u8 final_rssi = 0, under_region = dig->pd_low_th_ofst;
    u8 ofdm_cca_th;
    s8 cck_cca_th;
    u32 pd_val = 0;

    if (rtwdev->chip->chip_gen == RTW89_CHIP_AX)
        under_region += PD_TH_SB_FLTR_CMP_VAL;

    switch (cbw) {
    case RTW89_CHANNEL_WIDTH_40:
        under_region += PD_TH_BW40_CMP_VAL;
        break;
    case RTW89_CHANNEL_WIDTH_80:
        under_region += PD_TH_BW80_CMP_VAL;
        break;
    case RTW89_CHANNEL_WIDTH_160:
        under_region += PD_TH_BW160_CMP_VAL;
        break;
    case RTW89_CHANNEL_WIDTH_20:
        fallthrough;
    default:
        under_region += PD_TH_BW20_CMP_VAL;
        break;
    }

    dig->dyn_pd_th_max = dig->igi_rssi;

    final_rssi = min_t(u8, rssi, dig->igi_rssi);
    ofdm_cca_th = clamp_t(u8, final_rssi, PD_TH_MIN_RSSI + under_region,
                  PD_TH_MAX_RSSI + under_region);

    if (enable) {
        pd_val = (ofdm_cca_th - under_region - PD_TH_MIN_RSSI) >> 1;
        rtw89_debug(rtwdev, RTW89_DBG_DIG,
                "igi=%d, ofdm_ccaTH=%d, backoff=%d, PD_low=%d\n",
                final_rssi, ofdm_cca_th, under_region, pd_val);
    } else {
        rtw89_debug(rtwdev, RTW89_DBG_DIG,
                "Dynamic PD th disabled, Set PD_low_bd=0\n");
    }

    rtw89_phy_write32_mask(rtwdev, dig_regs->seg0_pd_reg,
                   dig_regs->pd_lower_bound_mask, pd_val);
    rtw89_phy_write32_mask(rtwdev, dig_regs->seg0_pd_reg,
                   dig_regs->pd_spatial_reuse_en, enable);

    if (!rtwdev->hal.support_cckpd)
        return;

    cck_cca_th = max_t(s8, final_rssi - under_region, CCKPD_TH_MIN_RSSI);
    pd_val = (u32)(cck_cca_th - IGI_RSSI_MAX);

    rtw89_debug(rtwdev, RTW89_DBG_DIG,
            "igi=%d, cck_ccaTH=%d, backoff=%d, cck_PD_low=((%d))dB\n",
            final_rssi, cck_cca_th, under_region, pd_val);

    rtw89_phy_write32_mask(rtwdev, dig_regs->bmode_pd_reg,
                   dig_regs->bmode_cca_rssi_limit_en, enable);
    rtw89_phy_write32_mask(rtwdev, dig_regs->bmode_pd_lower_bound_reg,
                   dig_regs->bmode_rssi_nocca_low_th_mask, pd_val);
}

void rtw89_phy_dig_reset(struct rtw89_dev *rtwdev)
{
    struct rtw89_dig_info *dig = &rtwdev->dig;

    dig->bypass_dig = false;
    rtw89_phy_dig_para_reset(rtwdev);
    rtw89_phy_dig_set_igi_cr(rtwdev, dig->force_gaincode);
    rtw89_phy_dig_dyn_pd_th(rtwdev, rssi_nolink, false);
    rtw89_phy_dig_sdagc_follow_pagc_config(rtwdev, false);
    rtw89_phy_dig_update_para(rtwdev);
}

static void rtw89_phy_edcca_init(struct rtw89_dev *rtwdev)
{
    const struct rtw89_edcca_regs *edcca_regs = rtwdev->chip->edcca_regs;
    struct rtw89_edcca_bak *edcca_bak = &rtwdev->hal.edcca_bak;

    memset(edcca_bak, 0, sizeof(*edcca_bak));

    if (rtwdev->chip->chip_id == RTL8922A && rtwdev->hal.cv == CHIP_CAV) {
        rtw89_phy_set_phy_regs(rtwdev, R_TXGATING, B_TXGATING_EN, 0);
        rtw89_phy_set_phy_regs(rtwdev, R_CTLTOP, B_CTLTOP_VAL, 2);
        rtw89_phy_set_phy_regs(rtwdev, R_CTLTOP, B_CTLTOP_ON, 1);
        rtw89_phy_set_phy_regs(rtwdev, R_SPOOF_CG, B_SPOOF_CG_EN, 0);
        rtw89_phy_set_phy_regs(rtwdev, R_DFS_FFT_CG, B_DFS_CG_EN, 0);
        rtw89_phy_set_phy_regs(rtwdev, R_DFS_FFT_CG, B_DFS_FFT_EN, 0);
        rtw89_phy_set_phy_regs(rtwdev, R_SEGSND, B_SEGSND_EN, 0);
        rtw89_phy_set_phy_regs(rtwdev, R_SEGSND, B_SEGSND_EN, 1);
        rtw89_phy_set_phy_regs(rtwdev, R_DFS_FFT_CG, B_DFS_FFT_EN, 1);
    }

    rtw89_phy_write32_mask(rtwdev, edcca_regs->tx_collision_t2r_st,
                   edcca_regs->tx_collision_t2r_st_mask, 0x29);
}

static void
_rfk_write_rf(struct rtw89_dev *rtwdev, const struct rtw89_reg5_def *def)
{
    rtw89_write_rf(rtwdev, def->path, def->addr, def->mask, def->data);
}

static void
_rfk_write32_mask(struct rtw89_dev *rtwdev, const struct rtw89_reg5_def *def)
{
    rtw89_phy_write32_mask(rtwdev, def->addr, def->mask, def->data);
}

static void
_rfk_write32_set(struct rtw89_dev *rtwdev, const struct rtw89_reg5_def *def)
{
    rtw89_phy_write32_set(rtwdev, def->addr, def->mask);
}

static void
_rfk_write32_clr(struct rtw89_dev *rtwdev, const struct rtw89_reg5_def *def)
{
    rtw89_phy_write32_clr(rtwdev, def->addr, def->mask);
}

static void
_rfk_delay(struct rtw89_dev *rtwdev, const struct rtw89_reg5_def *def)
{
    udelay(def->data);
}

static void
(*_rfk_handler[])(struct rtw89_dev *rtwdev, const struct rtw89_reg5_def *def) = {
    [RTW89_RFK_F_WRF] = _rfk_write_rf,
    [RTW89_RFK_F_WM] = _rfk_write32_mask,
    [RTW89_RFK_F_WS] = _rfk_write32_set,
    [RTW89_RFK_F_WC] = _rfk_write32_clr,
    [RTW89_RFK_F_DELAY] = _rfk_delay,
};

void
rtw89_rfk_parser(struct rtw89_dev *rtwdev, const struct rtw89_rfk_tbl *tbl)
{
    const struct rtw89_reg5_def *p = tbl->defs;
    const struct rtw89_reg5_def *end = tbl->defs + tbl->size;

    for (; p < end; p++)
        _rfk_handler[p->flag](rtwdev, p);
}


/* -- the dynamic mechanisms' start, and the AX generation's table ---------------------- */

/* Linux reads the gain tables back from the baseband first, but only on
 * chips that set the initial gain by hand (support_igi), which this one
 * does not; the reset is the rest of it. */
static void rtw89_phy_dig_update_gain_para(struct rtw89_dev *rtwdev)
{
    if (!rtwdev->hal.support_igi)
        return;
}

static void rtw89_phy_dig_init(struct rtw89_dev *rtwdev)
{
    rtw89_phy_dig_update_gain_para(rtwdev);
    rtw89_phy_dig_reset(rtwdev);
}

/* Linux's rtw89_phy_dm_init(), with the parts that matter to a station on
 * this chip, in its order:
 *   - the baseband's hardware settings (bb_sethw);
 *   - which fields the PHY status reports carry, without which a frame
 *     has no signal strength (rtw89_physts_parsing_init);
 *   - DIG, the dynamic initial gain, set as for no link: the most
 *     sensitive receiver (Linux then moves it every two seconds by the
 *     link's RSSI, which this driver does not);
 *   - the crystal's capacitance from the efuse, which sets how far the
 *     radio's frequency is off (rtw89_phy_cfo_init);
 *   - EDCCA's collision state;
 *   - the RF calibrations' engine (NCTL) and the first calibrations;
 *   - transmit power control, the efuse's power trims, the paths.
 * Left out: the statistics (rtw89_phy_stat_init), the CCX channel-load
 * counters (env_monitor), and what the 8852B has none of (BB wrapper,
 * channel info, antenna diversity, RFE GPIOs, its own RFK hardware init).
 * Uplink OFDMA (ul_tb_info) is not used by a station that does not
 * advertise HE. */
void rtw89_phy_dm_init_nyrf(struct rtw89_dev *rtwdev)
{
    rtw89_chip_bb_sethw(rtwdev);

    rtw89_physts_parsing_init(rtwdev);
    rtw89_phy_dig_init(rtwdev);
    rtw89_phy_cfo_init(rtwdev);
    rtw89_phy_edcca_init(rtwdev);

    rtw89_phy_init_rf_nctl(rtwdev);
    rtw89_chip_rfk_init(rtwdev);
    rtw89_chip_set_txpwr_ctrl(rtwdev);
    rtw89_chip_power_trim(rtwdev);
    rtw89_chip_cfg_txrx_path(rtwdev);
}

static const struct rtw89_physts_regs rtw89_physts_regs_ax = {
    .setting_addr = R_PLCP_HISTOGRAM,
    .dis_trigger_fail_mask = B_STS_DIS_TRIG_BY_FAIL,
    .dis_trigger_brk_mask = B_STS_DIS_TRIG_BY_BRK,
};

static const struct rtw89_cfo_regs rtw89_cfo_regs_ax = {
    .comp = R_DCFO_WEIGHT,
    .weighting_mask = B_DCFO_WEIGHT_MSK,
    .comp_seg0 = R_DCFO_OPT,
    .valid_0_mask = B_DCFO_OPT_EN,
};

const struct rtw89_phy_gen_def rtw89_phy_gen_ax = {
    .cr_base = 0x10000,
    .physts = &rtw89_physts_regs_ax,
    .cfo = &rtw89_cfo_regs_ax,
    .phy0_phy1_offset = rtw89_phy0_phy1_offset_ax,
    .config_bb_gain = rtw89_phy_config_bb_gain_ax,
    .preinit_rf_nctl = rtw89_phy_preinit_rf_nctl_ax,

    .set_txpwr_byrate = rtw89_phy_set_txpwr_byrate_ax,
    .set_txpwr_offset = rtw89_phy_set_txpwr_offset_ax,
    .set_txpwr_limit = rtw89_phy_set_txpwr_limit_ax,
    .set_txpwr_limit_ru = rtw89_phy_set_txpwr_limit_ru_ax,
};

/* -- the PHY's channel index --------------------------------------------------------- */

/* The channel as the baseband numbers it (for its MAC pin selection and
 * in its receive reports): Linux's, with the band given as RTW89_BAND_*
 * rather than nl80211's. */
static const u8 rtw89_ch_base_table[16] = {1, 0xff,
                       36, 100, 132, 149, 0xff,
                       1, 33, 65, 97, 129, 161, 193, 225, 0xff};
#define RTW89_CH_BASE_IDX_2G        0
#define RTW89_CH_BASE_IDX_5G_FIRST  2
#define RTW89_CH_BASE_IDX_5G_LAST   5
#define RTW89_CH_BASE_IDX_6G_FIRST  7
#define RTW89_CH_BASE_IDX_6G_LAST   14

#define RTW89_CH_BASE_IDX_MASK      GENMASK(7, 4)
#define RTW89_CH_OFFSET_MASK        GENMASK(3, 0)

u8 rtw89_encode_chan_idx(struct rtw89_dev *rtwdev, u8 central_ch, u8 band)
{
    u8 chan_idx;
    u8 last, first;
    u8 idx;

    switch (band) {
    case RTW89_BAND_2G:
        chan_idx = FIELD_PREP(RTW89_CH_BASE_IDX_MASK, RTW89_CH_BASE_IDX_2G) |
               FIELD_PREP(RTW89_CH_OFFSET_MASK, central_ch);
        return chan_idx;
    case RTW89_BAND_5G:
        first = RTW89_CH_BASE_IDX_5G_FIRST;
        last = RTW89_CH_BASE_IDX_5G_LAST;
        break;
    case RTW89_BAND_6G:
        first = RTW89_CH_BASE_IDX_6G_FIRST;
        last = RTW89_CH_BASE_IDX_6G_LAST;
        break;
    default:
        rtw89_warn(rtwdev, "Unsupported band %d\n", band);
        return 0;
    }

    for (idx = last; idx >= first; idx--)
        if (central_ch >= rtw89_ch_base_table[idx])
            break;

    if (idx < first) {
        rtw89_warn(rtwdev, "Unknown band %d channel %d\n", band, central_ch);
        return 0;
    }

    chan_idx = FIELD_PREP(RTW89_CH_BASE_IDX_MASK, idx) |
           FIELD_PREP(RTW89_CH_OFFSET_MASK,
                  (central_ch - rtw89_ch_base_table[idx]) >> 1);
    return chan_idx;
}

void rtw89_decode_chan_idx(struct rtw89_dev *rtwdev, u8 chan_idx,
               u8 *ch, u8 *band)
{
    u8 idx, offset;

    idx = FIELD_GET(RTW89_CH_BASE_IDX_MASK, chan_idx);
    offset = FIELD_GET(RTW89_CH_OFFSET_MASK, chan_idx);

    if (idx == RTW89_CH_BASE_IDX_2G) {
        *band = RTW89_BAND_2G;
        *ch = offset;
        return;
    }

    *band = idx <= RTW89_CH_BASE_IDX_5G_LAST ? RTW89_BAND_5G : RTW89_BAND_6G;
    *ch = rtw89_ch_base_table[idx] + (offset << 1);
}

/* -- the thermal meters, averaged ------------------------------------------------------ */

/* Linux's, from its two-second track work: each path's thermal meter into
 * a moving average, which the DPK's tracking (rfk.c) compares with the
 * reading at calibration. */
void rtw89_phy_stat_thermal_update(struct rtw89_dev *rtwdev)
{
    struct ewma_thermal *avg = rtwdev->phystat.avg_thermal;
    int i;
    u8 th;

    for (i = 0; i < rtwdev->chip->rf_path_num; i++) {
        th = rtwdev->chip->ops->get_thermal(rtwdev, i);
        if (th)
            ewma_thermal_add(&avg[i], th);

        rtw89_debug(rtwdev, RTW89_DBG_RFK_TRACK,
                "path(%d) thermal cur=%u avg=%ld", i, th,
                ewma_thermal_read(&avg[i]));
    }
}
