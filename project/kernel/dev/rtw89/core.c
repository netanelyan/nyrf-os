/* Descriptors: the WiFi descriptor (WD) the chip reads before each frame
 * it sends, and the receive descriptor and PHY status it writes before
 * each frame it receives - and, from those, the frame handed on.
 *
 * Linux's core.c (v6.12): the builders of the AX generation's WD
 * (rtw89_core_fill_txdesc and its body and info dwords), the reader of
 * its receive descriptor (rtw89_core_query_rxdesc), and the parsing of a
 * PPDU's PHY status report, as Realtek wrote them. What follows them is
 * this driver's: Linux's rtw89_core_rx() without mac80211 - a frame that
 * has a PHY status coming waits for it, so that the frame goes up with
 * the signal strength its PPDU was received at, as in Linux; one without
 * goes up at once.
 *
 * Copyright(c) 2019-2020  Realtek Corporation
 *
 * Dual-licensed GPL-2.0 OR BSD-3-Clause by Realtek; used here under the
 * BSD-3-Clause terms, whose text is in rtw89.h. */

#include "core.h"

#define VAR_LEN 0xff
#define VAR_LEN_UNIT 8

static __le32 rtw89_build_txwd_body0(struct rtw89_tx_desc_info *desc_info)
{
    u32 dword = FIELD_PREP(RTW89_TXWD_BODY0_WP_OFFSET, desc_info->wp_offset) |
            FIELD_PREP(RTW89_TXWD_BODY0_WD_INFO_EN, desc_info->en_wd_info) |
            FIELD_PREP(RTW89_TXWD_BODY0_CHANNEL_DMA, desc_info->ch_dma) |
            FIELD_PREP(RTW89_TXWD_BODY0_HDR_LLC_LEN, desc_info->hdr_llc_len) |
            FIELD_PREP(RTW89_TXWD_BODY0_WD_PAGE, desc_info->wd_page) |
            FIELD_PREP(RTW89_TXWD_BODY0_FW_DL, desc_info->fw_dl) |
            FIELD_PREP(RTW89_TXWD_BODY0_HW_SSN_SEL, desc_info->hw_ssn_sel) |
            FIELD_PREP(RTW89_TXWD_BODY0_HW_SSN_MODE, desc_info->hw_seq_mode);

    return cpu_to_le32(dword);
}

static __le32 rtw89_build_txwd_body2(struct rtw89_tx_desc_info *desc_info)
{
    u32 dword = FIELD_PREP(RTW89_TXWD_BODY2_TID_INDICATE, desc_info->tid_indicate) |
            FIELD_PREP(RTW89_TXWD_BODY2_QSEL, desc_info->qsel) |
            FIELD_PREP(RTW89_TXWD_BODY2_TXPKT_SIZE, desc_info->pkt_size) |
            FIELD_PREP(RTW89_TXWD_BODY2_MACID, desc_info->mac_id);

    return cpu_to_le32(dword);
}

static __le32 rtw89_build_txwd_body3(struct rtw89_tx_desc_info *desc_info)
{
    u32 dword = FIELD_PREP(RTW89_TXWD_BODY3_SW_SEQ, desc_info->seq) |
            FIELD_PREP(RTW89_TXWD_BODY3_AGG_EN, desc_info->agg_en) |
            FIELD_PREP(RTW89_TXWD_BODY3_BK, desc_info->bk);

    return cpu_to_le32(dword);
}

static __le32 rtw89_build_txwd_info0(struct rtw89_tx_desc_info *desc_info)
{
    u32 dword = FIELD_PREP(RTW89_TXWD_INFO0_USE_RATE, desc_info->use_rate) |
            FIELD_PREP(RTW89_TXWD_INFO0_DATA_RATE, desc_info->data_rate) |
            FIELD_PREP(RTW89_TXWD_INFO0_DATA_STBC, desc_info->stbc) |
            FIELD_PREP(RTW89_TXWD_INFO0_DATA_LDPC, desc_info->ldpc) |
            FIELD_PREP(RTW89_TXWD_INFO0_DISDATAFB, desc_info->dis_data_fb) |
            FIELD_PREP(RTW89_TXWD_INFO0_MULTIPORT_ID, desc_info->port);

    return cpu_to_le32(dword);
}

