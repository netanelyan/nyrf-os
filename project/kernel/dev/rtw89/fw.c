/* The firmware: the file's headers, its download to the chip's WiFi CPU
 * through the command channel, and the commands (H2C, host to chip) and
 * reports (C2H) the rest of the driver exchanges with it afterwards.
 *
 * Linux's fw.c (v6.12), the part of it an RTL8852BE station uses. The
 * file is the "multi-firmware" container rtw8852b_fw-1.bin, read whole
 * from the initrd (main.c); rtw89_mfw_recognize() picks the image for the
 * chip's cut, as Linux does, preferring the "NORMAL_CE" one. Only header
 * version 0 is taken - the one Realtek's 8852B images have used; a file
 * of version 1 is refused with a log line rather than half-understood.
 *
 * The command builders are Realtek's, field for field; what reached into
 * mac80211 for a station's address or association id reads it from this
 * driver's struct rtw89_vif instead.
 *
 * Copyright(c) 2019-2020  Realtek Corporation
 *
 * Dual-licensed GPL-2.0 OR BSD-3-Clause by Realtek; used here under the
 * BSD-3-Clause terms, whose text is in rtw89.h. */

#include "core.h"

static struct rtw89_fw_suit *rtw89_fw_suit_get(struct rtw89_dev *rtwdev, enum rtw89_fw_type type)
{
    struct rtw89_fw_info *fw_info = &rtwdev->fw;

    switch (type) {
    case RTW89_FW_WOWLAN:
        return &fw_info->wowlan;
    default:
        break;
    }

    return &fw_info->normal;
}

#define H2C_CAM_LEN 60
#define H2C_LOG_CFG_LEN 12
#define H2C_CMC_TBL_LEN 68
#define H2C_ROLE_MAINTAIN_LEN 4
#define H2C_OFLD_CFG_LEN 8

static struct sk_buff *rtw89_fw_h2c_alloc_skb(struct rtw89_dev *rtwdev, u32 len,
                          bool header)
{
    struct sk_buff *skb;
    u32 header_len = 0;
    u32 h2c_desc_size = rtwdev->chip->h2c_desc_size;

    if (header)
        header_len = H2C_HEADER_LEN;

    skb = dev_alloc_skb(len + header_len + h2c_desc_size);
    if (!skb)
        return NULL;
    skb_reserve(skb, header_len + h2c_desc_size);
    memset(skb->data, 0, len);

    return skb;
}

struct sk_buff *rtw89_fw_h2c_alloc_skb_with_hdr(struct rtw89_dev *rtwdev, u32 len)
{
    return rtw89_fw_h2c_alloc_skb(rtwdev, len, true);
}

struct sk_buff *rtw89_fw_h2c_alloc_skb_no_hdr(struct rtw89_dev *rtwdev, u32 len)
{
    return rtw89_fw_h2c_alloc_skb(rtwdev, len, false);
}

int rtw89_fw_check_rdy(struct rtw89_dev *rtwdev, enum rtw89_fwdl_check_type type)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    u8 val;
    int ret;

    ret = read_poll_timeout_atomic(mac->fwdl_get_status, val,
                       val == RTW89_FWDL_WCPU_FW_INIT_RDY,
                       1, FWDL_WAIT_CNT, false, rtwdev, type);
    if (ret) {
        switch (val) {
        case RTW89_FWDL_CHECKSUM_FAIL:
            rtw89_err(rtwdev, "fw checksum fail\n");
            return -EINVAL;

        case RTW89_FWDL_SECURITY_FAIL:
            rtw89_err(rtwdev, "fw security fail\n");
            return -EINVAL;

        case RTW89_FWDL_CV_NOT_MATCH:
            rtw89_err(rtwdev, "fw cv not match\n");
            return -EINVAL;

        default:
            rtw89_err(rtwdev, "fw unexpected status %d\n", val);
            return -EBUSY;
        }
    }

    set_bit(RTW89_FLAG_FW_RDY, rtwdev->flags);

    return 0;
}

static int rtw89_fw_hdr_parser_v0(struct rtw89_dev *rtwdev, const u8 *fw, u32 len,
                  struct rtw89_fw_bin_info *info)
{
    const struct rtw89_fw_hdr *fw_hdr = (const struct rtw89_fw_hdr *)fw;
    struct rtw89_fw_hdr_section_info *section_info;
    const struct rtw89_fw_dynhdr_hdr *fwdynhdr;
    const struct rtw89_fw_hdr_section *section;
    const u8 *fw_end = fw + len;
    const u8 *bin;
    u32 base_hdr_len;
    u32 mssc_len = 0;
    u32 i;

    if (!info)
        return -EINVAL;

    info->section_num = le32_get_bits(fw_hdr->w6, FW_HDR_W6_SEC_NUM);
    base_hdr_len = struct_size(fw_hdr, sections, info->section_num);
    info->dynamic_hdr_en = le32_get_bits(fw_hdr->w7, FW_HDR_W7_DYN_HDR);

    if (info->dynamic_hdr_en) {
        info->hdr_len = le32_get_bits(fw_hdr->w3, FW_HDR_W3_LEN);
        info->dynamic_hdr_len = info->hdr_len - base_hdr_len;
        fwdynhdr = (const struct rtw89_fw_dynhdr_hdr *)(fw + base_hdr_len);
        if (le32_to_cpu(fwdynhdr->hdr_len) != info->dynamic_hdr_len) {
            rtw89_err(rtwdev, "[ERR]invalid fw dynamic header len\n");
            return -EINVAL;
        }
    } else {
        info->hdr_len = base_hdr_len;
        info->dynamic_hdr_len = 0;
    }

    bin = fw + info->hdr_len;

    /* jump to section header */
    section_info = info->section_info;
    for (i = 0; i < info->section_num; i++) {
        section = &fw_hdr->sections[i];
        section_info->type =
            le32_get_bits(section->w1, FWSECTION_HDR_W1_SECTIONTYPE);
        if (section_info->type == FWDL_SECURITY_SECTION_TYPE) {
            section_info->mssc =
                le32_get_bits(section->w2, FWSECTION_HDR_W2_MSSC);
            mssc_len += section_info->mssc * FWDL_SECURITY_SIGLEN;
        } else {
            section_info->mssc = 0;
        }

        section_info->len = le32_get_bits(section->w1, FWSECTION_HDR_W1_SEC_SIZE);
        if (le32_get_bits(section->w1, FWSECTION_HDR_W1_CHECKSUM))
            section_info->len += FWDL_SECTION_CHKSUM_LEN;
        section_info->redl = le32_get_bits(section->w1, FWSECTION_HDR_W1_REDL);
        section_info->dladdr =
            le32_get_bits(section->w0, FWSECTION_HDR_W0_DL_ADDR) & 0x1fffffff;
        section_info->addr = bin;
        bin += section_info->len;
        section_info++;
    }

    if (fw_end != bin + mssc_len) {
        rtw89_err(rtwdev, "[ERR]fw bin size\n");
        return -EINVAL;
    }

    return 0;
}

static int rtw89_fw_hdr_parser(struct rtw89_dev *rtwdev,
                   const struct rtw89_fw_suit *fw_suit,
                   struct rtw89_fw_bin_info *info)
{
    const u8 *fw = fw_suit->data;
    u32 len = fw_suit->size;

    if (!fw || !len) {
        rtw89_err(rtwdev, "fw type %d isn't recognized\n", fw_suit->type);
        return -ENOENT;
    }

    switch (fw_suit->hdr_ver) {
    case 0:
        return rtw89_fw_hdr_parser_v0(rtwdev, fw, len, info);
    default:
        rtw89_err(rtwdev, "firmware header version %u is not one this driver knows\n", fw_suit->hdr_ver);
        return -ENOENT;
    }
}

