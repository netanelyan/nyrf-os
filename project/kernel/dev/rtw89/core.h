/* The driver's own state and the interfaces between its files.
 *
 * In Linux one struct rtw89_dev carries everything a radio has, with an
 * ops table per chip, per generation of MAC and per bus; this driver keeps
 * that shape so that Realtek's functions can be used as they are, but cut
 * down to the one chip and the one bus it serves: one rtw89_dev, the
 * 8852B's tables, the AX generation's MAC and the PCI Express path. Each
 * structure below is Linux's with the members nothing here reads taken
 * out; the verbatim definitions it is built on - enums, the smaller
 * structures, the command and descriptor field macros - are in defs.h.
 *
 * Copyright(c) 2019-2024  Realtek Corporation
 *
 * Dual-licensed GPL-2.0 OR BSD-3-Clause by Realtek; used here under the
 * BSD-3-Clause terms, whose text is in rtw89.h. */
#ifndef NYRF_RTW89_CORE_H
#define NYRF_RTW89_CORE_H

#include "compat.h"
#include "reg.h"

struct rtw89_dev;
struct rtw89_vif;
struct rtw89_sta;
struct rtw89_pci;
struct rtw89_chip_info;
struct rtw89_mac_gen_def;
struct rtw89_hal;
struct ieee80211_rx_status;

#include "defs.h"

/* -- what is cut down from Linux's own --------------------------------------------------- */

/* The transmit power limits, by regulatory domain in Linux; here the
 * world-wide domain alone, so the domain's index is gone from them (the
 * tables in table.c are made that way, see rtw89gen.py). */
struct rtw89_txpwr_rule_2ghz {
    const s8 (*lmt)[RTW89_2G_BW_NUM][RTW89_NTX_NUM][RTW89_RS_LMT_NUM][RTW89_BF_NUM][RTW89_2G_CH_NUM];
    const s8 (*lmt_ru)[RTW89_RU_NUM][RTW89_NTX_NUM][RTW89_2G_CH_NUM];
};

struct rtw89_txpwr_rule_5ghz {
    const s8 (*lmt)[RTW89_5G_BW_NUM][RTW89_NTX_NUM][RTW89_RS_LMT_NUM][RTW89_BF_NUM][RTW89_5G_CH_NUM];
    const s8 (*lmt_ru)[RTW89_RU_NUM][RTW89_NTX_NUM][RTW89_5G_CH_NUM];
};

struct rtw89_rfe_parms {
    const struct rtw89_txpwr_table *byr_tbl;
    struct rtw89_txpwr_rule_2ghz rule_2ghz;
    struct rtw89_txpwr_rule_5ghz rule_5ghz;
};

struct rtw89_cam_info {
    DECLARE_BITMAP(addr_cam_map, RTW89_MAX_ADDR_CAM_NUM);
    DECLARE_BITMAP(bssid_cam_map, RTW89_MAX_BSSID_CAM_NUM);
    DECLARE_BITMAP(sec_cam_map, RTW89_MAX_SEC_CAM_NUM);
};

struct rtw89_ppdu_sts_info {
    u8 curr_rx_ppdu_cnt[RTW89_PHY_MAX];
};

/* -- the chip, its MAC generation and its bus, as tables ------------------------------- */

struct rtw89_chip_ops {
    int (*enable_bb_rf)(struct rtw89_dev *rtwdev);
    int (*disable_bb_rf)(struct rtw89_dev *rtwdev);
    void (*bb_reset)(struct rtw89_dev *rtwdev, enum rtw89_phy_idx phy_idx);
    void (*bb_sethw)(struct rtw89_dev *rtwdev);
    u32 (*read_rf)(struct rtw89_dev *rtwdev, enum rtw89_rf_path rf_path, u32 addr, u32 mask);
    bool (*write_rf)(struct rtw89_dev *rtwdev, enum rtw89_rf_path rf_path, u32 addr, u32 mask, u32 data);
    void (*set_channel)(struct rtw89_dev *rtwdev, const struct rtw89_chan *chan, enum rtw89_mac_idx mac_idx,
                        enum rtw89_phy_idx phy_idx);
    void (*set_channel_help)(struct rtw89_dev *rtwdev, bool enter, struct rtw89_channel_help_params *p,
                             const struct rtw89_chan *chan, enum rtw89_mac_idx mac_idx, enum rtw89_phy_idx phy_idx);
    int (*read_efuse)(struct rtw89_dev *rtwdev, u8 *log_map, enum rtw89_efuse_block block);
    int (*read_phycap)(struct rtw89_dev *rtwdev, u8 *phycap_map);
    void (*rfk_init)(struct rtw89_dev *rtwdev);
    void (*rfk_channel)(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif);
    void (*rfk_band_changed)(struct rtw89_dev *rtwdev, enum rtw89_phy_idx phy_idx, const struct rtw89_chan *chan);
    void (*rfk_scan)(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif, bool start);
    void (*rfk_track)(struct rtw89_dev *rtwdev);
    void (*power_trim)(struct rtw89_dev *rtwdev);
    void (*set_txpwr)(struct rtw89_dev *rtwdev, const struct rtw89_chan *chan, enum rtw89_phy_idx phy_idx);
    void (*set_txpwr_ctrl)(struct rtw89_dev *rtwdev, enum rtw89_phy_idx phy_idx);
    int (*init_txpwr_unit)(struct rtw89_dev *rtwdev, enum rtw89_phy_idx phy_idx);
    u8 (*get_thermal)(struct rtw89_dev *rtwdev, enum rtw89_rf_path rf_path);
    void (*query_ppdu)(struct rtw89_dev *rtwdev, struct rtw89_rx_phy_ppdu *phy_ppdu,
                       struct ieee80211_rx_status *status);
    void (*convert_rpl_to_rssi)(struct rtw89_dev *rtwdev, struct rtw89_rx_phy_ppdu *phy_ppdu);
    void (*cfg_txrx_path)(struct rtw89_dev *rtwdev);
    int (*pwr_on_func)(struct rtw89_dev *rtwdev);
    int (*pwr_off_func)(struct rtw89_dev *rtwdev);
    int (*cfg_ctrl_path)(struct rtw89_dev *rtwdev, bool wl);
    int (*mac_cfg_gnt)(struct rtw89_dev *rtwdev, const struct rtw89_mac_ax_coex_gnt *gnt_cfg);
    int (*stop_sch_tx)(struct rtw89_dev *rtwdev, u8 mac_idx, u32 *tx_en, enum rtw89_sch_tx_sel sel);
    int (*resume_sch_tx)(struct rtw89_dev *rtwdev, u8 mac_idx, u32 tx_en);
    void (*btc_set_rfe)(struct rtw89_dev *rtwdev);
    void (*btc_init_cfg)(struct rtw89_dev *rtwdev);
    void (*btc_set_wl_pri)(struct rtw89_dev *rtwdev, u8 map, bool state);
};

