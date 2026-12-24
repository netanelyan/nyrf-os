/* The address and BSSID CAMs: the chip's tables of the addresses it is
 * to receive for, acknowledge and filter by - this interface's own
 * address, and the BSSID it has joined. They are written by the firmware
 * from a command (rtw89_fw_h2c_cam in fw.c) whose fields are filled here.
 *
 * Linux's cam.c (v6.12), the part a station without hardware encryption
 * uses: the station encrypts in software (see wifi.h), so no security CAM
 * entries are ever made, and an entry's key slots stay empty.
 *
 * Copyright(c) 2019-2020  Realtek Corporation
 *
 * Dual-licensed GPL-2.0 OR BSD-3-Clause by Realtek; used here under the
 * BSD-3-Clause terms, whose text is in rtw89.h. */

#include "core.h"

/* Linux keeps a peer's own entries for an AP or a TDLS peer; a station's
 * peer is its AP, whose entries are the interface's. */
static struct rtw89_addr_cam_entry *rtw89_get_addr_cam_of(struct rtw89_vif *rtwvif, struct rtw89_sta *rtwsta)
{
    (void)rtwsta;
    return &rtwvif->addr_cam;
}

static struct rtw89_bssid_cam_entry *rtw89_get_bssid_cam_of(struct rtw89_vif *rtwvif, struct rtw89_sta *rtwsta)
{
    (void)rtwsta;
    return &rtwvif->bssid_cam;
}

static int rtw89_cam_get_avail_addr_cam(struct rtw89_dev *rtwdev,
                    u8 *addr_cam_idx)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    struct rtw89_cam_info *cam_info = &rtwdev->cam_info;
    u8 addr_cam_num = chip->acam_num;
    u8 idx;

    idx = find_first_zero_bit(cam_info->addr_cam_map, addr_cam_num);
    if (idx >= addr_cam_num)
        return -EBUSY;

    set_bit(idx, cam_info->addr_cam_map);
    *addr_cam_idx = idx;

    return 0;
}

static u8 rtw89_get_addr_cam_entry_size(struct rtw89_dev *rtwdev)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;

    switch (chip->chip_id) {
    case RTL8852A:
    case RTL8852B:
    case RTL8851B:
    case RTL8852BT:
        return ADDR_CAM_ENT_SIZE;
    default:
        return ADDR_CAM_ENT_SHORT_SIZE;
    }
}

int rtw89_cam_init_addr_cam(struct rtw89_dev *rtwdev,
                struct rtw89_addr_cam_entry *addr_cam,
                const struct rtw89_bssid_cam_entry *bssid_cam)
{
    u8 addr_cam_idx;
    int i;
    int ret;

    if (unlikely(addr_cam->valid)) {
        rtw89_debug(rtwdev, RTW89_DBG_FW,
                "addr cam is already valid; skip init\n");
        return 0;
    }

    ret = rtw89_cam_get_avail_addr_cam(rtwdev, &addr_cam_idx);
    if (ret) {
        rtw89_err(rtwdev, "failed to get available addr cam\n");
        return ret;
    }

    addr_cam->addr_cam_idx = addr_cam_idx;
    addr_cam->len = rtw89_get_addr_cam_entry_size(rtwdev);
    addr_cam->offset = 0;
    addr_cam->valid = true;
    addr_cam->addr_mask = 0;
    addr_cam->mask_sel = RTW89_NO_MSK;
    addr_cam->sec_ent_mode = RTW89_ADDR_CAM_SEC_NORMAL;
    bitmap_zero(addr_cam->sec_cam_map, RTW89_SEC_CAM_IN_ADDR_CAM);

    for (i = 0; i < RTW89_SEC_CAM_IN_ADDR_CAM; i++) {
        addr_cam->sec_ent_keyid[i] = 0;
        addr_cam->sec_ent[i] = 0;
    }

    /* associate addr cam with bssid cam */
    addr_cam->bssid_cam_idx = bssid_cam->bssid_cam_idx;

    return 0;
}