static
int rtw89_mfw_recognize(struct rtw89_dev *rtwdev, enum rtw89_fw_type type,
            struct rtw89_fw_suit *fw_suit, bool nowarn)
{
    struct rtw89_fw_info *fw_info = &rtwdev->fw;
    const u8 *mfw = fw_info->file;
    u32 mfw_len = fw_info->file_size;
    const struct rtw89_mfw_hdr *mfw_hdr = (const struct rtw89_mfw_hdr *)mfw;
    const struct rtw89_mfw_info *mfw_info = NULL, *tmp;
    int i;

    if (mfw_hdr->sig != RTW89_MFW_SIG) {
        rtw89_debug(rtwdev, RTW89_DBG_FW, "use legacy firmware\n");
        /* legacy firmware support normal type only */
        if (type != RTW89_FW_NORMAL)
            return -EINVAL;
        fw_suit->data = mfw;
        fw_suit->size = mfw_len;
        return 0;
    }

    /* The entries must lie within the file: the only check here that
     * Linux leaves to request_firmware()'s caller. */
    if (sizeof(*mfw_hdr) + (u32)mfw_hdr->fw_nr * sizeof(mfw_hdr->info[0]) > mfw_len) {
        rtw89_err(rtwdev, "firmware file: %u entries do not fit in %u bytes\n", mfw_hdr->fw_nr, mfw_len);
        return -EINVAL;
    }

    for (i = 0; i < mfw_hdr->fw_nr; i++) {
        tmp = &mfw_hdr->info[i];
        if (tmp->type != type)
            continue;

        if (type == RTW89_FW_LOGFMT) {
            mfw_info = tmp;
            goto found;
        }

        /* Version order of WiFi firmware in firmware file are not in order,
         * pass all firmware to find the equal or less but closest version.
         */
        if (tmp->cv <= rtwdev->hal.cv && !tmp->mp) {
            if (!mfw_info || mfw_info->cv < tmp->cv)
                mfw_info = tmp;
        }
    }

    if (mfw_info)
        goto found;

    if (!nowarn)
        rtw89_err(rtwdev, "no suitable firmware found\n");
    return -ENOENT;

found:
    if ((u64)le32_to_cpu(mfw_info->shift) + le32_to_cpu(mfw_info->size) > mfw_len ||
        le32_to_cpu(mfw_info->size) < sizeof(struct rtw89_fw_hdr)) {
        rtw89_err(rtwdev, "firmware file: image of type %u at %u, %u bytes, is outside the file's %u\n",
                  type, le32_to_cpu(mfw_info->shift), le32_to_cpu(mfw_info->size), mfw_len);
        return -EINVAL;
    }
    fw_suit->data = mfw + le32_to_cpu(mfw_info->shift);
    fw_suit->size = le32_to_cpu(mfw_info->size);
    return 0;
}

static void rtw89_fw_update_ver_v0(struct rtw89_dev *rtwdev,
                   struct rtw89_fw_suit *fw_suit,
                   const struct rtw89_fw_hdr *hdr)
{
    fw_suit->major_ver = le32_get_bits(hdr->w1, FW_HDR_W1_MAJOR_VERSION);
    fw_suit->minor_ver = le32_get_bits(hdr->w1, FW_HDR_W1_MINOR_VERSION);
    fw_suit->sub_ver = le32_get_bits(hdr->w1, FW_HDR_W1_SUBVERSION);
    fw_suit->sub_idex = le32_get_bits(hdr->w1, FW_HDR_W1_SUBINDEX);
    fw_suit->commitid = le32_get_bits(hdr->w2, FW_HDR_W2_COMMITID);
    fw_suit->build_year = le32_get_bits(hdr->w5, FW_HDR_W5_YEAR);
    fw_suit->build_mon = le32_get_bits(hdr->w4, FW_HDR_W4_MONTH);
    fw_suit->build_date = le32_get_bits(hdr->w4, FW_HDR_W4_DATE);
    fw_suit->build_hour = le32_get_bits(hdr->w4, FW_HDR_W4_HOUR);
    fw_suit->build_min = le32_get_bits(hdr->w4, FW_HDR_W4_MIN);
    fw_suit->cmd_ver = le32_get_bits(hdr->w7, FW_HDR_W7_CMD_VERSERION);
}

static int rtw89_fw_update_ver(struct rtw89_dev *rtwdev,
                   enum rtw89_fw_type type,
                   struct rtw89_fw_suit *fw_suit)
{
    const struct rtw89_fw_hdr *v0 = (const struct rtw89_fw_hdr *)fw_suit->data;

    if (type == RTW89_FW_LOGFMT)
        return 0;

    fw_suit->type = type;
    fw_suit->hdr_ver = le32_get_bits(v0->w3, FW_HDR_W3_HDR_VER);

    switch (fw_suit->hdr_ver) {
    case 0:
        rtw89_fw_update_ver_v0(rtwdev, fw_suit, v0);
        break;
    default:
        rtw89_err(rtwdev, "Unknown firmware header version %u\n",
              fw_suit->hdr_ver);
        return -ENOENT;
    }

    rtw89_info(rtwdev,
           "Firmware version %u.%u.%u.%u (%08x), cmd version %u, type %u\n",
           fw_suit->major_ver, fw_suit->minor_ver, fw_suit->sub_ver,
           fw_suit->sub_idex, fw_suit->commitid, fw_suit->cmd_ver, type);

    return 0;
}

static
int __rtw89_fw_recognize(struct rtw89_dev *rtwdev, enum rtw89_fw_type type,
             bool nowarn)
{
    struct rtw89_fw_suit *fw_suit = rtw89_fw_suit_get(rtwdev, type);
    int ret;

    ret = rtw89_mfw_recognize(rtwdev, type, fw_suit, nowarn);
    if (ret)
        return ret;

    return rtw89_fw_update_ver(rtwdev, type, fw_suit);
}

void rtw89_h2c_pkt_set_hdr(struct rtw89_dev *rtwdev, struct sk_buff *skb,
               u8 type, u8 cat, u8 class, u8 func,
               bool rack, bool dack, u32 len)
{
    struct fwcmd_hdr *hdr;

    hdr = (struct fwcmd_hdr *)skb_push(skb, 8);

    if (!(rtwdev->fw.h2c_seq % 4))
        rack = true;
    hdr->hdr0 = cpu_to_le32(FIELD_PREP(H2C_HDR_DEL_TYPE, type) |
                FIELD_PREP(H2C_HDR_CAT, cat) |
                FIELD_PREP(H2C_HDR_CLASS, class) |
                FIELD_PREP(H2C_HDR_FUNC, func) |
                FIELD_PREP(H2C_HDR_H2C_SEQ, rtwdev->fw.h2c_seq));

    hdr->hdr1 = cpu_to_le32(FIELD_PREP(H2C_HDR_TOTAL_LEN,
                       len + H2C_HEADER_LEN) |
                (rack ? H2C_HDR_REC_ACK : 0) |
                (dack ? H2C_HDR_DONE_ACK : 0));

    rtwdev->fw.h2c_seq++;
}

static void rtw89_h2c_pkt_set_hdr_fwdl(struct rtw89_dev *rtwdev,
                       struct sk_buff *skb,
                       u8 type, u8 cat, u8 class, u8 func,
                       u32 len)
{
    struct fwcmd_hdr *hdr;

    hdr = (struct fwcmd_hdr *)skb_push(skb, 8);

    hdr->hdr0 = cpu_to_le32(FIELD_PREP(H2C_HDR_DEL_TYPE, type) |
                FIELD_PREP(H2C_HDR_CAT, cat) |
                FIELD_PREP(H2C_HDR_CLASS, class) |
                FIELD_PREP(H2C_HDR_FUNC, func) |
                FIELD_PREP(H2C_HDR_H2C_SEQ, rtwdev->fw.h2c_seq));

    hdr->hdr1 = cpu_to_le32(FIELD_PREP(H2C_HDR_TOTAL_LEN,
                       len + H2C_HEADER_LEN));
}

static u32 __rtw89_fw_download_tweak_hdr_v0(struct rtw89_dev *rtwdev,
                        struct rtw89_fw_bin_info *info,
                        struct rtw89_fw_hdr *fw_hdr)
{
    le32p_replace_bits(&fw_hdr->w7, FWDL_SECTION_PER_PKT_LEN,
               FW_HDR_W7_PART_SIZE);