struct rtw89_mac_gen_def {
    u32 band1_offset;
    u32 filter_model_addr;
    u32 indir_access_addr;
    const u32 *mem_base_addrs;
    u32 rx_fltr;
    const struct rtw89_port_reg *port_base;
    u32 agg_len_ht;
    u32 ps_status;

    struct rtw89_reg_def muedca_ctrl;
    struct rtw89_reg_def bfee_ctrl;
    struct rtw89_reg_def narrow_bw_ru_dis;
    struct rtw89_reg_def wow_ctrl;

    int (*check_mac_en)(struct rtw89_dev *rtwdev, u8 band, enum rtw89_mac_hwmod_sel sel);
    int (*sys_init)(struct rtw89_dev *rtwdev);
    int (*trx_init)(struct rtw89_dev *rtwdev);
    void (*hci_func_en)(struct rtw89_dev *rtwdev);
    void (*dmac_func_pre_en)(struct rtw89_dev *rtwdev);
    void (*dle_func_en)(struct rtw89_dev *rtwdev, bool enable);
    void (*dle_clk_en)(struct rtw89_dev *rtwdev, bool enable);
    int (*typ_fltr_opt)(struct rtw89_dev *rtwdev, enum rtw89_machdr_frame_type type,
                        enum rtw89_mac_fwd_target fwd_target, u8 mac_idx);
    int (*cfg_ppdu_status)(struct rtw89_dev *rtwdev, u8 mac_idx, bool enable);
    int (*dle_mix_cfg)(struct rtw89_dev *rtwdev, const struct rtw89_dle_mem *cfg);
    int (*chk_dle_rdy)(struct rtw89_dev *rtwdev, bool wde_or_ple);
    void (*hfc_func_en)(struct rtw89_dev *rtwdev, bool en, bool h2c_en);
    void (*hfc_h2c_cfg)(struct rtw89_dev *rtwdev);
    void (*hfc_mix_cfg)(struct rtw89_dev *rtwdev);
    void (*hfc_get_mix_info)(struct rtw89_dev *rtwdev);
    void (*wde_quota_cfg)(struct rtw89_dev *rtwdev, const struct rtw89_wde_quota *min_cfg,
                          const struct rtw89_wde_quota *max_cfg, u16 ext_wde_min_qt_wcpu);
    void (*ple_quota_cfg)(struct rtw89_dev *rtwdev, const struct rtw89_ple_quota *min_cfg,
                          const struct rtw89_ple_quota *max_cfg);
    void (*disable_cpu)(struct rtw89_dev *rtwdev);
    int (*fwdl_enable_wcpu)(struct rtw89_dev *rtwdev, u8 boot_reason, bool dlfw, bool include_bb);
    u8 (*fwdl_get_status)(struct rtw89_dev *rtwdev, enum rtw89_fwdl_check_type type);
    int (*fwdl_check_path_ready)(struct rtw89_dev *rtwdev, bool h2c_or_fwdl);
    int (*parse_efuse_map)(struct rtw89_dev *rtwdev);
    int (*parse_phycap_map)(struct rtw89_dev *rtwdev);
    int (*cfg_plt)(struct rtw89_dev *rtwdev, struct rtw89_mac_ax_plt *plt);
    bool (*get_txpwr_cr)(struct rtw89_dev *rtwdev, enum rtw89_phy_idx phy_idx, u32 reg_base, u32 *cr);
    int (*write_xtal_si)(struct rtw89_dev *rtwdev, u8 offset, u8 val, u8 mask);
    int (*read_xtal_si)(struct rtw89_dev *rtwdev, u8 offset, u8 *val);
};

struct rtw89_phy_gen_def {
    u32 cr_base;
    const struct rtw89_physts_regs *physts;
    const struct rtw89_cfo_regs *cfo;
    u32 (*phy0_phy1_offset)(struct rtw89_dev *rtwdev, u32 addr);
    void (*config_bb_gain)(struct rtw89_dev *rtwdev, const struct rtw89_reg2_def *reg, enum rtw89_rf_path rf_path,
                           void *extra_data);
    void (*preinit_rf_nctl)(struct rtw89_dev *rtwdev);
    void (*set_txpwr_byrate)(struct rtw89_dev *rtwdev, const struct rtw89_chan *chan, enum rtw89_phy_idx phy_idx);
    void (*set_txpwr_offset)(struct rtw89_dev *rtwdev, const struct rtw89_chan *chan, enum rtw89_phy_idx phy_idx);
    void (*set_txpwr_limit)(struct rtw89_dev *rtwdev, const struct rtw89_chan *chan, enum rtw89_phy_idx phy_idx);
    void (*set_txpwr_limit_ru)(struct rtw89_dev *rtwdev, const struct rtw89_chan *chan, enum rtw89_phy_idx phy_idx);
};