static __le32 rtw89_build_txwd_info1(struct rtw89_tx_desc_info *desc_info)
{
    u32 dword = FIELD_PREP(RTW89_TXWD_INFO1_MAX_AGGNUM, desc_info->ampdu_num) |
            FIELD_PREP(RTW89_TXWD_INFO1_A_CTRL_BSR, desc_info->a_ctrl_bsr) |
            FIELD_PREP(RTW89_TXWD_INFO1_DATA_RTY_LOWEST_RATE,
                   desc_info->data_retry_lowest_rate);

    return cpu_to_le32(dword);
}

static __le32 rtw89_build_txwd_info2(struct rtw89_tx_desc_info *desc_info)
{
    u32 dword = FIELD_PREP(RTW89_TXWD_INFO2_AMPDU_DENSITY, desc_info->ampdu_density) |
            FIELD_PREP(RTW89_TXWD_INFO2_SEC_TYPE, desc_info->sec_type) |
            FIELD_PREP(RTW89_TXWD_INFO2_SEC_HW_ENC, desc_info->sec_en) |
            FIELD_PREP(RTW89_TXWD_INFO2_SEC_CAM_IDX, desc_info->sec_cam_idx);

    return cpu_to_le32(dword);
}

static __le32 rtw89_build_txwd_info4(struct rtw89_tx_desc_info *desc_info)
{
    bool rts_en = !desc_info->is_bmc;
    u32 dword = FIELD_PREP(RTW89_TXWD_INFO4_RTS_EN, rts_en) |
            FIELD_PREP(RTW89_TXWD_INFO4_HW_RTS_EN, 1);

    return cpu_to_le32(dword);
}

void rtw89_core_fill_txdesc(struct rtw89_dev *rtwdev,
                struct rtw89_tx_desc_info *desc_info,
                void *txdesc)
{
    struct rtw89_txwd_body *txwd_body = (struct rtw89_txwd_body *)txdesc;
    struct rtw89_txwd_info *txwd_info;

    txwd_body->dword0 = rtw89_build_txwd_body0(desc_info);
    txwd_body->dword2 = rtw89_build_txwd_body2(desc_info);
    txwd_body->dword3 = rtw89_build_txwd_body3(desc_info);

    if (!desc_info->en_wd_info)
        return;

    txwd_info = (struct rtw89_txwd_info *)(txwd_body + 1);
    txwd_info->dword0 = rtw89_build_txwd_info0(desc_info);
    txwd_info->dword1 = rtw89_build_txwd_info1(desc_info);
    txwd_info->dword2 = rtw89_build_txwd_info2(desc_info);
    txwd_info->dword4 = rtw89_build_txwd_info4(desc_info);

}

static int rtw89_core_rx_process_mac_ppdu(struct rtw89_dev *rtwdev,
                      u8 *data, u32 len,
                      struct rtw89_rx_phy_ppdu *phy_ppdu)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    const struct rtw89_rxinfo *rxinfo = (const struct rtw89_rxinfo *)data;
    const struct rtw89_rxinfo_user *user;
    enum rtw89_chip_gen chip_gen = rtwdev->chip->chip_gen;
    int rx_cnt_size = RTW89_PPDU_MAC_RX_CNT_SIZE;
    bool rx_cnt_valid = false;
    bool invalid = false;
    u8 plcp_size = 0;
    u8 *phy_sts;
    u8 usr_num;
    int i;

    if (chip_gen == RTW89_CHIP_BE) {
        invalid = le32_get_bits(rxinfo->w0, RTW89_RXINFO_W0_INVALID_V1);
        rx_cnt_size = RTW89_PPDU_MAC_RX_CNT_SIZE_V1;
    }

    if (invalid)
        return -EINVAL;

    rx_cnt_valid = le32_get_bits(rxinfo->w0, RTW89_RXINFO_W0_RX_CNT_VLD);
    if (chip_gen == RTW89_CHIP_BE) {
        plcp_size = le32_get_bits(rxinfo->w0, RTW89_RXINFO_W0_PLCP_LEN_V1) << 3;
        usr_num = le32_get_bits(rxinfo->w0, RTW89_RXINFO_W0_USR_NUM_V1);
    } else {
        plcp_size = le32_get_bits(rxinfo->w1, RTW89_RXINFO_W1_PLCP_LEN) << 3;
        usr_num = le32_get_bits(rxinfo->w0, RTW89_RXINFO_W0_USR_NUM);
    }
    if (usr_num > chip->ppdu_max_usr) {
        rtw89_warn(rtwdev, "Invalid user number (%d) in mac info\n",
               usr_num);
        return -EINVAL;
    }

    for (i = 0; i < usr_num; i++) {
        user = &rxinfo->user[i];
        if (!le32_get_bits(user->w0, RTW89_RXINFO_USER_MAC_ID_VALID))
            continue;
        /* For WiFi 7 chips, RXWD.mac_id of PPDU status is not set
         * by hardware, so update mac_id by rxinfo_user[].mac_id.
         */
        if (chip_gen == RTW89_CHIP_BE)
            phy_ppdu->mac_id =
                le32_get_bits(user->w0, RTW89_RXINFO_USER_MACID);
        phy_ppdu->has_data =
            le32_get_bits(user->w0, RTW89_RXINFO_USER_DATA);
        phy_ppdu->has_bcn =
            le32_get_bits(user->w0, RTW89_RXINFO_USER_BCN);
        break;
    }

    phy_sts = data + RTW89_PPDU_MAC_INFO_SIZE;
    phy_sts += usr_num * RTW89_PPDU_MAC_INFO_USR_SIZE;
    /* 8-byte alignment */
    if (usr_num & BIT(0))
        phy_sts += RTW89_PPDU_MAC_INFO_USR_SIZE;
    if (rx_cnt_valid)
        phy_sts += rx_cnt_size;
    phy_sts += plcp_size;

    if (phy_sts > data + len)
        return -EINVAL;

    phy_ppdu->buf = phy_sts;
    phy_ppdu->len = data + len - phy_sts;

    return 0;
}