    return 0;
}

static int __rtw89_fw_download_hdr(struct rtw89_dev *rtwdev,
                   const struct rtw89_fw_suit *fw_suit,
                   struct rtw89_fw_bin_info *info)
{
    u32 len = info->hdr_len - info->dynamic_hdr_len;
    const u8 *fw = fw_suit->data;
    struct rtw89_fw_hdr *fw_hdr;
    struct sk_buff *skb;
    u32 truncated;
    u32 ret = 0;

    skb = rtw89_fw_h2c_alloc_skb_with_hdr(rtwdev, len);
    if (!skb) {
        rtw89_err(rtwdev, "failed to alloc skb for fw hdr dl\n");
        return -ENOMEM;
    }

    skb_put_data(skb, fw, len);

    switch (fw_suit->hdr_ver) {
    case 0:
        fw_hdr = (struct rtw89_fw_hdr *)skb->data;
        truncated = __rtw89_fw_download_tweak_hdr_v0(rtwdev, info, fw_hdr);
        break;
    default:
        ret = -EOPNOTSUPP;
        goto fail;
    }

    if (truncated) {
        len -= truncated;
        skb_trim(skb, len);
    }

    rtw89_h2c_pkt_set_hdr_fwdl(rtwdev, skb, FWCMD_TYPE_H2C,
                   H2C_CAT_MAC, H2C_CL_MAC_FWDL,
                   H2C_FUNC_MAC_FWHDR_DL, len);

    ret = rtw89_h2c_tx(rtwdev, skb, false);
    if (ret) {
        rtw89_err(rtwdev, "failed to send h2c\n");
        ret = -1;
        goto fail;
    }

    return 0;
fail:
    dev_kfree_skb_any(skb);

    return ret;
}

static int rtw89_fw_download_hdr(struct rtw89_dev *rtwdev,
                 const struct rtw89_fw_suit *fw_suit,
                 struct rtw89_fw_bin_info *info)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    int ret;

    ret = __rtw89_fw_download_hdr(rtwdev, fw_suit, info);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]FW header download\n");
        return ret;
    }

    ret = mac->fwdl_check_path_ready(rtwdev, false);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]FWDL path ready\n");
        return ret;
    }

    rtw89_write32(rtwdev, R_AX_HALT_H2C_CTRL, 0);
    rtw89_write32(rtwdev, R_AX_HALT_C2H_CTRL, 0);

    return 0;
}

static int __rtw89_fw_download_main(struct rtw89_dev *rtwdev,
                    struct rtw89_fw_hdr_section_info *info)
{
    struct sk_buff *skb;
    const u8 *section = info->addr;
    u32 residue_len = info->len;
    bool copy_key = false;
    u32 pkt_len;
    int ret;

    if (info->ignore)
        return 0;

    if (info->key_addr && info->key_len) {
        if (info->len > FWDL_SECTION_PER_PKT_LEN || info->len < info->key_len)
            rtw89_warn(rtwdev, "ignore to copy key data because of len %d, %d, %d\n",
                   info->len, FWDL_SECTION_PER_PKT_LEN, info->key_len);
        else
            copy_key = true;
    }

    while (residue_len) {
        if (residue_len >= FWDL_SECTION_PER_PKT_LEN)
            pkt_len = FWDL_SECTION_PER_PKT_LEN;
        else
            pkt_len = residue_len;

        skb = rtw89_fw_h2c_alloc_skb_no_hdr(rtwdev, pkt_len);
        if (!skb) {
            rtw89_err(rtwdev, "failed to alloc skb for fw dl\n");
            return -ENOMEM;
        }
        skb_put_data(skb, section, pkt_len);

        if (copy_key)
            memcpy(skb->data + pkt_len - info->key_len,
                   info->key_addr, info->key_len);

        ret = rtw89_h2c_tx(rtwdev, skb, true);
        if (ret) {
            rtw89_err(rtwdev, "failed to send h2c\n");
            ret = -1;
            goto fail;
        }

        section += pkt_len;
        residue_len -= pkt_len;
    }

    return 0;
fail:
    dev_kfree_skb_any(skb);

    return ret;
}

static enum rtw89_fwdl_check_type
rtw89_fw_get_fwdl_chk_type_from_suit(struct rtw89_dev *rtwdev,
                     const struct rtw89_fw_suit *fw_suit)
{
    switch (fw_suit->type) {
    case RTW89_FW_BBMCU0:
        return RTW89_FWDL_CHECK_BB0_FWDL_DONE;
    case RTW89_FW_BBMCU1:
        return RTW89_FWDL_CHECK_BB1_FWDL_DONE;
    default:
        return RTW89_FWDL_CHECK_WCPU_FWDL_DONE;
    }
}

static int rtw89_fw_download_main(struct rtw89_dev *rtwdev,
                  const struct rtw89_fw_suit *fw_suit,
                  struct rtw89_fw_bin_info *info)
{
    struct rtw89_fw_hdr_section_info *section_info = info->section_info;
    const struct rtw89_chip_info *chip = rtwdev->chip;
    enum rtw89_fwdl_check_type chk_type;
    u8 section_num = info->section_num;
    int ret;

    while (section_num--) {
        ret = __rtw89_fw_download_main(rtwdev, section_info);
        if (ret)
            return ret;
        section_info++;
    }

    if (chip->chip_gen == RTW89_CHIP_AX)
        return 0;

    chk_type = rtw89_fw_get_fwdl_chk_type_from_suit(rtwdev, fw_suit);
    ret = rtw89_fw_check_rdy(rtwdev, chk_type);
    if (ret) {
        rtw89_warn(rtwdev, "failed to download firmware type %u\n",
               fw_suit->type);
        return ret;
    }

    return 0;
}

static void rtw89_fw_prog_cnt_dump(struct rtw89_dev *rtwdev)
{
    enum rtw89_chip_gen chip_gen = rtwdev->chip->chip_gen;
    u32 addr = R_AX_DBG_PORT_SEL;
    u32 val32;
    u16 index;

    if (chip_gen == RTW89_CHIP_BE) {
        addr = R_BE_WLCPU_PORT_PC;
        goto dump;
    }

    rtw89_write32(rtwdev, R_AX_DBG_CTRL,
              FIELD_PREP(B_AX_DBG_SEL0, FW_PROG_CNTR_DBG_SEL) |
              FIELD_PREP(B_AX_DBG_SEL1, FW_PROG_CNTR_DBG_SEL));
    rtw89_write32_mask(rtwdev, R_AX_SYS_STATUS1, B_AX_SEL_0XC0_MASK, MAC_DBG_SEL);

dump:
    for (index = 0; index < 15; index++) {
        val32 = rtw89_read32(rtwdev, addr);
        rtw89_err(rtwdev, "[ERR]fw PC = 0x%x\n", val32);
        fsleep(10);
    }
}

static void rtw89_fw_dl_fail_dump(struct rtw89_dev *rtwdev)
{
    u32 val32;

    val32 = rtw89_read32(rtwdev, R_AX_WCPU_FW_CTRL);
    rtw89_err(rtwdev, "[ERR]fwdl 0x1E0 = 0x%x\n", val32);

    val32 = rtw89_read32(rtwdev, R_AX_BOOT_DBG);
    rtw89_err(rtwdev, "[ERR]fwdl 0x83F0 = 0x%x\n", val32);

    rtw89_fw_prog_cnt_dump(rtwdev);
}

static int rtw89_fw_download_suit(struct rtw89_dev *rtwdev,
                  struct rtw89_fw_suit *fw_suit)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    struct rtw89_fw_bin_info info = {};
    int ret;

    ret = rtw89_fw_hdr_parser(rtwdev, fw_suit, &info);
    if (ret) {
        rtw89_err(rtwdev, "parse fw header fail\n");
        return ret;
    }


    ret = mac->fwdl_check_path_ready(rtwdev, true);
    if (ret) {
        rtw89_err(rtwdev, "[ERR]H2C path ready\n");
        return ret;
    }

    ret = rtw89_fw_download_hdr(rtwdev, fw_suit, &info);
    if (ret)
        return ret;

    ret = rtw89_fw_download_main(rtwdev, fw_suit, &info);
    if (ret)
        return ret;

    return 0;
}