static int rtw89_cam_get_avail_bssid_cam(struct rtw89_dev *rtwdev,
                     u8 *bssid_cam_idx)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    struct rtw89_cam_info *cam_info = &rtwdev->cam_info;
    u8 bssid_cam_num = chip->bcam_num;
    u8 idx;

    idx = find_first_zero_bit(cam_info->bssid_cam_map, bssid_cam_num);
    if (idx >= bssid_cam_num)
        return -EBUSY;

    set_bit(idx, cam_info->bssid_cam_map);
    *bssid_cam_idx = idx;

    return 0;
}

int rtw89_cam_init_bssid_cam(struct rtw89_dev *rtwdev,
                 struct rtw89_vif *rtwvif,
                 struct rtw89_bssid_cam_entry *bssid_cam,
                 const u8 *bssid)
{
    u8 bssid_cam_idx;
    int ret;

    if (unlikely(bssid_cam->valid)) {
        rtw89_debug(rtwdev, RTW89_DBG_FW,
                "bssid cam is already valid; skip init\n");
        return 0;
    }

    ret = rtw89_cam_get_avail_bssid_cam(rtwdev, &bssid_cam_idx);
    if (ret) {
        rtw89_err(rtwdev, "failed to get available bssid cam\n");
        return ret;
    }

    bssid_cam->bssid_cam_idx = bssid_cam_idx;
    bssid_cam->phy_idx = rtwvif->phy_idx;
    bssid_cam->len = BSSID_CAM_ENT_SIZE;
    bssid_cam->offset = 0;
    bssid_cam->valid = true;
    ether_addr_copy(bssid_cam->bssid, bssid);

    return 0;
}

void rtw89_cam_bssid_changed(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif)
{
    struct rtw89_bssid_cam_entry *bssid_cam = &rtwvif->bssid_cam;

    ether_addr_copy(bssid_cam->bssid, rtwvif->bssid);
}

int rtw89_cam_init(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif)
{
    struct rtw89_addr_cam_entry *addr_cam = &rtwvif->addr_cam;
    struct rtw89_bssid_cam_entry *bssid_cam = &rtwvif->bssid_cam;
    int ret;

    ret = rtw89_cam_init_bssid_cam(rtwdev, rtwvif, bssid_cam, rtwvif->bssid);
    if (ret) {
        rtw89_err(rtwdev, "failed to init bssid cam\n");
        return ret;
    }

    ret = rtw89_cam_init_addr_cam(rtwdev, addr_cam, bssid_cam);
    if (ret) {
        rtw89_err(rtwdev, "failed to init addr cam\n");
        return ret;
    }

    return 0;
}

int rtw89_cam_fill_bssid_cam_info(struct rtw89_dev *rtwdev,
                  struct rtw89_vif *rtwvif,
                  struct rtw89_sta *rtwsta, u8 *cmd)
{
    struct rtw89_bssid_cam_entry *bssid_cam = rtw89_get_bssid_cam_of(rtwvif, rtwsta);
    u8 bss_color = rtwvif->bss_color;
    u8 bss_mask;

    /* (a non-transmitted BSSID of a multiple-BSSID set would match on
     * five bytes; the station does not report one) */
    bss_mask = RTW89_BSSID_MATCH_ALL;

    FWCMD_SET_ADDR_BSSID_IDX(cmd, bssid_cam->bssid_cam_idx);
    FWCMD_SET_ADDR_BSSID_OFFSET(cmd, bssid_cam->offset);
    FWCMD_SET_ADDR_BSSID_LEN(cmd, bssid_cam->len);
    FWCMD_SET_ADDR_BSSID_VALID(cmd, bssid_cam->valid);
    FWCMD_SET_ADDR_BSSID_MASK(cmd, bss_mask);
    FWCMD_SET_ADDR_BSSID_BB_SEL(cmd, bssid_cam->phy_idx);
    FWCMD_SET_ADDR_BSSID_BSS_COLOR(cmd, bss_color);