static u16 rtw89_core_get_phy_status_ie_len(struct rtw89_dev *rtwdev,
                        const struct rtw89_phy_sts_iehdr *iehdr)
{
    static const u8 physts_ie_len_tabs[RTW89_CHIP_GEN_NUM][32] = {
        [RTW89_CHIP_AX] = {
            16, 32, 24, 24, 8, 8, 8, 8, VAR_LEN, 8, VAR_LEN, 176, VAR_LEN,
            VAR_LEN, VAR_LEN, VAR_LEN, VAR_LEN, VAR_LEN, 16, 24, VAR_LEN,
            VAR_LEN, VAR_LEN, 0, 24, 24, 24, 24, 32, 32, 32, 32
        },
        [RTW89_CHIP_BE] = {
            32, 40, 24, 24, 8, 8, 8, 8, VAR_LEN, 8, VAR_LEN, 176, VAR_LEN,
            VAR_LEN, VAR_LEN, VAR_LEN, VAR_LEN, VAR_LEN, 16, 24, VAR_LEN,
            VAR_LEN, VAR_LEN, 0, 24, 24, 24, 24, 32, 32, 32, 32
        },
    };
    const u8 *physts_ie_len_tab;
    u16 ie_len;
    u8 ie;

    physts_ie_len_tab = physts_ie_len_tabs[rtwdev->chip->chip_gen];

    ie = le32_get_bits(iehdr->w0, RTW89_PHY_STS_IEHDR_TYPE);
    if (physts_ie_len_tab[ie] != VAR_LEN)
        ie_len = physts_ie_len_tab[ie];
    else
        ie_len = le32_get_bits(iehdr->w0, RTW89_PHY_STS_IEHDR_LEN) * VAR_LEN_UNIT;

    return ie_len;
}

static void rtw89_core_parse_phy_status_ie01(struct rtw89_dev *rtwdev,
                         const struct rtw89_phy_sts_iehdr *iehdr,
                         struct rtw89_rx_phy_ppdu *phy_ppdu)
{
    const struct rtw89_phy_sts_ie01 *ie = (const struct rtw89_phy_sts_ie01 *)iehdr;
    s16 cfo;
    u32 t;

    phy_ppdu->chan_idx = le32_get_bits(ie->w0, RTW89_PHY_STS_IE01_W0_CH_IDX);

    /* (LDPC and STBC are read for monitor mode only) */

    if (!phy_ppdu->hdr_2_en)
        phy_ppdu->rx_path_en =
            le32_get_bits(ie->w0, RTW89_PHY_STS_IE01_W0_RX_PATH_EN);

    if (phy_ppdu->rate < RTW89_HW_RATE_OFDM6)
        return;

    if (!phy_ppdu->to_self)
        return;