static
int __rtw89_fw_download(struct rtw89_dev *rtwdev, enum rtw89_fw_type type,
            bool include_bb)
{
    const struct rtw89_mac_gen_def *mac = rtwdev->chip->mac_def;
    struct rtw89_fw_info *fw_info = &rtwdev->fw;
    struct rtw89_fw_suit *fw_suit = rtw89_fw_suit_get(rtwdev, type);
    u8 bbmcu_nr = rtwdev->chip->bbmcu_nr;
    int ret;
    int i;

    mac->disable_cpu(rtwdev);
    ret = mac->fwdl_enable_wcpu(rtwdev, 0, true, include_bb);
    if (ret)
        return ret;

    ret = rtw89_fw_download_suit(rtwdev, fw_suit);
    if (ret)
        goto fwdl_err;

    /* No BB MCU images: the 8852B has no baseband processor. */
    (void)bbmcu_nr, (void)i;

    fw_info->h2c_seq = 0;
    fw_info->rec_seq = 0;
    fw_info->h2c_counter = 0;
    fw_info->c2h_counter = 0;
    rtwdev->mac.rpwm_seq_num = RPWM_SEQ_NUM_MAX;
    rtwdev->mac.cpwm_seq_num = CPWM_SEQ_NUM_MAX;

    mdelay(5);

    ret = rtw89_fw_check_rdy(rtwdev, RTW89_FWDL_CHECK_FREERTOS_DONE);
    if (ret) {
        rtw89_warn(rtwdev, "download firmware fail\n");
        goto fwdl_err;
    }

    return ret;

fwdl_err:
    rtw89_fw_dl_fail_dump(rtwdev);
    return ret;
}

/* Linux's five tries, each logged when it fails, and the time it took
 * when one does not. */
int rtw89_fw_download(struct rtw89_dev *rtwdev, enum rtw89_fw_type type,
              bool include_bb)
{
    const struct rtw89_fw_suit *fw_suit = &rtwdev->fw.normal;
    const u64 start = rtw89_now_us();
    int retry;
    int ret;

    for (retry = 0; retry < 5; retry++) {
        ret = __rtw89_fw_download(rtwdev, type, include_bb);
        if (!ret) {
            klog("[rtw89] firmware %u.%u.%u.%u downloaded and running in %llu ms%s\n", fw_suit->major_ver,
                 fw_suit->minor_ver, fw_suit->sub_ver, fw_suit->sub_idex, (rtw89_now_us() - start) / 1000,
                 retry ? " (after retrying)" : "");
            return 0;
        }
        rtw89_warn(rtwdev, "firmware download, try %d of 5, failed: %d\n", retry + 1, ret);
    }

    rtw89_err(rtwdev, "firmware download failed five times: last error %d, after %llu ms\n", ret,
          (rtw89_now_us() - start) / 1000);
    return ret;
}

int rtw89_fw_h2c_cam(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif,
             struct rtw89_sta *rtwsta, const u8 *scan_mac_addr)
{
    struct sk_buff *skb;
    int ret;

    skb = rtw89_fw_h2c_alloc_skb_with_hdr(rtwdev, H2C_CAM_LEN);
    if (!skb) {
        rtw89_err(rtwdev, "failed to alloc skb for fw dl\n");
        return -ENOMEM;
    }
    skb_put(skb, H2C_CAM_LEN);
    rtw89_cam_fill_addr_cam_info(rtwdev, rtwvif, rtwsta, scan_mac_addr, skb->data);
    rtw89_cam_fill_bssid_cam_info(rtwdev, rtwvif, rtwsta, skb->data);

    rtw89_h2c_pkt_set_hdr(rtwdev, skb, FWCMD_TYPE_H2C,
                  H2C_CAT_MAC,
                  H2C_CL_MAC_ADDR_CAM_UPDATE,
                  H2C_FUNC_MAC_ADDR_CAM_UPD, 0, 1,
                  H2C_CAM_LEN);

    ret = rtw89_h2c_tx(rtwdev, skb, false);
    if (ret) {
        rtw89_err(rtwdev, "failed to send h2c\n");
        goto fail;
    }

    return 0;
fail:
    dev_kfree_skb_any(skb);

    return ret;
}

int rtw89_fw_h2c_fw_log(struct rtw89_dev *rtwdev, bool enable)
{
    struct sk_buff *skb;
    u32 comp = 0;
    int ret;

    if (enable)
        comp = BIT(RTW89_FW_LOG_COMP_INIT) | BIT(RTW89_FW_LOG_COMP_TASK) |
               BIT(RTW89_FW_LOG_COMP_PS) | BIT(RTW89_FW_LOG_COMP_ERROR) |
               BIT(RTW89_FW_LOG_COMP_SCAN);

    skb = rtw89_fw_h2c_alloc_skb_with_hdr(rtwdev, H2C_LOG_CFG_LEN);
    if (!skb) {
        rtw89_err(rtwdev, "failed to alloc skb for fw log cfg\n");
        return -ENOMEM;
    }

    skb_put(skb, H2C_LOG_CFG_LEN);
    SET_LOG_CFG_LEVEL(skb->data, RTW89_FW_LOG_LEVEL_LOUD);
    SET_LOG_CFG_PATH(skb->data, BIT(RTW89_FW_LOG_LEVEL_C2H));
    SET_LOG_CFG_COMP(skb->data, comp);
    SET_LOG_CFG_COMP_EXT(skb->data, 0);

    rtw89_h2c_pkt_set_hdr(rtwdev, skb, FWCMD_TYPE_H2C,
                  H2C_CAT_MAC,
                  H2C_CL_FW_INFO,
                  H2C_FUNC_LOG_CFG, 0, 0,
                  H2C_LOG_CFG_LEN);

    ret = rtw89_h2c_tx(rtwdev, skb, false);
    if (ret) {
        rtw89_err(rtwdev, "failed to send h2c\n");
        goto fail;
    }

    return 0;
fail:
    dev_kfree_skb_any(skb);

    return ret;
}

static void __rtw89_fw_h2c_set_tx_path(struct rtw89_dev *rtwdev,
                       struct sk_buff *skb)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    struct rtw89_hal *hal = &rtwdev->hal;
    u8 ntx_path;
    u8 map_b;

    if (chip->rf_path_num == 1) {
        ntx_path = RF_A;
        map_b = 0;
    } else {
        ntx_path = hal->antenna_tx ? hal->antenna_tx : RF_B;
        map_b = hal->antenna_tx == RF_AB ? 1 : 0;
    }

    SET_CMC_TBL_NTX_PATH_EN(skb->data, ntx_path);
    SET_CMC_TBL_PATH_MAP_A(skb->data, 0);
    SET_CMC_TBL_PATH_MAP_B(skb->data, map_b);
    SET_CMC_TBL_PATH_MAP_C(skb->data, 0);
    SET_CMC_TBL_PATH_MAP_D(skb->data, 0);
}