struct rtw89_chip_info {
    enum rtw89_core_chip_id chip_id;
    enum rtw89_chip_gen chip_gen;
    const struct rtw89_chip_ops *ops;
    const struct rtw89_mac_gen_def *mac_def;
    const struct rtw89_phy_gen_def *phy_def;
    bool try_ce_fw;
    u8 bbmcu_nr;
    u32 fifo_size;
    bool small_fifo_size;
    u32 dle_scc_rsvd_size;
    u32 rsvd_ple_ofst;
    const struct rtw89_hfc_param_ini *hfc_param_ini;
    const struct rtw89_dle_mem *dle_mem;
    u8 wde_qempty_acq_grpnum;
    u8 wde_qempty_mgq_grpsel;
    u32 rf_base_addr[2];
    u8 support_macid_num;
    u8 rf_path_num;
    u8 tx_nss;
    u8 rx_nss;
    u8 acam_num;
    u8 bcam_num;
    u8 scam_num;
    u8 bacam_num;
    u8 bacam_dynamic_num;
    enum rtw89_bacam_ver bacam_ver;
    u8 ppdu_max_usr;

    u8 sec_ctrl_efuse_size;
    u32 physical_efuse_size;
    u32 logical_efuse_size;
    u32 limit_efuse_size;
    u32 dav_phy_efuse_size;
    u32 dav_log_efuse_size;
    u32 phycap_addr;
    u32 phycap_size;

    const struct rtw89_phy_table *bb_table;
    const struct rtw89_phy_table *bb_gain_table;
    const struct rtw89_phy_table *rf_table[RF_PATH_MAX];
    const struct rtw89_phy_table *nctl_table;
    const struct rtw89_rfk_tbl *nctl_post_table;
    const struct rtw89_dig_regs *dig_regs;
    const struct rtw89_rfe_parms *dflt_parms;

    u8 txpwr_factor_rf;
    u8 txpwr_factor_mac;

    u32 para_ver;
    u32 wlcx_desired;
    u8 btcx_desired;
    u8 scbd;
    u8 mailbox;
    u8 afh_guard_ch;

    u32 h2c_cctl_func_id;
    u32 hci_func_en_addr;
    u32 h2c_desc_size;
    u32 txwd_body_size;
    u32 txwd_info_size;
    u32 h2c_ctrl_reg;
    const u32 *h2c_regs;
    struct rtw89_reg_def h2c_counter_reg;
    u32 c2h_ctrl_reg;
    const u32 *c2h_regs;
    struct rtw89_reg_def c2h_counter_reg;
    const struct rtw89_page_regs *page_regs;
    bool cfo_src_fd;
    bool cfo_hw_comp;
    const struct rtw89_reg_def *dcfo_comp;
    u8 dcfo_comp_sft;
    const struct rtw89_imr_info *imr_info;
    const struct rtw89_rrsr_cfgs *rrsr_cfgs;
    struct rtw89_reg_def bss_clr_vld;
    u32 bss_clr_map_reg;
    const struct rtw89_rfkill_regs *rfkill_init;
    struct rtw89_reg_def rfkill_get;
    u32 dma_ch_mask;
    const struct rtw89_edcca_regs *edcca_regs;
};

struct rtw89_pci_gen_def {
    u32 isr_rdu;
    u32 isr_halt_c2h;
    u32 isr_wdt_timeout;
    void (*clr_idx_all)(struct rtw89_dev *rtwdev);
    int (*rst_bdram)(struct rtw89_dev *rtwdev);
    void (*ctrl_txdma_ch)(struct rtw89_dev *rtwdev, bool enable);
    void (*ctrl_txdma_fw_ch)(struct rtw89_dev *rtwdev, bool enable);
    int (*poll_txdma_ch_idle)(struct rtw89_dev *rtwdev);
};

struct rtw89_pci_info {
    const struct rtw89_pci_gen_def *gen_def;
    enum mac_ax_bd_trunc_mode txbd_trunc_mode;
    enum mac_ax_bd_trunc_mode rxbd_trunc_mode;
    enum mac_ax_rxbd_mode rxbd_mode;
    enum mac_ax_tag_mode tag_mode;
    enum mac_ax_tx_burst tx_burst;
    enum mac_ax_rx_burst rx_burst;
    enum mac_ax_wd_dma_intvl wd_dma_idle_intvl;
    enum mac_ax_wd_dma_intvl wd_dma_act_intvl;
    enum mac_ax_multi_tag_num multi_tag_num;
    enum mac_ax_pcie_func_ctrl lbc_en;
    enum mac_ax_lbc_tmr lbc_tmr;
    enum mac_ax_pcie_func_ctrl autok_en;
    enum mac_ax_pcie_func_ctrl io_rcy_en;
    enum mac_ax_io_rcy_tmr io_rcy_tmr;
    bool rx_ring_eq_is_full;
    bool check_rx_tag;

    u32 init_cfg_reg;
    u32 txhci_en_bit;
    u32 rxhci_en_bit;
    u32 rxbd_mode_bit;
    u32 exp_ctrl_reg;
    u32 max_tag_num_mask;
    u32 rxbd_rwptr_clr_reg;
    u32 txbd_rwptr_clr2_reg;
    struct rtw89_reg_def dma_io_stop;
    struct rtw89_reg_def dma_stop1;
    struct rtw89_reg_def dma_stop2;
    struct rtw89_reg_def dma_busy1;
    u32 dma_busy2_reg;
    u32 dma_busy3_reg;

    u32 rpwm_addr;
    u32 cpwm_addr;
    u32 mit_addr;
    u32 wp_sel_addr;
    u32 tx_dma_ch_mask;
    const struct rtw89_pci_ch_dma_addr_set *dma_addr_set;
    const struct rtw89_pci_bd_ram (*bd_ram_table)[RTW89_TXCH_NUM];

    int (*ltr_set)(struct rtw89_dev *rtwdev, bool en);
};