    phy_ppdu->rpl_avg = le32_get_bits(ie->w0, RTW89_PHY_STS_IE01_W0_RSSI_AVG_FD);
    phy_ppdu->ofdm.avg_snr = le32_get_bits(ie->w2, RTW89_PHY_STS_IE01_W2_AVG_SNR);
    phy_ppdu->ofdm.evm_max = le32_get_bits(ie->w2, RTW89_PHY_STS_IE01_W2_EVM_MAX);
    phy_ppdu->ofdm.evm_min = le32_get_bits(ie->w2, RTW89_PHY_STS_IE01_W2_EVM_MIN);
    phy_ppdu->ofdm.has = true;

    /* sign conversion for S(12,2) */
    if (rtwdev->chip->cfo_src_fd) {
        t = le32_get_bits(ie->w1, RTW89_PHY_STS_IE01_W1_FD_CFO);
        cfo = sign_extend32(t, 11);
    } else {
        t = le32_get_bits(ie->w1, RTW89_PHY_STS_IE01_W1_PREMB_CFO);
        cfo = sign_extend32(t, 11);
    }

    /* Linux feeds this to its CFO tracking, which this driver does not
     * run; it is kept for wifihw. */
    rtwdev->last_cfo = cfo;
}

static void rtw89_core_parse_phy_status_ie00(struct rtw89_dev *rtwdev,
                         const struct rtw89_phy_sts_iehdr *iehdr,
                         struct rtw89_rx_phy_ppdu *phy_ppdu)
{
    const struct rtw89_phy_sts_ie00 *ie = (const struct rtw89_phy_sts_ie00 *)iehdr;
    u16 tmp_rpl;

    tmp_rpl = le32_get_bits(ie->w0, RTW89_PHY_STS_IE00_W0_RPL);
    phy_ppdu->rpl_avg = tmp_rpl >> 1;
}

static int rtw89_core_process_phy_status_ie(struct rtw89_dev *rtwdev,
                        const struct rtw89_phy_sts_iehdr *iehdr,
                        struct rtw89_rx_phy_ppdu *phy_ppdu)
{
    u8 ie;

    ie = le32_get_bits(iehdr->w0, RTW89_PHY_STS_IEHDR_TYPE);

    switch (ie) {
    case RTW89_PHYSTS_IE00_CMN_CCK:
        rtw89_core_parse_phy_status_ie00(rtwdev, iehdr, phy_ppdu);
        break;
    case RTW89_PHYSTS_IE01_CMN_OFDM:
        rtw89_core_parse_phy_status_ie01(rtwdev, iehdr, phy_ppdu);
        break;
    default:
        break;
    }

    return 0;
}

static void rtw89_core_update_phy_ppdu(struct rtw89_rx_phy_ppdu *phy_ppdu)
{
    const struct rtw89_phy_sts_hdr *hdr = phy_ppdu->buf;
    u8 *rssi = phy_ppdu->rssi;

    phy_ppdu->ie = le32_get_bits(hdr->w0, RTW89_PHY_STS_HDR_W0_IE_MAP);
    phy_ppdu->rssi_avg = le32_get_bits(hdr->w0, RTW89_PHY_STS_HDR_W0_RSSI_AVG);
    rssi[RF_PATH_A] = le32_get_bits(hdr->w1, RTW89_PHY_STS_HDR_W1_RSSI_A);
    rssi[RF_PATH_B] = le32_get_bits(hdr->w1, RTW89_PHY_STS_HDR_W1_RSSI_B);
    rssi[RF_PATH_C] = le32_get_bits(hdr->w1, RTW89_PHY_STS_HDR_W1_RSSI_C);
    rssi[RF_PATH_D] = le32_get_bits(hdr->w1, RTW89_PHY_STS_HDR_W1_RSSI_D);

    /* (the second header is a BE chip's) */
    phy_ppdu->hdr_2_en = le32_get_bits(hdr->w0, RTW89_PHY_STS_HDR_W0_HDR_2_EN);
}

static int rtw89_core_rx_process_phy_ppdu(struct rtw89_dev *rtwdev,
                      struct rtw89_rx_phy_ppdu *phy_ppdu)
{
    const struct rtw89_phy_sts_hdr *hdr = phy_ppdu->buf;
    u32 len_from_header;
    bool physts_valid;

    physts_valid = le32_get_bits(hdr->w0, RTW89_PHY_STS_HDR_W0_VALID);
    if (!physts_valid)
        return -EINVAL;