int rtw89_fw_h2c_default_cmac_tbl(struct rtw89_dev *rtwdev,
                  struct rtw89_vif *rtwvif,
                  struct rtw89_sta *rtwsta)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    u8 macid = rtwsta ? rtwsta->mac_id : rtwvif->mac_id;
    struct sk_buff *skb;
    int ret;

    skb = rtw89_fw_h2c_alloc_skb_with_hdr(rtwdev, H2C_CMC_TBL_LEN);
    if (!skb) {
        rtw89_err(rtwdev, "failed to alloc skb for fw dl\n");
        return -ENOMEM;
    }
    skb_put(skb, H2C_CMC_TBL_LEN);
    SET_CTRL_INFO_MACID(skb->data, macid);
    SET_CTRL_INFO_OPERATION(skb->data, 1);
    if (chip->h2c_cctl_func_id == H2C_FUNC_MAC_CCTLINFO_UD) {
        SET_CMC_TBL_TXPWR_MODE(skb->data, 0);
        __rtw89_fw_h2c_set_tx_path(rtwdev, skb);
        SET_CMC_TBL_ANTSEL_A(skb->data, 0);
        SET_CMC_TBL_ANTSEL_B(skb->data, 0);
        SET_CMC_TBL_ANTSEL_C(skb->data, 0);
        SET_CMC_TBL_ANTSEL_D(skb->data, 0);
    }
    SET_CMC_TBL_DOPPLER_CTRL(skb->data, 0);
    SET_CMC_TBL_TXPWR_TOLERENCE(skb->data, 0);
    if (rtwvif->net_type == RTW89_NET_TYPE_AP_MODE)
        SET_CMC_TBL_DATA_DCM(skb->data, 0);

    rtw89_h2c_pkt_set_hdr(rtwdev, skb, FWCMD_TYPE_H2C,
                  H2C_CAT_MAC, H2C_CL_MAC_FR_EXCHG,
                  chip->h2c_cctl_func_id, 0, 1,
                  H2C_CMC_TBL_LEN);

    ret = rtw89_h2c_tx(rtwdev, skb, false);
    if (ret) {
        rtw89_err(rtwdev, "failed to send h2c\n");
        goto fail;
    }

    return 0;
fail:
    dev_kfree_skb_any(skb);

    return ret;
}

/* The station's peer is not an HE one here (the station joins as a legacy
 * or HT client), so its packet padding is none, as Linux finds it for a
 * peer without HE capabilities; and it is never P2P. */
int rtw89_fw_h2c_assoc_cmac_tbl(struct rtw89_dev *rtwdev,
                struct rtw89_vif *rtwvif,
                struct rtw89_sta *rtwsta)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    const struct rtw89_chan *chan = rtw89_chan_get(rtwdev,
                               rtwvif->chanctx_idx);
    struct sk_buff *skb;
    u8 pads[RTW89_PPE_BW_NUM];
    u8 mac_id = rtwsta ? rtwsta->mac_id : rtwvif->mac_id;
    u16 lowest_rate;
    int ret;

    memset(pads, 0, sizeof(pads));

    if (chan->band_type == RTW89_BAND_2G)
        lowest_rate = RTW89_HW_RATE_CCK1;
    else
        lowest_rate = RTW89_HW_RATE_OFDM6;

    skb = rtw89_fw_h2c_alloc_skb_with_hdr(rtwdev, H2C_CMC_TBL_LEN);
    if (!skb) {
        rtw89_err(rtwdev, "failed to alloc skb for fw dl\n");
        return -ENOMEM;
    }
    skb_put(skb, H2C_CMC_TBL_LEN);
    SET_CTRL_INFO_MACID(skb->data, mac_id);
    SET_CTRL_INFO_OPERATION(skb->data, 1);
    SET_CMC_TBL_DISRTSFB(skb->data, 1);
    SET_CMC_TBL_DISDATAFB(skb->data, 1);
    SET_CMC_TBL_RTS_RTY_LOWEST_RATE(skb->data, lowest_rate);
    SET_CMC_TBL_RTS_TXCNT_LMT_SEL(skb->data, 0);
    SET_CMC_TBL_DATA_TXCNT_LMT_SEL(skb->data, 0);
    SET_CMC_TBL_ULDL(skb->data, 1); /* a station */
    SET_CMC_TBL_MULTI_PORT_ID(skb->data, rtwvif->port);
    if (chip->h2c_cctl_func_id == H2C_FUNC_MAC_CCTLINFO_UD_V1) {
        SET_CMC_TBL_NOMINAL_PKT_PADDING_V1(skb->data, pads[RTW89_CHANNEL_WIDTH_20]);
        SET_CMC_TBL_NOMINAL_PKT_PADDING40_V1(skb->data, pads[RTW89_CHANNEL_WIDTH_40]);
        SET_CMC_TBL_NOMINAL_PKT_PADDING80_V1(skb->data, pads[RTW89_CHANNEL_WIDTH_80]);
        SET_CMC_TBL_NOMINAL_PKT_PADDING160_V1(skb->data, pads[RTW89_CHANNEL_WIDTH_160]);
    } else if (chip->h2c_cctl_func_id == H2C_FUNC_MAC_CCTLINFO_UD) {
        SET_CMC_TBL_NOMINAL_PKT_PADDING(skb->data, pads[RTW89_CHANNEL_WIDTH_20]);
        SET_CMC_TBL_NOMINAL_PKT_PADDING40(skb->data, pads[RTW89_CHANNEL_WIDTH_40]);
        SET_CMC_TBL_NOMINAL_PKT_PADDING80(skb->data, pads[RTW89_CHANNEL_WIDTH_80]);
        SET_CMC_TBL_NOMINAL_PKT_PADDING160(skb->data, pads[RTW89_CHANNEL_WIDTH_160]);
    }
    if (rtwsta)
        SET_CMC_TBL_BSR_QUEUE_SIZE_FORMAT(skb->data, 0);
    if (rtwvif->net_type == RTW89_NET_TYPE_AP_MODE)
        SET_CMC_TBL_DATA_DCM(skb->data, 0);

    rtw89_h2c_pkt_set_hdr(rtwdev, skb, FWCMD_TYPE_H2C,
                  H2C_CAT_MAC, H2C_CL_MAC_FR_EXCHG,
                  chip->h2c_cctl_func_id, 0, 1,
                  H2C_CMC_TBL_LEN);

    ret = rtw89_h2c_tx(rtwdev, skb, false);
    if (ret) {
        rtw89_err(rtwdev, "failed to send h2c\n");
        goto fail;
    }

    return 0;
fail:
    dev_kfree_skb_any(skb);

    return ret;
}

int rtw89_fw_h2c_role_maintain(struct rtw89_dev *rtwdev,
                   struct rtw89_vif *rtwvif,
                   struct rtw89_sta *rtwsta,
                   enum rtw89_upd_mode upd_mode)
{
    struct sk_buff *skb;
    u8 mac_id = rtwsta ? rtwsta->mac_id : rtwvif->mac_id;
    u8 self_role;
    int ret;

    if (rtwvif->net_type == RTW89_NET_TYPE_AP_MODE) {
        if (rtwsta)
            self_role = RTW89_SELF_ROLE_AP_CLIENT;
        else
            self_role = rtwvif->self_role;
    } else {
        self_role = rtwvif->self_role;
    }

    skb = rtw89_fw_h2c_alloc_skb_with_hdr(rtwdev, H2C_ROLE_MAINTAIN_LEN);
    if (!skb) {
        rtw89_err(rtwdev, "failed to alloc skb for h2c join\n");
        return -ENOMEM;
    }
    skb_put(skb, H2C_ROLE_MAINTAIN_LEN);
    SET_FWROLE_MAINTAIN_MACID(skb->data, mac_id);
    SET_FWROLE_MAINTAIN_SELF_ROLE(skb->data, self_role);
    SET_FWROLE_MAINTAIN_UPD_MODE(skb->data, upd_mode);
    SET_FWROLE_MAINTAIN_WIFI_ROLE(skb->data, rtwvif->wifi_role);

    rtw89_h2c_pkt_set_hdr(rtwdev, skb, FWCMD_TYPE_H2C,
                  H2C_CAT_MAC, H2C_CL_MAC_MEDIA_RPT,
                  H2C_FUNC_MAC_FWROLE_MAINTAIN, 0, 1,
                  H2C_ROLE_MAINTAIN_LEN);

    ret = rtw89_h2c_tx(rtwdev, skb, false);
    if (ret) {
        rtw89_err(rtwdev, "failed to send h2c\n");
        goto fail;
    }

    return 0;
fail:
    dev_kfree_skb_any(skb);

    return ret;
}