/* -- the rings: Linux's, with buffers in place of socket buffers ------------------------ */

/* Every buffer here is below 4 GiB: the chip's descriptors carry 32-bit
 * addresses unless its 36-bit mode is turned on, which this driver
 * leaves off (Linux does the same behind bridges it does not trust). */
struct rtw89_pci_dma_ring {
    void *head;
    dma_addr_t dma;
    struct rtw89_pci_ch_dma_addr addr;
    u32 len;
    u32 desc_size;
    u32 wp; /* host idx */
    u32 rp; /* hw idx */
};

/* A transmit ring: its descriptors (TXBD), and for the data channels the
 * WD pages they point at - each the descriptor Realtek calls the WiFi
 * descriptor, then the frame's address - and a buffer per page the frame
 * is copied into. The firmware command channel (12) sends from its own
 * buffers, one per descriptor. */
#define RTW89_NYRF_TXWD_NUM 64
#define RTW89_NYRF_TXBUF    2048

struct rtw89_nyrf_txwd {
    u8 *vaddr;
    dma_addr_t paddr;
    u8 *buf;
    dma_addr_t buf_dma;
    u32 len;
    u16 seq;
    bool busy; /* given to the chip, its release report not yet back */
    u64 submitted_us;
};

struct rtw89_pci_tx_ring {
    struct rtw89_pci_dma_ring bd_ring;
    struct rtw89_nyrf_txwd wd[RTW89_NYRF_TXWD_NUM];
    u32 wd_next;  /* the next page to try */
    u32 wd_busy;  /* pages the chip has */
    u8 **cmd_buf; /* channel 12: a buffer per descriptor */
    dma_addr_t *cmd_dma;
    u32 txch;
    u64 tx_cnt, tx_acked, tx_retry_lmt, tx_life_time, tx_mac_id_drop, tx_full, tx_lost_report;
};

struct rtw89_pci_rx_ring {
    struct rtw89_pci_dma_ring bd_ring;
    u8 **buf;
    dma_addr_t *buf_dma;
    u32 buf_sz;
    u64 frames, errors;
    u32 short_logged;
};

struct rtw89_pci {
    void *mmap;
    const void *pdev; /* the pci_dev_t */
    struct rtw89_pci_tx_ring tx_rings[RTW89_TXCH_NUM];
    struct rtw89_pci_rx_ring rx_rings[RTW89_RXCH_NUM];
    bool running;
    u64 rdu, halt_c2h;
};

/* -- the rest of the state ----------------------------------------------------------- */

struct rtw89_hci_info {
    enum rtw89_hci_type type;
    u32 rpwm_addr;
    u32 cpwm_addr;
    bool paused;
};

struct rtw89_fw_info {
    const u8 *file;
    u32 file_size;
    int fw_format;
    u8 h2c_seq;
    u8 rec_seq;
    u8 h2c_counter;
    u8 c2h_counter;
    struct rtw89_fw_suit normal;
    struct rtw89_fw_suit wowlan;
    u32 feature_map;
};

struct rtw89_mac_info {
    struct rtw89_dle_info dle_info;
    struct rtw89_hfc_param hfc_param;
    enum rtw89_qta_mode qta_mode;
    u8 rpwm_seq_num;
    u8 cpwm_seq_num;
};

struct rtw89_hal {
    u32 rx_fltr;
    u8 cv;
    u8 acv;
    u32 antenna_tx;
    u32 antenna_rx;
    u8 tx_nss;
    u8 rx_nss;
    bool tx_path_diversity;
    bool ant_diversity;
    bool ant_diversity_fixed;
    bool support_cckpd;
    bool support_igi;
    struct rtw89_edcca_bak edcca_bak;
    u32 disabled_dm_bitmap;
};

/* Coexistence with the Bluetooth half, reduced to what this driver does
 * (rtw8852b.c): the antenna is Wi-Fi's, nyrf having no Bluetooth stack to
 * share it with; and what the chip's PTA set-up writes down. */
struct rtw89_btc {
    u8 ant_type;
    u8 btg_pos;
    struct {
        struct {
            struct {
                struct {
                    u32 init_ok;
                } map;
            } status;
        } wl;
    } cx;
    struct {
        struct rtw89_mac_ax_coex_gnt gnt;
        u8 wl_lna2;
    } dm;
};

/* The receive status a frame's PHY report is turned into: mac80211's
 * name, with only what the 8852B's query_ppdu fills - and the channel's
 * number in freq, its RTW89_BAND_* in band. */
struct ieee80211_rx_status {
    int freq;
    int band;
    s8 signal;
    u8 chains;
    s8 chain_signal[4];
};

struct rtw89_vif {
    u8 mac_id;
    u8 port;
    u8 mac_addr[ETH_ALEN];
    u8 bssid[ETH_ALEN];
    u8 phy_idx;
    u8 mac_idx;
    u8 net_type;
    u8 wifi_role;
    u8 self_role;
    u8 wmm;
    u8 bcn_hit_cond;
    u8 hit_rule;
    bool trigger;
    bool lsig_txop;
    u8 tgt_ind;
    u8 frm_tgt_ind;
    bool wowlan_pattern;
    bool wowlan_uc;
    bool wowlan_magic;
    u16 aid;
    u8 bss_color;
    u16 beacon_int;
    u8 dtim_period;
    enum rtw89_chanctx_idx chanctx_idx;
    struct rtw89_addr_cam_entry addr_cam;
    struct rtw89_bssid_cam_entry bssid_cam;
};

struct rtw89_sta {
    u8 mac_id;
    u8 addr[ETH_ALEN];
    u16 aid;
    struct rtw89_vif *rtwvif;
    struct rtw89_addr_cam_entry addr_cam;
    struct rtw89_bssid_cam_entry bssid_cam;
};