    len_from_header = le32_get_bits(hdr->w0, RTW89_PHY_STS_HDR_W0_LEN) << 3;

    if (rtwdev->chip->chip_gen == RTW89_CHIP_BE)
        len_from_header += PHY_STS_HDR_LEN;

    if (len_from_header != phy_ppdu->len) {
        rtw89_debug(rtwdev, RTW89_DBG_UNEXP, "phy ppdu len mismatch\n");
        return -EINVAL;
    }
    rtw89_core_update_phy_ppdu(phy_ppdu);

    return 0;
}

static int rtw89_core_rx_parse_phy_sts(struct rtw89_dev *rtwdev,
                       struct rtw89_rx_phy_ppdu *phy_ppdu)
{
    u16 ie_len;
    void *pos, *end;

    /* mark invalid reports and bypass them */
    if (phy_ppdu->ie < RTW89_CCK_PKT)
        return -EINVAL;

    pos = phy_ppdu->buf + PHY_STS_HDR_LEN;
    end = phy_ppdu->buf + phy_ppdu->len;
    while (pos < end) {
        const struct rtw89_phy_sts_iehdr *iehdr = pos;

        ie_len = rtw89_core_get_phy_status_ie_len(rtwdev, iehdr);
        rtw89_core_process_phy_status_ie(rtwdev, iehdr, phy_ppdu);
        pos += ie_len;
        if (pos > end || ie_len == 0) {
            rtw89_debug(rtwdev, RTW89_DBG_TXRX,
                    "phy status parse failed\n");
            return -EINVAL;
        }
    }

    /* The conversion lifts each path's time-domain level to the
     * frequency-domain one, which an OFDM PPDU's report carries only
     * when it was to this radio (rtw89_core_parse_phy_status_ie01);
     * for any other, Linux's conversion would take the average from
     * each path and leave about nothing (-110 dBm). The time-domain
     * levels stand then, as the chip gave them. */
    if (phy_ppdu->rpl_avg)
        rtw89_chip_convert_rpl_to_rssi(rtwdev, phy_ppdu);

    return 0;
}

void rtw89_core_query_rxdesc(struct rtw89_dev *rtwdev,
                 struct rtw89_rx_desc_info *desc_info,
                 u8 *data, u32 data_offset)
{
    const struct rtw89_chip_info *chip = rtwdev->chip;
    struct rtw89_rxdesc_short *rxd_s;
    struct rtw89_rxdesc_long *rxd_l;
    u8 shift_len, drv_info_len;

    rxd_s = (struct rtw89_rxdesc_short *)(data + data_offset);
    desc_info->pkt_size = le32_get_bits(rxd_s->dword0, AX_RXD_RPKT_LEN_MASK);
    desc_info->drv_info_size = le32_get_bits(rxd_s->dword0, AX_RXD_DRV_INFO_SIZE_MASK);
    desc_info->long_rxdesc = le32_get_bits(rxd_s->dword0,  AX_RXD_LONG_RXD);
    desc_info->pkt_type = le32_get_bits(rxd_s->dword0,  AX_RXD_RPKT_TYPE_MASK);
    desc_info->mac_info_valid = le32_get_bits(rxd_s->dword0, AX_RXD_MAC_INFO_VLD);
    if (chip->chip_id == RTL8852C)
        desc_info->bw = le32_get_bits(rxd_s->dword1, AX_RXD_BW_v1_MASK);
    else
        desc_info->bw = le32_get_bits(rxd_s->dword1, AX_RXD_BW_MASK);
    desc_info->data_rate = le32_get_bits(rxd_s->dword1, AX_RXD_RX_DATARATE_MASK);
    desc_info->gi_ltf = le32_get_bits(rxd_s->dword1, AX_RXD_RX_GI_LTF_MASK);
    desc_info->user_id = le32_get_bits(rxd_s->dword1, AX_RXD_USER_ID_MASK);
    desc_info->sr_en = le32_get_bits(rxd_s->dword1, AX_RXD_SR_EN);
    desc_info->ppdu_cnt = le32_get_bits(rxd_s->dword1, AX_RXD_PPDU_CNT_MASK);
    desc_info->ppdu_type = le32_get_bits(rxd_s->dword1, AX_RXD_PPDU_TYPE_MASK);
    desc_info->free_run_cnt = le32_get_bits(rxd_s->dword2, AX_RXD_FREERUN_CNT_MASK);
    desc_info->icv_err = le32_get_bits(rxd_s->dword3, AX_RXD_ICV_ERR);
    desc_info->crc32_err = le32_get_bits(rxd_s->dword3, AX_RXD_CRC32_ERR);
    desc_info->hw_dec = le32_get_bits(rxd_s->dword3, AX_RXD_HW_DEC);
    desc_info->sw_dec = le32_get_bits(rxd_s->dword3, AX_RXD_SW_DEC);
    desc_info->addr1_match = le32_get_bits(rxd_s->dword3, AX_RXD_A1_MATCH);

    shift_len = desc_info->shift << 1; /* 2-byte unit */
    drv_info_len = desc_info->drv_info_size << 3; /* 8-byte unit */
    desc_info->offset = data_offset + shift_len + drv_info_len;
    if (desc_info->long_rxdesc)
        desc_info->rxd_len = sizeof(struct rtw89_rxdesc_long);
    else
        desc_info->rxd_len = sizeof(struct rtw89_rxdesc_short);
    desc_info->ready = true;

    if (!desc_info->long_rxdesc)
        return;

    rxd_l = (struct rtw89_rxdesc_long *)(data + data_offset);
    desc_info->frame_type = le32_get_bits(rxd_l->dword4, AX_RXD_TYPE_MASK);
    desc_info->addr_cam_valid = le32_get_bits(rxd_l->dword5, AX_RXD_ADDR_CAM_VLD);
    desc_info->addr_cam_id = le32_get_bits(rxd_l->dword5, AX_RXD_ADDR_CAM_MASK);
    desc_info->sec_cam_id = le32_get_bits(rxd_l->dword5, AX_RXD_SEC_CAM_IDX_MASK);
    desc_info->mac_id = le32_get_bits(rxd_l->dword5, AX_RXD_MAC_ID_MASK);
    desc_info->rx_pl_id = le32_get_bits(rxd_l->dword5, AX_RXD_RX_PL_ID_MASK);
}