    FWCMD_SET_ADDR_BSSID_BSSID0(cmd, bssid_cam->bssid[0]);
    FWCMD_SET_ADDR_BSSID_BSSID1(cmd, bssid_cam->bssid[1]);
    FWCMD_SET_ADDR_BSSID_BSSID2(cmd, bssid_cam->bssid[2]);
    FWCMD_SET_ADDR_BSSID_BSSID3(cmd, bssid_cam->bssid[3]);
    FWCMD_SET_ADDR_BSSID_BSSID4(cmd, bssid_cam->bssid[4]);
    FWCMD_SET_ADDR_BSSID_BSSID5(cmd, bssid_cam->bssid[5]);

    return 0;
}

static u8 rtw89_cam_addr_hash(u8 start, const u8 *addr)
{
    u8 hash = 0;
    u8 i;

    for (i = start; i < ETH_ALEN; i++)
        hash ^= addr[i];

    return hash;
}

void rtw89_cam_fill_addr_cam_info(struct rtw89_dev *rtwdev,
                  struct rtw89_vif *rtwvif,
                  struct rtw89_sta *rtwsta,
                  const u8 *scan_mac_addr,
                  u8 *cmd)
{
    struct rtw89_addr_cam_entry *addr_cam = rtw89_get_addr_cam_of(rtwvif, rtwsta);
    const u8 *sma = scan_mac_addr ? scan_mac_addr : rtwvif->mac_addr;
    u8 sma_hash, tma_hash, addr_msk_start;
    u8 sma_start = 0;
    u8 tma_start = 0;
    const u8 *tma = rtwsta ? rtwsta->addr : rtwvif->bssid;

    if (addr_cam->addr_mask != 0) {
        addr_msk_start = __ffs(addr_cam->addr_mask);
        if (addr_cam->mask_sel == RTW89_SMA)
            sma_start = addr_msk_start;
        else if (addr_cam->mask_sel == RTW89_TMA)
            tma_start = addr_msk_start;
    }
    sma_hash = rtw89_cam_addr_hash(sma_start, sma);
    tma_hash = rtw89_cam_addr_hash(tma_start, tma);

    FWCMD_SET_ADDR_IDX(cmd, addr_cam->addr_cam_idx);
    FWCMD_SET_ADDR_OFFSET(cmd, addr_cam->offset);
    FWCMD_SET_ADDR_LEN(cmd, addr_cam->len);

    FWCMD_SET_ADDR_VALID(cmd, addr_cam->valid);
    FWCMD_SET_ADDR_NET_TYPE(cmd, rtwvif->net_type);
    FWCMD_SET_ADDR_BCN_HIT_COND(cmd, rtwvif->bcn_hit_cond);
    FWCMD_SET_ADDR_HIT_RULE(cmd, rtwvif->hit_rule);
    FWCMD_SET_ADDR_BB_SEL(cmd, rtwvif->phy_idx);
    FWCMD_SET_ADDR_ADDR_MASK(cmd, addr_cam->addr_mask);
    FWCMD_SET_ADDR_MASK_SEL(cmd, addr_cam->mask_sel);
    FWCMD_SET_ADDR_SMA_HASH(cmd, sma_hash);
    FWCMD_SET_ADDR_TMA_HASH(cmd, tma_hash);

    FWCMD_SET_ADDR_BSSID_CAM_IDX(cmd, addr_cam->bssid_cam_idx);

    FWCMD_SET_ADDR_SMA0(cmd, sma[0]);
    FWCMD_SET_ADDR_SMA1(cmd, sma[1]);
    FWCMD_SET_ADDR_SMA2(cmd, sma[2]);
    FWCMD_SET_ADDR_SMA3(cmd, sma[3]);
    FWCMD_SET_ADDR_SMA4(cmd, sma[4]);
    FWCMD_SET_ADDR_SMA5(cmd, sma[5]);

    FWCMD_SET_ADDR_TMA0(cmd, tma[0]);
    FWCMD_SET_ADDR_TMA1(cmd, tma[1]);
    FWCMD_SET_ADDR_TMA2(cmd, tma[2]);
    FWCMD_SET_ADDR_TMA3(cmd, tma[3]);
    FWCMD_SET_ADDR_TMA4(cmd, tma[4]);
    FWCMD_SET_ADDR_TMA5(cmd, tma[5]);

    FWCMD_SET_ADDR_PORT_INT(cmd, rtwvif->port);
    FWCMD_SET_ADDR_TSF_SYNC(cmd, rtwvif->port);
    FWCMD_SET_ADDR_TF_TRS(cmd, rtwvif->trigger);
    FWCMD_SET_ADDR_LSIG_TXOP(cmd, rtwvif->lsig_txop);
    FWCMD_SET_ADDR_TGT_IND(cmd, rtwvif->tgt_ind);
    FWCMD_SET_ADDR_FRM_TGT_IND(cmd, rtwvif->frm_tgt_ind);
    FWCMD_SET_ADDR_MACID(cmd, rtwsta ? rtwsta->mac_id : rtwvif->mac_id);
    if (rtwvif->net_type == RTW89_NET_TYPE_INFRA)
        FWCMD_SET_ADDR_AID12(cmd, rtwvif->aid & 0xfff);
    else if (rtwvif->net_type == RTW89_NET_TYPE_AP_MODE)
        FWCMD_SET_ADDR_AID12(cmd, rtwsta ? rtwsta->aid & 0xfff : 0);
    FWCMD_SET_ADDR_WOL_PATTERN(cmd, rtwvif->wowlan_pattern);
    FWCMD_SET_ADDR_WOL_UC(cmd, rtwvif->wowlan_uc);
    FWCMD_SET_ADDR_WOL_MAGIC(cmd, rtwvif->wowlan_magic);
    FWCMD_SET_ADDR_WAPI(cmd, addr_cam->wapi);
    FWCMD_SET_ADDR_SEC_ENT_MODE(cmd, addr_cam->sec_ent_mode);
    FWCMD_SET_ADDR_SEC_ENT0_KEYID(cmd, addr_cam->sec_ent_keyid[0]);
    FWCMD_SET_ADDR_SEC_ENT1_KEYID(cmd, addr_cam->sec_ent_keyid[1]);
    FWCMD_SET_ADDR_SEC_ENT2_KEYID(cmd, addr_cam->sec_ent_keyid[2]);
    FWCMD_SET_ADDR_SEC_ENT3_KEYID(cmd, addr_cam->sec_ent_keyid[3]);
    FWCMD_SET_ADDR_SEC_ENT4_KEYID(cmd, addr_cam->sec_ent_keyid[4]);
    FWCMD_SET_ADDR_SEC_ENT5_KEYID(cmd, addr_cam->sec_ent_keyid[5]);
    FWCMD_SET_ADDR_SEC_ENT6_KEYID(cmd, addr_cam->sec_ent_keyid[6]);

    FWCMD_SET_ADDR_SEC_ENT_VALID(cmd, addr_cam->sec_cam_map[0] & 0xff);
    FWCMD_SET_ADDR_SEC_ENT0(cmd, addr_cam->sec_ent[0]);
    FWCMD_SET_ADDR_SEC_ENT1(cmd, addr_cam->sec_ent[1]);
    FWCMD_SET_ADDR_SEC_ENT2(cmd, addr_cam->sec_ent[2]);
    FWCMD_SET_ADDR_SEC_ENT3(cmd, addr_cam->sec_ent[3]);
    FWCMD_SET_ADDR_SEC_ENT4(cmd, addr_cam->sec_ent[4]);
    FWCMD_SET_ADDR_SEC_ENT5(cmd, addr_cam->sec_ent[5]);
    FWCMD_SET_ADDR_SEC_ENT6(cmd, addr_cam->sec_ent[6]);
}