struct rtw89_dev {
    bool dbcc_en;
    const struct rtw89_chip_info *chip;
    const struct rtw89_pci_info *pci_info;
    const struct rtw89_rfe_parms *rfe_parms;
    struct rtw89_hal hal;
    struct rtw89_mac_info mac;
    struct rtw89_fw_info fw;
    struct rtw89_hci_info hci;
    struct rtw89_efuse efuse;
    struct rtw89_cam_info cam_info;

    DECLARE_BITMAP(flags, NUM_OF_RTW89_FLAGS);

    struct rtw89_dack_info dack;
    struct rtw89_iqk_info iqk;
    struct rtw89_dpk_info dpk;
    struct rtw89_rfk_mcc_info rfk_mcc;
    struct rtw89_lck_info lck;
    struct rtw89_rx_dck_info rx_dck;
    bool is_tssi_mode[RF_PATH_MAX];
    bool is_bt_iqk_timeout;

    struct {
        struct ewma_thermal avg_thermal[RF_PATH_MAX];
    } phystat;
    struct rtw89_fem_info fem;
    struct rtw89_txpwr_byrate byr[RTW89_BAND_NUM][RTW89_BYR_BW_NUM];
    struct rtw89_tssi_info tssi;
    struct rtw89_power_trim_info pwr_trim;
    struct rtw89_cfo_tracking_info cfo_tracking;
    struct rtw89_dig_info dig;
    struct {
        struct rtw89_phy_bb_gain_info ax;
    } bb_gain;
    struct rtw89_phy_efuse_gain efuse_gain;
    struct rtw89_ppdu_sts_info ppdu_sts;
    u8 total_sta_assoc;
    bool scanning;
    s16 last_cfo;
    u64 nyrf_ppdu_sts;

    struct rtw89_btc btc;

    /* the one channel, the one interface, the one peer */
    struct rtw89_chan chan;
    struct rtw89_chan_rcd chan_rcd;
    bool entity_active;
    struct rtw89_vif vif;
    struct rtw89_sta sta;

    struct rtw89_pci pci;
};

/* The one radio this driver can have. */
extern struct rtw89_dev rtw89_the_dev;

/* -- register access (pci.c) ----------------------------------------------------------- */

u8   rtw89_pci_ops_read8(struct rtw89_dev *rtwdev, u32 addr);
u16  rtw89_pci_ops_read16(struct rtw89_dev *rtwdev, u32 addr);
u32  rtw89_pci_ops_read32(struct rtw89_dev *rtwdev, u32 addr);
void rtw89_pci_ops_write8(struct rtw89_dev *rtwdev, u32 addr, u8 data);
void rtw89_pci_ops_write16(struct rtw89_dev *rtwdev, u32 addr, u16 data);
void rtw89_pci_ops_write32(struct rtw89_dev *rtwdev, u32 addr, u32 data);

static inline u8 rtw89_read8(struct rtw89_dev *rtwdev, u32 addr)
{
    return rtw89_pci_ops_read8(rtwdev, addr);
}

static inline u16 rtw89_read16(struct rtw89_dev *rtwdev, u32 addr)
{
    return rtw89_pci_ops_read16(rtwdev, addr);
}

static inline u32 rtw89_read32(struct rtw89_dev *rtwdev, u32 addr)
{
    return rtw89_pci_ops_read32(rtwdev, addr);
}

static inline void rtw89_write8(struct rtw89_dev *rtwdev, u32 addr, u8 data)
{
    rtw89_pci_ops_write8(rtwdev, addr, data);
}

static inline void rtw89_write16(struct rtw89_dev *rtwdev, u32 addr, u16 data)
{
    rtw89_pci_ops_write16(rtwdev, addr, data);
}

static inline void rtw89_write32(struct rtw89_dev *rtwdev, u32 addr, u32 data)
{
    rtw89_pci_ops_write32(rtwdev, addr, data);
}

static inline void rtw89_write8_set(struct rtw89_dev *rtwdev, u32 addr, u8 bit)
{
    u8 val;

    val = rtw89_read8(rtwdev, addr);
    rtw89_write8(rtwdev, addr, val | bit);
}

static inline void rtw89_write16_set(struct rtw89_dev *rtwdev, u32 addr, u16 bit)
{
    u16 val;

    val = rtw89_read16(rtwdev, addr);
    rtw89_write16(rtwdev, addr, val | bit);
}

static inline void rtw89_write32_set(struct rtw89_dev *rtwdev, u32 addr, u32 bit)
{
    u32 val;

    val = rtw89_read32(rtwdev, addr);
    rtw89_write32(rtwdev, addr, val | bit);
}

static inline void rtw89_write8_clr(struct rtw89_dev *rtwdev, u32 addr, u8 bit)
{
    u8 val;

    val = rtw89_read8(rtwdev, addr);
    rtw89_write8(rtwdev, addr, val & ~bit);
}

static inline void rtw89_write16_clr(struct rtw89_dev *rtwdev, u32 addr, u16 bit)
{
    u16 val;

    val = rtw89_read16(rtwdev, addr);
    rtw89_write16(rtwdev, addr, val & ~bit);
}

static inline void rtw89_write32_clr(struct rtw89_dev *rtwdev, u32 addr, u32 bit)
{
    u32 val;

    val = rtw89_read32(rtwdev, addr);
    rtw89_write32(rtwdev, addr, val & ~bit);
}

static inline u32 rtw89_read32_mask(struct rtw89_dev *rtwdev, u32 addr, u32 mask)
{
    u32 shift = __ffs(mask);
    u32 orig;
    u32 ret;

    orig = rtw89_read32(rtwdev, addr);
    ret = (orig & mask) >> shift;

    return ret;
}

static inline u16 rtw89_read16_mask(struct rtw89_dev *rtwdev, u32 addr, u32 mask)
{
    u32 shift = __ffs(mask);
    u32 orig;
    u32 ret;

    orig = rtw89_read16(rtwdev, addr);
    ret = (orig & mask) >> shift;

    return ret;
}