/* -- a received packet, to the station ------------------------------------------------- */

/* Linux's rtw89_core_rx(), for this driver: a packet is a frame, a
 * firmware report (C2H), or a PPDU's status. A data or management frame
 * with a long descriptor is held until the status of its PPDU arrives -
 * the chip sends that after the PPDU's frames - and goes up with the
 * signal strength in it, when the status matches the frame (same PPDU
 * count, rate, guard interval and width, as rtw89_core_rx_ppdu_match()
 * checks); held frames whose status never comes go up when the next PPDU
 * starts, without one. A frame too big to hold goes up at once. */
#define RTW89_RX_PENDING_NUM  8
#define RTW89_RX_PENDING_SIZE 4096

struct rtw89_rx_pending {
    struct rtw89_rx_desc_info desc;
    u32 len;
    u8 data[RTW89_RX_PENDING_SIZE];
};

static struct rtw89_rx_pending *rx_pending;
static u32 rx_pending_n;

int rtw89_core_rx_init(struct rtw89_dev *rtwdev)
{
    if (!rx_pending)
        rx_pending = kzalloc(sizeof(*rx_pending) * RTW89_RX_PENDING_NUM, GFP_KERNEL);
    rx_pending_n = 0;
    /* rtw89_core_ppdu_sts_init(): no PPDU seen yet */
    memset(rtwdev->ppdu_sts.curr_rx_ppdu_cnt, U8_MAX, sizeof(rtwdev->ppdu_sts.curr_rx_ppdu_cnt));
    return rx_pending ? 0 : -ENOMEM;
}

static bool rtw89_core_rx_ppdu_match(struct rtw89_dev *rtwdev,
                     const struct rtw89_rx_desc_info *desc_info,
                     const struct rtw89_rx_desc_info *frame)
{
    u8 band = desc_info->bb_sel ? RTW89_PHY_1 : RTW89_PHY_0;

    return rtwdev->ppdu_sts.curr_rx_ppdu_cnt[band] == desc_info->ppdu_cnt &&
           frame->data_rate == desc_info->data_rate &&
           frame->gi_ltf == desc_info->gi_ltf &&
           frame->bw == desc_info->bw;
}

static void rtw89_core_rx_flush_pending(struct rtw89_dev *rtwdev,
                    const struct rtw89_rx_desc_info *ppdu_desc,
                    struct rtw89_rx_phy_ppdu *phy_ppdu)
{
    u32 i;