int rtw89_fw_h2c_join_info(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif,
               struct rtw89_sta *rtwsta, bool dis_conn)
{
    struct sk_buff *skb;
    u8 mac_id = rtwsta ? rtwsta->mac_id : rtwvif->mac_id;
    u8 self_role = rtwvif->self_role;
    u8 net_type = rtwvif->net_type;
    struct rtw89_h2c_join *h2c;
    u32 len = sizeof(*h2c);
    int ret;

    if (net_type == RTW89_NET_TYPE_AP_MODE && rtwsta) {
        self_role = RTW89_SELF_ROLE_AP_CLIENT;
        net_type = dis_conn ? RTW89_NET_TYPE_NO_LINK : net_type;
    }

    skb = rtw89_fw_h2c_alloc_skb_with_hdr(rtwdev, len);
    if (!skb) {
        rtw89_err(rtwdev, "failed to alloc skb for h2c join\n");
        return -ENOMEM;
    }
    skb_put(skb, len);
    h2c = (struct rtw89_h2c_join *)skb->data;

    h2c->w0 = le32_encode_bits(mac_id, RTW89_H2C_JOININFO_W0_MACID) |
          le32_encode_bits(dis_conn, RTW89_H2C_JOININFO_W0_OP) |
          le32_encode_bits(rtwvif->mac_idx, RTW89_H2C_JOININFO_W0_BAND) |
          le32_encode_bits(rtwvif->wmm, RTW89_H2C_JOININFO_W0_WMM) |
          le32_encode_bits(rtwvif->trigger, RTW89_H2C_JOININFO_W0_TGR) |
          le32_encode_bits(0, RTW89_H2C_JOININFO_W0_ISHESTA) |
          le32_encode_bits(0, RTW89_H2C_JOININFO_W0_DLBW) |
          le32_encode_bits(0, RTW89_H2C_JOININFO_W0_TF_MAC_PAD) |
          le32_encode_bits(0, RTW89_H2C_JOININFO_W0_DL_T_PE) |
          le32_encode_bits(rtwvif->port, RTW89_H2C_JOININFO_W0_PORT_ID) |
          le32_encode_bits(net_type, RTW89_H2C_JOININFO_W0_NET_TYPE) |
          le32_encode_bits(rtwvif->wifi_role, RTW89_H2C_JOININFO_W0_WIFI_ROLE) |
          le32_encode_bits(self_role, RTW89_H2C_JOININFO_W0_SELF_ROLE);

    /* (the v1 format, with its station type, is for BE chips) */
    rtw89_h2c_pkt_set_hdr(rtwdev, skb, FWCMD_TYPE_H2C,
                  H2C_CAT_MAC, H2C_CL_MAC_MEDIA_RPT,
                  H2C_FUNC_MAC_JOININFO, 0, 1,
                  len);

    ret = rtw89_h2c_tx(rtwdev, skb, false);
    if (ret) {
        rtw89_err(rtwdev, "failed to send h2c\n");
        goto fail;
    }

    return 0;
fail:
    dev_kfree_skb_any(skb);

    return ret;
}

int rtw89_fw_h2c_macid_pause(struct rtw89_dev *rtwdev, u8 sh, u8 grp,
                 bool pause)
{
    struct rtw89_fw_macid_pause_sleep_grp *h2c_new;
    struct rtw89_fw_macid_pause_grp *h2c;
    __le32 set = cpu_to_le32(BIT(sh));
    u8 h2c_macid_pause_id;
    struct sk_buff *skb;
    u32 len;
    int ret;

    if (RTW89_CHK_FW_FEATURE(MACID_PAUSE_SLEEP, &rtwdev->fw)) {
        h2c_macid_pause_id = H2C_FUNC_MAC_MACID_PAUSE_SLEEP;
        len = sizeof(*h2c_new);
    } else {
        h2c_macid_pause_id = H2C_FUNC_MAC_MACID_PAUSE;
        len = sizeof(*h2c);
    }

    skb = rtw89_fw_h2c_alloc_skb_with_hdr(rtwdev, len);
    if (!skb) {
        rtw89_err(rtwdev, "failed to alloc skb for h2c macid pause\n");
        return -ENOMEM;
    }
    skb_put(skb, len);

    if (h2c_macid_pause_id == H2C_FUNC_MAC_MACID_PAUSE_SLEEP) {
        h2c_new = (struct rtw89_fw_macid_pause_sleep_grp *)skb->data;

        h2c_new->n[0].pause_mask_grp[grp] = set;
        h2c_new->n[0].sleep_mask_grp[grp] = set;
        if (pause) {
            h2c_new->n[0].pause_grp[grp] = set;
            h2c_new->n[0].sleep_grp[grp] = set;
        }
    } else {
        h2c = (struct rtw89_fw_macid_pause_grp *)skb->data;

        h2c->mask_grp[grp] = set;
        if (pause)
            h2c->pause_grp[grp] = set;
    }

    rtw89_h2c_pkt_set_hdr(rtwdev, skb, FWCMD_TYPE_H2C,
                  H2C_CAT_MAC, H2C_CL_MAC_FW_OFLD,
                  h2c_macid_pause_id, 1, 0,
                  len);

    ret = rtw89_h2c_tx(rtwdev, skb, false);
    if (ret) {
        rtw89_err(rtwdev, "failed to send h2c\n");
        goto fail;
    }

    return 0;
fail:
    dev_kfree_skb_any(skb);

    return ret;
}

int rtw89_fw_h2c_set_ofld_cfg(struct rtw89_dev *rtwdev)
{
    static const u8 cfg[] = {0x09, 0x00, 0x00, 0x00, 0x5e, 0x00, 0x00, 0x00};
    struct sk_buff *skb;
    int ret;

    skb = rtw89_fw_h2c_alloc_skb_with_hdr(rtwdev, H2C_OFLD_CFG_LEN);
    if (!skb) {
        rtw89_err(rtwdev, "failed to alloc skb for h2c ofld\n");
        return -ENOMEM;
    }
    skb_put_data(skb, cfg, H2C_OFLD_CFG_LEN);

    rtw89_h2c_pkt_set_hdr(rtwdev, skb, FWCMD_TYPE_H2C,
                  H2C_CAT_MAC, H2C_CL_MAC_FW_OFLD,
                  H2C_FUNC_OFLD_CFG, 0, 1,
                  H2C_OFLD_CFG_LEN);

    ret = rtw89_h2c_tx(rtwdev, skb, false);
    if (ret) {
        rtw89_err(rtwdev, "failed to send h2c\n");
        goto fail;
    }

    return 0;
fail:
    dev_kfree_skb_any(skb);

    return ret;
}