static inline u8 rtw89_read8_mask(struct rtw89_dev *rtwdev, u32 addr, u32 mask)
{
    u32 shift = __ffs(mask);
    u32 orig;
    u32 ret;

    orig = rtw89_read8(rtwdev, addr);
    ret = (orig & mask) >> shift;

    return ret;
}

static inline void rtw89_write32_mask(struct rtw89_dev *rtwdev, u32 addr, u32 mask, u32 data)
{
    u32 shift = __ffs(mask);
    u32 orig;
    u32 set;

    WARN(addr & 0x3, "should be 4-byte aligned, addr = 0x%08x", addr);

    orig = rtw89_read32(rtwdev, addr);
    set = (orig & ~mask) | ((data << shift) & mask);
    rtw89_write32(rtwdev, addr, set);
}

static inline void rtw89_write16_mask(struct rtw89_dev *rtwdev, u32 addr, u32 mask, u16 data)
{
    u32 shift;
    u16 orig, set;

    mask &= 0xffff;
    shift = __ffs(mask);

    orig = rtw89_read16(rtwdev, addr);
    set = (orig & ~mask) | ((data << shift) & mask);
    rtw89_write16(rtwdev, addr, set);
}

static inline void rtw89_write8_mask(struct rtw89_dev *rtwdev, u32 addr, u32 mask, u8 data)
{
    u32 shift;
    u8 orig, set;

    mask &= 0xff;
    shift = __ffs(mask);

    orig = rtw89_read8(rtwdev, addr);
    set = (orig & ~mask) | ((data << shift) & mask);
    rtw89_write8(rtwdev, addr, set);
}

static inline u32 rtw89_read_rf(struct rtw89_dev *rtwdev, enum rtw89_rf_path rf_path, u32 addr, u32 mask)
{
    return rtwdev->chip->ops->read_rf(rtwdev, rf_path, addr, mask);
}

static inline void rtw89_write_rf(struct rtw89_dev *rtwdev, enum rtw89_rf_path rf_path, u32 addr, u32 mask, u32 data)
{
    rtwdev->chip->ops->write_rf(rtwdev, rf_path, addr, mask, data);
}

/* The one channel context there is. */
static inline const struct rtw89_chan *rtw89_chan_get(struct rtw89_dev *rtwdev, enum rtw89_chanctx_idx idx)
{
    (void)idx;
    return &rtwdev->chan;
}

static inline const struct rtw89_chan_rcd *rtw89_chan_rcd_get(struct rtw89_dev *rtwdev, enum rtw89_chanctx_idx idx)
{
    (void)idx;
    return &rtwdev->chan_rcd;
}

static inline bool rtw89_is_rtl885xb(struct rtw89_dev *rtwdev)
{
    enum rtw89_core_chip_id chip_id = rtwdev->chip->chip_id;

    if (chip_id == RTL8852B || chip_id == RTL8851B || chip_id == RTL8852BT)
        return true;

    return false;
}

/* -- the files' interfaces to each other ----------------------------------------------- */

extern const struct rtw89_mac_size_set rtw89_mac_size;
u8   rtw89_encode_chan_idx(struct rtw89_dev *rtwdev, u8 central_ch, u8 band);
void rtw89_decode_chan_idx(struct rtw89_dev *rtwdev, u8 chan_idx, u8 *ch, u8 *band);

/* pci.c */
struct rtw89_core_tx_request;
int  rtw89_pci_alloc_rings(struct rtw89_dev *rtwdev);
void rtw89_pci_free_rings(struct rtw89_dev *rtwdev);
int  rtw89_pci_ops_mac_pre_init_ax(struct rtw89_dev *rtwdev);
int  rtw89_pci_ops_mac_post_init_ax(struct rtw89_dev *rtwdev);
int  rtw89_pci_ops_deinit(struct rtw89_dev *rtwdev);
void rtw89_pci_ctrl_dma_all(struct rtw89_dev *rtwdev, bool enable);
void rtw89_pci_link_cfg_nyrf(struct rtw89_dev *rtwdev);
int  rtw89_pci_h2c_write(struct rtw89_dev *rtwdev, struct rtw89_tx_desc_info *desc_info, const u8 *data, u32 len);
int  rtw89_pci_tx_frame(struct rtw89_dev *rtwdev, struct rtw89_tx_desc_info *desc_info, const u8 *frame, u32 len);
int  rtw89_pci_poll_rx(struct rtw89_dev *rtwdev, int budget);
int  rtw89_pci_poll_rpq(struct rtw89_dev *rtwdev);
int  rtw89_pci_check_isr(struct rtw89_dev *rtwdev);
void rtw89_pci_disable_intr_nyrf(struct rtw89_dev *rtwdev);
int  rtw89_pci_config_read8(struct rtw89_dev *rtwdev, u16 addr, u8 *value);
int  rtw89_pci_config_write8(struct rtw89_dev *rtwdev, u16 addr, u8 value);
void rtw89_core_fill_txdesc(struct rtw89_dev *rtwdev, struct rtw89_tx_desc_info *desc_info, void *txdesc);
void rtw89_pci_ring_info(struct rtw89_dev *rtwdev, u32 txch, u64 *cnt, u64 *acked, u64 *retry, u64 *other,
                         u32 *busy);
extern const struct rtw89_pci_info rtw8852b_pci_info;

/* main.c: a frame's release report (its WD page's sequence number) */
void rtw89_nyrf_tx_status(struct rtw89_dev *rtwdev, u32 txch, u16 seq, u8 tx_status);