    for (i = 0; i < rx_pending_n; i++) {
        struct rtw89_rx_pending *p = &rx_pending[i];
        struct ieee80211_rx_status status = {0};
        bool have = false;

        if (ppdu_desc && phy_ppdu && phy_ppdu->valid &&
            rtw89_core_rx_ppdu_match(rtwdev, ppdu_desc, &p->desc)) {
            rtwdev->chip->ops->query_ppdu(rtwdev, phy_ppdu, &status);
            have = true;
        }
        rtw89_nyrf_rx_frame(rtwdev, &p->desc, p->data, p->len, have ? status.signal : 0);
    }
    rx_pending_n = 0;
}

static void rtw89_core_rx_process_ppdu_sts(struct rtw89_dev *rtwdev,
                       struct rtw89_rx_desc_info *desc_info,
                       u8 *data, u32 len)
{
    struct rtw89_rx_phy_ppdu phy_ppdu = {.buf = data, .valid = false,
                         .len = len,
                         .to_self = desc_info->addr1_match,
                         .rate = desc_info->data_rate,
                         .mac_id = desc_info->mac_id};
    int ret;

    rtwdev->nyrf_ppdu_sts++;

    if (desc_info->mac_info_valid) {
        ret = rtw89_core_rx_process_mac_ppdu(rtwdev, data, len, &phy_ppdu);
        if (ret)
            goto out;
    }

    ret = rtw89_core_rx_process_phy_ppdu(rtwdev, &phy_ppdu);
    if (ret)
        goto out;

    ret = rtw89_core_rx_parse_phy_sts(rtwdev, &phy_ppdu);
    if (ret)
        rtw89_debug(rtwdev, RTW89_DBG_TXRX, "parse phy sts failed\n");
    else
        phy_ppdu.valid = true;

out:
    rtw89_core_rx_flush_pending(rtwdev, desc_info, &phy_ppdu);
}

/* The frames still waiting for their PPDU's status go up without it:
 * before a change of channel, so that they go up as received on the old
 * one. */
void rtw89_core_rx_flush_nyrf(struct rtw89_dev *rtwdev)
{
    rtw89_core_rx_flush_pending(rtwdev, NULL, NULL);
}

/* One packet off the receive ring, its receive descriptor parsed; data
 * and len are the packet after the descriptor. */
void rtw89_core_rx_nyrf(struct rtw89_dev *rtwdev, struct rtw89_rx_desc_info *desc_info,
            u8 *data, u32 len)
{
    struct rtw89_ppdu_sts_info *ppdu_sts = &rtwdev->ppdu_sts;
    u8 ppdu_cnt = desc_info->ppdu_cnt;
    u8 band = desc_info->bb_sel ? RTW89_PHY_1 : RTW89_PHY_0;

    if (desc_info->pkt_type != RTW89_CORE_RX_TYPE_WIFI) {
        switch (desc_info->pkt_type) {
        case RTW89_CORE_RX_TYPE_C2H:
            rtw89_fw_c2h_nyrf(rtwdev, data, len);
            break;
        case RTW89_CORE_RX_TYPE_PPDU_STAT:
            rtw89_core_rx_process_ppdu_sts(rtwdev, desc_info, data, len);
            break;
        default:
            rtw89_debug(rtwdev, RTW89_DBG_TXRX, "unhandled pkt_type=%d\n",
                    desc_info->pkt_type);
            break;
        }
        return;
    }

    if (ppdu_sts->curr_rx_ppdu_cnt[band] != ppdu_cnt) {
        rtw89_core_rx_flush_pending(rtwdev, NULL, NULL);
        ppdu_sts->curr_rx_ppdu_cnt[band] = ppdu_cnt;
    }

    if (desc_info->long_rxdesc &&
        BIT(desc_info->frame_type) & PPDU_FILTER_BITMAP &&
        len <= RTW89_RX_PENDING_SIZE && rx_pending) {
        struct rtw89_rx_pending *p;

        if (rx_pending_n == RTW89_RX_PENDING_NUM)
            rtw89_core_rx_flush_pending(rtwdev, NULL, NULL);
        p = &rx_pending[rx_pending_n++];
        p->desc = *desc_info;
        p->len = len;
        memcpy(p->data, data, len);
        return;
    }

    rtw89_nyrf_rx_frame(rtwdev, desc_info, data, len, 0);
}