int rtw89_fw_h2c_ra(struct rtw89_dev *rtwdev, struct rtw89_ra_info *ra, bool csi)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    struct rtw89_h2c_ra *h2c;
    u32 len = sizeof(*h2c);
    struct sk_buff *skb;
    int ret;

    (void)chip;
    skb = rtw89_fw_h2c_alloc_skb_with_hdr(rtwdev, len);
    if (!skb) {
        rtw89_err(rtwdev, "failed to alloc skb for h2c join\n");
        return -ENOMEM;
    }
    skb_put(skb, len);
    h2c = (struct rtw89_h2c_ra *)skb->data;
    rtw89_debug(rtwdev, RTW89_DBG_RA,
            "ra cmd msk: %llx ", ra->ra_mask);

    h2c->w0 = le32_encode_bits(ra->mode_ctrl, RTW89_H2C_RA_W0_MODE) |
          le32_encode_bits(ra->bw_cap, RTW89_H2C_RA_W0_BW_CAP) |
          le32_encode_bits(ra->macid, RTW89_H2C_RA_W0_MACID) |
          le32_encode_bits(ra->dcm_cap, RTW89_H2C_RA_W0_DCM) |
          le32_encode_bits(ra->er_cap, RTW89_H2C_RA_W0_ER) |
          le32_encode_bits(ra->init_rate_lv, RTW89_H2C_RA_W0_INIT_RATE_LV) |
          le32_encode_bits(ra->upd_all, RTW89_H2C_RA_W0_UPD_ALL) |
          le32_encode_bits(ra->en_sgi, RTW89_H2C_RA_W0_SGI) |
          le32_encode_bits(ra->ldpc_cap, RTW89_H2C_RA_W0_LDPC) |
          le32_encode_bits(ra->stbc_cap, RTW89_H2C_RA_W0_STBC) |
          le32_encode_bits(ra->ss_num, RTW89_H2C_RA_W0_SS_NUM) |
          le32_encode_bits(ra->giltf, RTW89_H2C_RA_W0_GILTF) |
          le32_encode_bits(ra->upd_bw_nss_mask, RTW89_H2C_RA_W0_UPD_BW_NSS_MASK) |
          le32_encode_bits(ra->upd_mask, RTW89_H2C_RA_W0_UPD_MASK);
    h2c->w1 = le32_encode_bits(ra->ra_mask, RTW89_H2C_RA_W1_RAMASK_LO32);
    h2c->w2 = le32_encode_bits(ra->ra_mask >> 32, RTW89_H2C_RA_W2_RAMASK_HI32);
    h2c->w3 = le32_encode_bits(ra->fix_giltf_en, RTW89_H2C_RA_W3_FIX_GILTF_EN) |
          le32_encode_bits(ra->fix_giltf, RTW89_H2C_RA_W3_FIX_GILTF);

    if (!csi)
        goto done;

    h2c->w2 |= le32_encode_bits(1, RTW89_H2C_RA_W2_BFEE_CSI_CTL);
    h2c->w3 |= le32_encode_bits(ra->band_num, RTW89_H2C_RA_W3_BAND_NUM) |
           le32_encode_bits(ra->cr_tbl_sel, RTW89_H2C_RA_W3_CR_TBL_SEL) |
           le32_encode_bits(ra->fixed_csi_rate_en, RTW89_H2C_RA_W3_FIXED_CSI_RATE_EN) |
           le32_encode_bits(ra->ra_csi_rate_en, RTW89_H2C_RA_W3_RA_CSI_RATE_EN) |
           le32_encode_bits(ra->csi_mcs_ss_idx, RTW89_H2C_RA_W3_FIXED_CSI_MCS_SS_IDX) |
           le32_encode_bits(ra->csi_mode, RTW89_H2C_RA_W3_FIXED_CSI_MODE) |
           le32_encode_bits(ra->csi_gi_ltf, RTW89_H2C_RA_W3_FIXED_CSI_GI_LTF) |
           le32_encode_bits(ra->csi_bw, RTW89_H2C_RA_W3_FIXED_CSI_BW);

done:
    rtw89_h2c_pkt_set_hdr(rtwdev, skb, FWCMD_TYPE_H2C,
                  H2C_CAT_OUTSRC, H2C_CL_OUTSRC_RA,
                  H2C_FUNC_OUTSRC_RA_MACIDCFG, 0, 0,
                  len);

    ret = rtw89_h2c_tx(rtwdev, skb, false);
    if (ret) {
        rtw89_err(rtwdev, "failed to send h2c\n");
        goto fail;
    }

    return 0;
fail:
    dev_kfree_skb_any(skb);

    return ret;
}

int rtw89_fw_h2c_rf_reg(struct rtw89_dev *rtwdev,
            struct rtw89_fw_h2c_rf_reg_info *info,
            u16 len, u8 page)
{
    struct sk_buff *skb;
    u8 class = info->rf_path == RF_PATH_A ?
           H2C_CL_OUTSRC_RF_REG_A : H2C_CL_OUTSRC_RF_REG_B;
    int ret;

    skb = rtw89_fw_h2c_alloc_skb_with_hdr(rtwdev, len);
    if (!skb) {
        rtw89_err(rtwdev, "failed to alloc skb for h2c rf reg\n");
        return -ENOMEM;
    }
    skb_put_data(skb, info->rtw89_phy_config_rf_h2c[page], len);

    rtw89_h2c_pkt_set_hdr(rtwdev, skb, FWCMD_TYPE_H2C,
                  H2C_CAT_OUTSRC, class, page, 0, 0,
                  len);

    ret = rtw89_h2c_tx(rtwdev, skb, false);
    if (ret) {
        rtw89_err(rtwdev, "failed to send h2c\n");
        goto fail;
    }

    return 0;
fail:
    dev_kfree_skb_any(skb);

    return ret;
}


/* -- the register mailbox: commands that do not go through DMA ---------------------- */

/* Linux's, unchanged but for its lock assertion. Used for the few
 * commands the firmware takes in registers - its capabilities, pausing
 * the scheduler's transmissions around a channel switch. */
static int rtw89_fw_write_h2c_reg(struct rtw89_dev *rtwdev,
                  struct rtw89_mac_h2c_info *info)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    struct rtw89_fw_info *fw_info = &rtwdev->fw;
    const u32 *h2c_reg = chip->h2c_regs;
    u8 i, val, len;
    int ret;

    ret = read_poll_timeout(rtw89_read8, val, val == 0, 1000, 5000, false,
                rtwdev, chip->h2c_ctrl_reg);
    if (ret) {
        rtw89_warn(rtwdev, "FW does not process h2c registers\n");
        return ret;
    }

    len = DIV_ROUND_UP(info->content_len + RTW89_H2CREG_HDR_LEN,
               sizeof(info->u.h2creg[0]));

    u32p_replace_bits(&info->u.hdr.w0, info->id, RTW89_H2CREG_HDR_FUNC_MASK);
    u32p_replace_bits(&info->u.hdr.w0, len, RTW89_H2CREG_HDR_LEN_MASK);

    for (i = 0; i < RTW89_H2CREG_MAX; i++)
        rtw89_write32(rtwdev, h2c_reg[i], info->u.h2creg[i]);

    fw_info->h2c_counter++;
    rtw89_write8_mask(rtwdev, chip->h2c_counter_reg.addr,
              chip->h2c_counter_reg.mask, fw_info->h2c_counter);
    rtw89_write8(rtwdev, chip->h2c_ctrl_reg, B_AX_H2CREG_TRIGGER);

    return 0;
}

static int rtw89_fw_read_c2h_reg(struct rtw89_dev *rtwdev,
                 struct rtw89_mac_c2h_info *info)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    struct rtw89_fw_info *fw_info = &rtwdev->fw;
    const u32 *c2h_reg = chip->c2h_regs;
    u32 ret;
    u8 i, val;

    info->id = RTW89_FWCMD_C2HREG_FUNC_NULL;

    ret = read_poll_timeout_atomic(rtw89_read8, val, val, 1,
                       RTW89_C2H_TIMEOUT, false, rtwdev,
                       chip->c2h_ctrl_reg);
    if (ret) {
        rtw89_warn(rtwdev, "c2h reg timeout\n");
        return ret;
    }

    for (i = 0; i < RTW89_C2HREG_MAX; i++)
        info->u.c2hreg[i] = rtw89_read32(rtwdev, c2h_reg[i]);

    rtw89_write8(rtwdev, chip->c2h_ctrl_reg, 0);

    info->id = u32_get_bits(info->u.hdr.w0, RTW89_C2HREG_HDR_FUNC_MASK);
    info->content_len =
        (u32_get_bits(info->u.hdr.w0, RTW89_C2HREG_HDR_LEN_MASK) << 2) -
        RTW89_C2HREG_HDR_LEN;

    fw_info->c2h_counter++;
    rtw89_write8_mask(rtwdev, chip->c2h_counter_reg.addr,
              chip->c2h_counter_reg.mask, fw_info->c2h_counter);

    return 0;
}

int rtw89_fw_msg_reg(struct rtw89_dev *rtwdev,
             struct rtw89_mac_h2c_info *h2c_info,
             struct rtw89_mac_c2h_info *c2h_info)
{
    u32 ret;

    if (!h2c_info && !c2h_info)
        return -EINVAL;

    if (!h2c_info)
        goto recv_c2h;

    ret = rtw89_fw_write_h2c_reg(rtwdev, h2c_info);
    if (ret)
        return ret;

recv_c2h:
    if (!c2h_info)
        return 0;