/* mac.c */
int  rtw89_mac_partial_init(struct rtw89_dev *rtwdev, bool include_bb);
int  rtw89_mac_init(struct rtw89_dev *rtwdev);
void rtw89_mac_pwr_off(struct rtw89_dev *rtwdev);
int  rtw89_mac_setup_phycap(struct rtw89_dev *rtwdev);
int  rtw89_mac_vif_init(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif);
int  rtw89_mac_port_update(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif);
int  rtw89_mac_stop_sch_tx(struct rtw89_dev *rtwdev, u8 mac_idx, u32 *tx_en, enum rtw89_sch_tx_sel sel);
int  rtw89_mac_resume_sch_tx(struct rtw89_dev *rtwdev, u8 mac_idx, u32 tx_en);
void rtw89_mac_update_rts_threshold(struct rtw89_dev *rtwdev, u8 mac_idx);
int  rtw89_mac_coex_init(struct rtw89_dev *rtwdev, const struct rtw89_mac_ax_coex *coex);
int  rtw89_mac_cfg_gnt(struct rtw89_dev *rtwdev, const struct rtw89_mac_ax_coex_gnt *gnt_cfg);
int  rtw89_mac_cfg_ctrl_path(struct rtw89_dev *rtwdev, bool wl);
bool rtw89_mac_get_ctrl_path(struct rtw89_dev *rtwdev);
u32  rtw89_mac_get_err_status(struct rtw89_dev *rtwdev);
int  rtw89_mac_set_macid_pause(struct rtw89_dev *rtwdev, u8 macid, bool pause);
int  rtw89_mac_write_lte(struct rtw89_dev *rtwdev, const u32 offset, u32 val);
int  rtw89_mac_read_lte(struct rtw89_dev *rtwdev, const u32 offset, u32 *val);
extern const struct rtw89_mac_gen_def rtw89_mac_gen_ax;

/* fw.c */
int  rtw89_fw_recognize_nyrf(struct rtw89_dev *rtwdev, const u8 *file, u32 size);
int  rtw89_fw_download(struct rtw89_dev *rtwdev, enum rtw89_fw_type type, bool include_bb);
int  rtw89_fw_check_rdy(struct rtw89_dev *rtwdev, enum rtw89_fwdl_check_type type);
int  rtw89_fw_msg_reg(struct rtw89_dev *rtwdev, struct rtw89_mac_h2c_info *h2c_info,
                      struct rtw89_mac_c2h_info *c2h_info);
int  rtw89_h2c_tx(struct rtw89_dev *rtwdev, struct sk_buff *skb, bool fwdl);
void rtw89_h2c_pkt_set_hdr(struct rtw89_dev *rtwdev, struct sk_buff *skb, u8 type, u8 cat, u8 class, u8 func,
                           bool rack, bool dack, u32 len);
struct sk_buff *rtw89_fw_h2c_alloc_skb_with_hdr(struct rtw89_dev *rtwdev, u32 len);
struct sk_buff *rtw89_fw_h2c_alloc_skb_no_hdr(struct rtw89_dev *rtwdev, u32 len);
int  rtw89_fw_h2c_cam(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif, struct rtw89_sta *rtwsta,
                      const u8 *scan_mac_addr);
int  rtw89_fw_h2c_default_cmac_tbl(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif, struct rtw89_sta *rtwsta);
int  rtw89_fw_h2c_assoc_cmac_tbl(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif, struct rtw89_sta *rtwsta);
int  rtw89_fw_h2c_role_maintain(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif, struct rtw89_sta *rtwsta,
                                enum rtw89_upd_mode upd_mode);
int  rtw89_fw_h2c_join_info(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif, struct rtw89_sta *rtwsta,
                            bool dis_conn);
int  rtw89_fw_h2c_macid_pause(struct rtw89_dev *rtwdev, u8 sh, u8 grp, bool pause);
int  rtw89_fw_h2c_set_ofld_cfg(struct rtw89_dev *rtwdev);
int  rtw89_fw_h2c_rf_reg(struct rtw89_dev *rtwdev, struct rtw89_fw_h2c_rf_reg_info *info, u16 len, u8 page);
int  rtw89_fw_h2c_fw_log(struct rtw89_dev *rtwdev, bool enable);
void rtw89_fw_c2h_nyrf(struct rtw89_dev *rtwdev, const u8 *data, u32 len);
void rtw89_fw_c2h_counts(u32 out[3]);
int  rtw89_fw_h2c_ra(struct rtw89_dev *rtwdev, struct rtw89_ra_info *ra, bool csi);

/* cam.c */
int  rtw89_cam_init(struct rtw89_dev *rtwdev, struct rtw89_vif *vif);
void rtw89_cam_bssid_changed(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif);
void rtw89_cam_fill_addr_cam_info(struct rtw89_dev *rtwdev, struct rtw89_vif *vif, struct rtw89_sta *rtwsta,
                                  const u8 *scan_mac_addr, u8 *cmd);
int  rtw89_cam_fill_bssid_cam_info(struct rtw89_dev *rtwdev, struct rtw89_vif *rtwvif, struct rtw89_sta *rtwsta,
                                   u8 *cmd);

/* phy.c */
u32  rtw89_phy_read_rf_v1(struct rtw89_dev *rtwdev, enum rtw89_rf_path rf_path, u32 addr, u32 mask);
bool rtw89_phy_write_rf_v1(struct rtw89_dev *rtwdev, enum rtw89_rf_path rf_path, u32 addr, u32 mask, u32 data);
void rtw89_phy_init_bb_reg(struct rtw89_dev *rtwdev);
void rtw89_phy_init_rf_reg(struct rtw89_dev *rtwdev, bool noio);
void rtw89_phy_config_rf_reg_v1(struct rtw89_dev *rtwdev, const struct rtw89_reg2_def *reg,
                                enum rtw89_rf_path rf_path, void *extra_data);