    ret = rtw89_fw_read_c2h_reg(rtwdev, c2h_info);
    if (ret)
        return ret;

    return 0;
}

/* -- sending a command --------------------------------------------------------------- */

/* Linux's rtw89_h2c_tx() (core.c), with the descriptor it builds for a
 * firmware command - rtw89_core_tx_update_desc_info() and its FWCMD case -
 * written out: channel 12, no WD page, the firmware-download bit for a
 * section of the image. Linux also takes a "sequence number" from bytes
 * 22-23 of the command as though it were an 802.11 header; the firmware
 * ignores it, but it is copied the same way so that the descriptor is
 * the one Linux sends. The bytes are copied into the channel's own DMA
 * buffer, so the socket buffer is freed here on success; on failure the
 * caller frees it, as in Linux. */
int rtw89_h2c_tx(struct rtw89_dev *rtwdev, struct sk_buff *skb, bool fwdl)
{
    struct rtw89_tx_desc_info desc_info = {0};
    int ret;

    if (!test_bit(RTW89_FLAG_POWERON, rtwdev->flags)) {
        rtw89_debug(rtwdev, RTW89_DBG_FW,
                "ignore h2c due to power is off with firmware state=%d\n",
                test_bit(RTW89_FLAG_FW_RDY, rtwdev->flags));
        dev_kfree_skb(skb);
        return 0;
    }

    if (skb->len >= 24)
        desc_info.seq = (u16)(((skb->data[22] | (u16)skb->data[23] << 8) & 0xfff0) >> 4);
    desc_info.pkt_size = skb->len;
    desc_info.is_bmc = false;
    desc_info.wd_page = false;
    desc_info.ch_dma = RTW89_DMA_H2C;
    desc_info.fw_dl = fwdl;

    ret = rtw89_pci_h2c_write(rtwdev, &desc_info, skb->data, skb->len);
    if (ret) {
        rtw89_err(rtwdev, "failed to transmit skb to HCI\n");
        return ret;
    }

    dev_kfree_skb_any(skb);
    return 0;
}

/* -- the file ------------------------------------------------------------------------- */

#define __DEF_FW_FEAT_COND(__cond, __op) \
static bool __fw_feat_cond_ ## __cond(u32 suit_ver_code, u32 comp_ver_code) \
{ \
    return suit_ver_code __op comp_ver_code; \
}

__DEF_FW_FEAT_COND(ge, >=); /* greater or equal */

struct __fw_feat_cfg {
    enum rtw89_core_chip_id chip_id;
    enum rtw89_fw_feature feature;
    u32 ver_code;
    bool (*cond)(u32 suit_ver_code, u32 comp_ver_code);
};

#define __CFG_FW_FEAT(_chip, _cond, _maj, _min, _sub, _idx, _feat) \
    { \
        .chip_id = _chip, \
        .feature = RTW89_FW_FEATURE_ ## _feat, \
        .ver_code = RTW89_FW_VER_CODE(_maj, _min, _sub, _idx), \
        .cond = __fw_feat_cond_ ## _cond, \
    }

/* Linux's table, the RTL8852B's rows. Nothing here depends on them yet
 * (no power saving, no scan offload); they are worked out so that the log
 * says what the firmware offers. */
static const struct __fw_feat_cfg fw_feat_tbl[] = {
    __CFG_FW_FEAT(RTL8852B, ge, 0, 29, 26, 0, NO_LPS_PG),
    __CFG_FW_FEAT(RTL8852B, ge, 0, 29, 26, 0, TX_WAKE),
    __CFG_FW_FEAT(RTL8852B, ge, 0, 29, 29, 0, CRASH_TRIGGER),
    __CFG_FW_FEAT(RTL8852B, ge, 0, 29, 29, 0, SCAN_OFFLOAD),
};

/* Linux's rtw89_fw_recognize(): the image for this chip's cut, the
 * "CE" build first (try_ce_fw), the plain one if there is none. The
 * WoWLAN image and the log formats are not needed here. */
int rtw89_fw_recognize_nyrf(struct rtw89_dev *rtwdev, const u8 *file, u32 size)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    const struct rtw89_fw_suit *fw_suit;
    u32 suit_ver_code;
    int ret;
    unsigned int i;

    rtwdev->fw.file = file;
    rtwdev->fw.file_size = size;
    if (size < sizeof(struct rtw89_mfw_hdr)) {
        rtw89_err(rtwdev, "firmware file: %u bytes is too short\n", size);
        return -EINVAL;
    }

    if (chip->try_ce_fw) {
        ret = __rtw89_fw_recognize(rtwdev, RTW89_FW_NORMAL_CE, true);
        if (!ret)
            goto normal_done;
    }

    ret = __rtw89_fw_recognize(rtwdev, RTW89_FW_NORMAL, false);
    if (ret)
        return ret;

normal_done:
    fw_suit = rtw89_fw_suit_get(rtwdev, RTW89_FW_NORMAL);
    suit_ver_code = RTW89_FW_SUIT_VER_CODE(fw_suit);
    for (i = 0; i < ARRAY_SIZE(fw_feat_tbl); i++) {
        const struct __fw_feat_cfg *ent = &fw_feat_tbl[i];

        if (chip->chip_id != ent->chip_id)
            continue;

        if (ent->cond(suit_ver_code, ent->ver_code))
            RTW89_SET_FW_FEATURE(ent->feature, &rtwdev->fw);
    }

    return 0;
}

/* -- reports from the firmware --------------------------------------------------------- */

/* What the firmware sends back on the receive ring (pci.c hands each one
 * here without its receive descriptor): Linux dispatches them by category,
 * class and function. A station that does not offload scans or power
 * saving needs none of them to work; they are counted, and the ones that
 * report a failure of a command are logged, since that is the first sign
 * of a command the firmware did not like. */
static u32 c2h_counts[3];
static u32 c2h_logged;

void rtw89_fw_c2h_nyrf(struct rtw89_dev *rtwdev, const u8 *data, u32 len)
{
    const struct rtw89_c2h_hdr *hdr = (const struct rtw89_c2h_hdr *)data;
    u8 category, class, func;

    if (len < sizeof(*hdr))
        return;

    category = le32_get_bits(hdr->w0, RTW89_C2H_HDR_W0_CATEGORY);
    class = le32_get_bits(hdr->w0, RTW89_C2H_HDR_W0_CLASS);
    func = le32_get_bits(hdr->w0, RTW89_C2H_HDR_W0_FUNC);
    if (category < 3)
        c2h_counts[category]++;

    if (category == RTW89_C2H_CAT_MAC && class == RTW89_MAC_C2H_CLASS_INFO &&
        func == RTW89_MAC_C2H_FUNC_DONE_ACK && len >= sizeof(struct rtw89_c2h_done_ack)) {
        const struct rtw89_c2h_done_ack *c2h = (const struct rtw89_c2h_done_ack *)data;
        u8 h2c_cat = le32_get_bits(c2h->w2, RTW89_C2H_DONE_ACK_W2_CAT);
        u8 h2c_class = le32_get_bits(c2h->w2, RTW89_C2H_DONE_ACK_W2_CLASS);
        u8 h2c_func = le32_get_bits(c2h->w2, RTW89_C2H_DONE_ACK_W2_FUNC);
        u8 h2c_return = le32_get_bits(c2h->w2, RTW89_C2H_DONE_ACK_W2_H2C_RETURN);
        u8 h2c_seq = le32_get_bits(c2h->w2, RTW89_C2H_DONE_ACK_W2_H2C_SEQ);

        if (h2c_return != 0 && c2h_logged++ < 16)
            rtw89_info(rtwdev, "firmware refused a command: category %u class %u function %u, "
                       "returned %u (sequence %u)\n", h2c_cat, h2c_class, h2c_func, h2c_return, h2c_seq);
    }
}

void rtw89_fw_c2h_counts(u32 out[3])
{
    out[0] = c2h_counts[0];
    out[1] = c2h_counts[1];
    out[2] = c2h_counts[2];
}