void rtw89_phy_dm_init_nyrf(struct rtw89_dev *rtwdev);
void rtw89_phy_stat_thermal_update(struct rtw89_dev *rtwdev);
void rtw89_phy_load_txpwr_byrate(struct rtw89_dev *rtwdev, const struct rtw89_txpwr_table *tbl);
u32  rtw89_phy_read32_idx(struct rtw89_dev *rtwdev, u32 addr, u32 mask, enum rtw89_phy_idx phy_idx);
void rtw89_phy_write32_idx(struct rtw89_dev *rtwdev, u32 addr, u32 mask, u32 data, enum rtw89_phy_idx phy_idx);
void rtw89_phy_set_phy_regs(struct rtw89_dev *rtwdev, u32 addr, u32 mask, u32 val);
void rtw89_phy_write_reg3_tbl(struct rtw89_dev *rtwdev, const struct rtw89_phy_reg3_tbl *tbl);
void rtw89_rfk_parser(struct rtw89_dev *rtwdev, const struct rtw89_rfk_tbl *tbl);
u8   rtw89_phy_get_txsc(struct rtw89_dev *rtwdev, const struct rtw89_chan *chan, enum rtw89_bandwidth dbw);
s8   rtw89_phy_read_txpwr_byrate(struct rtw89_dev *rtwdev, u8 band, u8 bw, const struct rtw89_rate_desc *rate_desc);
s8   rtw89_phy_read_txpwr_limit(struct rtw89_dev *rtwdev, u8 band, u8 bw, u8 ntx, u8 rs, u8 bf, u8 ch);
s8   rtw89_phy_txpwr_dbm_to_mac(struct rtw89_dev *rtwdev, s8 dbm);
u32  rtw89_phy0_phy1_offset(struct rtw89_dev *rtwdev, u32 addr);
extern const struct rtw89_phy_gen_def rtw89_phy_gen_ax;

/* rtw8852b.c */
extern const struct rtw89_chip_info rtw8852b_chip_info;
void rtw89_btc_nyrf_init(struct rtw89_dev *rtwdev);
void rtw89_btc_nyrf_wl_only(struct rtw89_dev *rtwdev);

/* rfk.c */
void rtw8852b_rck(struct rtw89_dev *rtwdev);
void rtw8852b_dack(struct rtw89_dev *rtwdev, enum rtw89_chanctx_idx chanctx_idx);
void rtw8852b_iqk(struct rtw89_dev *rtwdev, enum rtw89_phy_idx phy_idx, enum rtw89_chanctx_idx chanctx_idx);
void rtw8852b_rx_dck(struct rtw89_dev *rtwdev, enum rtw89_phy_idx phy_idx, enum rtw89_chanctx_idx chanctx_idx);
void rtw8852b_dpk_init(struct rtw89_dev *rtwdev);
void rtw8852b_dpk(struct rtw89_dev *rtwdev, enum rtw89_phy_idx phy_idx, enum rtw89_chanctx_idx chanctx_idx);
void rtw8852b_dpk_track(struct rtw89_dev *rtwdev);
void rtw8852b_tssi(struct rtw89_dev *rtwdev, enum rtw89_phy_idx phy, bool hwtx_en,
                   enum rtw89_chanctx_idx chanctx_idx);
void rtw8852b_tssi_scan(struct rtw89_dev *rtwdev, enum rtw89_phy_idx phy, const struct rtw89_chan *chan);
void rtw8852b_wifi_scan_notify(struct rtw89_dev *rtwdev, bool scan_start, enum rtw89_phy_idx phy_idx,
                               enum rtw89_chanctx_idx chanctx_idx);
void rtw8852b_set_channel_rf(struct rtw89_dev *rtwdev, const struct rtw89_chan *chan, enum rtw89_phy_idx phy_idx);

/* coex, as rfk.c reports to it: the antenna stays Wi-Fi's (rtw8852b.c) */
void rtw89_btc_ntfy_wl_rfk(struct rtw89_dev *rtwdev, u8 phy_map, enum btc_wl_rfk_type type,
                           enum btc_wl_rfk_state state);

/* core.c */
int  rtw89_core_rx_init(struct rtw89_dev *rtwdev);
void rtw89_core_rx_nyrf(struct rtw89_dev *rtwdev, struct rtw89_rx_desc_info *desc_info, u8 *data, u32 len);
void rtw89_core_rx_flush_nyrf(struct rtw89_dev *rtwdev);
void rtw89_core_query_rxdesc(struct rtw89_dev *rtwdev, struct rtw89_rx_desc_info *desc_info, u8 *data,
                             u32 data_offset);

/* main.c: a calibration's line in the log, after it ran (rtw8852b.c) */
enum rtw89_nyrf_rfk {
    RTW89_NYRF_RFK_RCK,
    RTW89_NYRF_RFK_DACK,
    RTW89_NYRF_RFK_RX_DCK,
    RTW89_NYRF_RFK_IQK,
    RTW89_NYRF_RFK_TSSI,
    RTW89_NYRF_RFK_DPK,
};
void rtw89_nyrf_rfk_done(struct rtw89_dev *rtwdev, enum rtw89_nyrf_rfk which, u64 start_us);

/* main.c: a received frame, its descriptor, and its signal in dBm (0 if none) */
void rtw89_nyrf_rx_frame(struct rtw89_dev *rtwdev, const struct rtw89_rx_desc_info *desc, const u8 *data,
                         u32 len, int rssi);

/* table.c, rfk_table.c */
extern const struct rtw89_phy_table rtw89_8852b_phy_bb_table;
extern const struct rtw89_phy_table rtw89_8852b_phy_bb_gain_table;
extern const struct rtw89_phy_table rtw89_8852b_phy_radioa_table;
extern const struct rtw89_phy_table rtw89_8852b_phy_radiob_table;
extern const struct rtw89_phy_table rtw89_8852b_phy_nctl_table;
extern const struct rtw89_txpwr_track_cfg rtw89_8852b_trk_cfg;
extern const struct rtw89_rfe_parms rtw89_8852b_dflt_parms;

/* main.c: the clock and the heap, for compat.h */
u32 rtw89_now_ms(void);

extern const struct rtw8852bx_info rtw8852bx_info;

#include "inline.h"

#endif /* NYRF_RTW89_CORE_H */
