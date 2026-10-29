//
//  RTL8192EE_regs.h
//  Register definitions ported from Linux rtlwifi (GPLv2).
//  Sources:
//    drivers/net/wireless/realtek/rtlwifi/rtl8192ee/reg.h
//    drivers/net/wireless/realtek/rtlwifi/rtl8192ee/fw.h
//    drivers/net/wireless/realtek/rtlwifi/rtl8192ee/fw.c
//
//  Copyright (c) 2009-2014 Realtek Corporation (original definitions).
//  macOS IOKit adaptation: bring-up scaffold.
//

#ifndef RTL8192EE_REGS_H
#define RTL8192EE_REGS_H

// PCI IDs
#define RTL8192EE_VENDOR_ID         0x10EC
#define RTL8192EE_DEVICE_ID         0x818B
#define RTL8192EE_IOPCI_MATCH       "0x818B10EC"

// BAR0 offsets (from Linux reg.h)
#define REG_SYS_ISO_CTRL            0x0000
#define REG_SYS_SWR_CTRL1           0x0010
#define REG_SPS0_CTRL               0x0011
#define REG_SYS_FUNC_EN             0x0002
#define REG_APS_FSMCO               0x0004
#define REG_SYS_CLKR                0x0008
#define REG_9346CR                  0x000A
#define REG_RSV_CTRL                0x001C
#define REG_MAC_PHY_CTRL            0x002C
#define REG_RF_CTRL                 0x001F
#define REG_EFUSE_CTRL              0x0030
#define REG_EFUSE_ACCESS            0x00CF
#define REG_AFE_CTRL2               0x0028
#define REG_AFE_XTAL_CTRL           0x0024
#define REG_AFE_CTRL4               0x0078
#define REG_EFUSE_TEST              0x0034
#define REG_GPIO_MUXCFG             0x0040
#define REG_LEDCFG0                 0x004C
#define REG_MCUFWDL                 0x0080
#define REG_HIMR                    0x00B0
#define REG_HISR                    0x00B4
#define REG_HIMRE                   0x00B8
#define REG_HISRE                   0x00BC
#define REG_HPON_FSM                0x00EC
#define REG_SYS_CFG1                0x00F0
#define REG_CR                      0x0100
#define REG_PBP                     0x0104
#define REG_TRXDMA_CTRL             0x010C
#define REG_TRXFF_BNDY              0x0114
#define REG_CPWM                    0x012F
#define REG_FWIMR                   0x0130
#define REG_FWISR                   0x0134
#define REG_HMETFR                  0x01CC
#define REG_HMEBOX_0                0x01D0
#define REG_HMEBOX_1                0x01D4
#define REG_HMEBOX_2                0x01D8
#define REG_HMEBOX_3                0x01DC
#define REG_LLT_INIT                0x01E0
#define REG_HMEBOX_EXT_0            0x01F0
#define REG_HMEBOX_EXT_1            0x01F4
#define REG_HMEBOX_EXT_2            0x01F8
#define REG_HMEBOX_EXT_3            0x01FC
#define REG_RQPN                    0x0200
#define REG_FIFOPAGE                0x0204
#define REG_DWBCN0_CTRL             0x0208
#define REG_TXDMA_STATUS            0x0210
#define REG_AUTO_LLT                0x0224
#define REG_DWBCN1_CTRL             0x0228
#define REG_RXDMA_CONTROL           0x0286
#define REG_PCIE_CTRL_REG           0x0300
#define REG_INT_MIG                 0x0304
#define REG_BCNQ_DESA               0x0308
#define REG_MGQ_DESA                0x0310
#define REG_VOQ_DESA                0x0318
#define REG_VIQ_DESA                0x0320
#define REG_BEQ_DESA                0x0328
#define REG_BKQ_DESA                0x0330
#define REG_RX_DESA                 0x0338
#define REG_HQ0_DESA                0x0340
#define REG_RX_RP                   0x03B4
#define REG_MGQ_TXBD_NUM            0x0380
#define REG_VOQ_TXBD_IDX            0x03A0
#define REG_VIQ_TXBD_IDX            0x03A4
#define REG_BEQ_TXBD_IDX            0x03A8
#define REG_BKQ_TXBD_IDX            0x03AC
#define REG_MGQ_TXBD_IDX            0x03B0
#define REG_RX_RXBD_NUM             0x0382
#define REG_VOQ_TXBD_NUM            0x0384
#define REG_VIQ_TXBD_NUM            0x0386
#define REG_BEQ_TXBD_NUM            0x0388
#define REG_BKQ_TXBD_NUM            0x038A
#define REG_TXPKT_EMPTY             0x041A
#define REG_FWHW_TXQ_CTRL           0x0420
#define REG_BCNQ_BDNY               0x0424
#define REG_MGQ_BDNY                0x0425
#define REG_SPEC_SIFS               0x0428
#define REG_RETRY_LIMIT             0x042A
#define REG_DARFRC                  0x0430
#define REG_RARFRC                  0x0438
#define REG_RRSR                    0x0440
#define REG_ARFR0                   0x0444
#define REG_ARFR1                   0x044C
#define REG_BCNQ1_BDNY              0x0457
#define REG_FAST_EDCA_CTRL          0x0460
#define REG_MAX_AGGR_NUM            0x04CA
#define REG_BAR_MODE_CTRL           0x04CC
#define REG_TXPAUSE                 0x0522
#define STOPMGT                     (1U << 4)
#define REG_PIFS                    0x0512
#define REG_SIFS_CTX                0x0514
#define REG_SIFS_TRX                0x0516
#define REG_AGGR_BREAK_TIME         0x051A
#define REG_SLOT                    0x051B
#define REG_BCN_CTRL                0x0550
#define REG_BCN_CTRL_1              0x0551
#define REG_TBTT_PROHIBIT           0x0540
#define REG_NAV_PROT_LEN            0x0546
#define REG_PROT_MODE_CTRL          0x04C8
#define REG_ATIMWND                 0x055A
#define REG_BCN_MAX_ERR             0x055D
#define REG_TSFTR                   0x0560
#define REG_MAC_CR                  0x0600
#define REG_BWOPMODE                0x0603
#define REG_TCR                     0x0604
#define REG_RCR                     0x0608
#define REG_RX_PKT_LIMIT            0x060C
#define REG_RX_DRVINFO_SZ           0x060F
#define REG_MAC_SPEC_SIFS           0x063A
#define REG_ACKTO                   0x0640
#define REG_FWHW_TXQ_CTRL           0x0420
#define REG_HWSEQ_CTRL              0x0423
#define REG_MACID                   0x0610
#define REG_BSSID                   0x0618
#define REG_MAR                     0x0620
#define REG_DUAL_TSF_RST            0x0553

// WMAC security / CAM (v0.11.0 WPA2)
#define REG_CAMCMD                  0x0670
#define REG_CAMWRITE                0x0674
#define REG_CAMREAD                 0x0678
#define REG_CAMDBG                  0x067C
#define REG_SECCFG                  0x0680

#define CAM_VALID                   0x8000
#define CAM_AES                     0x04
#define CAM_PAIRWISE_KEY_POSITION   4
#define TOTAL_CAM_ENTRY             32
#define SCR_TXENCENABLE             0x04
#define SCR_RXDECENABLE             0x08
#define SCR_TXBCUSEDK               0x40
#define SCR_RXBCUSEDK               0x80

// MCUFWDL bits (from Linux reg.h)
#define MCUFWDL_EN                  (1U << 0)
#define MCUFWDL_RDY                 (1U << 1)
#define FWDL_CHKSUM_RPT             (1U << 2)
#define MACINI_RDY                  (1U << 3)
#define BBINI_RDY                   (1U << 4)
#define RFINI_RDY                   (1U << 5)
#define WINTINI_RDY                 (1U << 6)
#define CPRST                       (1U << 23)

// Firmware download constants (from Linux fw.h)
#define FW_8192C_SIZE               0x8000
#define FW_8192C_START_ADDRESS      0x1000
#define FW_8192C_END_ADDRESS        0x5FFF
#define FW_8192C_PAGE_SIZE          4096
#define FW_8192C_POLLING_DELAY      5       // us base
#define FW_8192C_POLLING_TIMEOUT_COUNT 3000

// Linux firmware header (struct rtlwifi_firmware_header)
struct RTL8192EEFwHeader {
    UInt16 signature;   // LE; 0x92E0 mask 0xFFF0 means header present
    UInt8  category;
    UInt8  function;
    UInt16 version;     // LE
    UInt8  subversion;
    UInt8  rsvd1;
    UInt8  month;
    UInt8  date;
    UInt8  hour;
    UInt8  minute;
    UInt16 ramCodeSize; // LE
    UInt16 rsvd2;
    UInt32 svnIndex;
    UInt32 rsvd3;
    UInt32 rsvd4;
    UInt32 rsvd5;
} __attribute__((packed));

#define RTL8192EE_FW_SIG_MASK   0xFFF0
#define RTL8192EE_FW_SIG_VALUE  0x92E0

// MGMT TX (new TRX flow, minimal probe path)
#define QSLT_MGNT                   0x12
#define DESC_RATE1M                 0x00
#define DESC_RATE6M                 0x04
#define DESC_RATE54M                0x0B
#define QSLT_BE                     0x00
// v0.10.10: 512 BDs, matching Linux's TX_DESC_NUM_92E. The old 8-entry ring
// let the TX DMA prefetch wrap onto stale descriptors (old len/psb/addr)
// after a few frames; frames "completed" but never radiated and the queue
// wedged. 512 also matches the documented TX_DESC_NUM_92E geometry.
#define RTL8192EE_MGMT_TX_ENTRIES   512
#define RTL8192EE_TX_DESC_SIZE      64
#define RTL8192EE_TX_BD_DWORDS      16
#define RTL8192EE_TX_PKT_CHUNK      2048
#define RTL8192EE_DATA_TX_ENTRIES   32
#define RTL8192EE_DATA_PKT_CHUNK    2048

// BB/RF access (RFPGA + RF serial, 92E layout verified vs Linux)
#define RFPGA0_RFMOD                0x0800
#define RFPGA0_XA_HSSIPARA1         0x0820
#define RFPGA0_XA_HSSIPARA2         0x0824
#define RFPGA0_XB_HSSIPARA1         0x0828
#define RFPGA0_XB_HSSIPARA2         0x082C
#define RFPGA0_XA_LSSIPARAM         0x0840
#define RFPGA0_XB_LSSIPARAM         0x0844
#define RFPGA0_XA_LSSIREADBACK      0x08A0
#define RFPGA0_XB_LSSIREADBACK      0x08A4
#define RFPGA0_XA_HSPIREADBACK      0x08B8
#define RFPGA0_XB_HSPIREADBACK      0x08BC
#define BCCKEN                      0x01000000
#define BOFDMEN                     0x02000000
#define BLSSIREADADDRESS            0x7F800000
#define BLSSIREADEDGE               0x80000000
#define BLSSIREADBACKDATA           0x000FFFFF
#define RF_CHNLBW                   0x18
#define RFREG_OFFSET_MASK           0x000FFFFF
#define MASKDWORD                   0xFFFFFFFF

// Passive-scan channel (1-14). The RF channel number occupies the low 10
// bits of RF 0x18 (Linux sw_chnl mask 0x3FF); v0.5.0 preserved a reset
// channel field of 0 and tuned nowhere. Default 1; change + rebuild to
// match a known AP channel.
#define RTL8192EE_CHANNEL           1

// HIMR/HISR bits (92C-family layout shared by 8192EE)
#define IMR_BEDOK                   (1U << 4)
#define IMR_MGNTDOK                 (1U << 6)
#define IMR_ROK                     (1U << 0)
#define IMR_RDU                     (1U << 1)
#define IMR_C2HCMD                  (1U << 10)
// Observed live (v0.5.2 debug dump): HISR bit 20 pending while ROK never
// fires. Unmasked in v0.5.3 to prove IRQ delivery end-to-end: if these
// arrive, delivery works and the radio is merely deaf; if not, MSI/legacy
// routing itself is broken.
#define IMR_BIT20                   (1U << 20)

// RX buffer-descriptor ring (new TRX flow): 16-byte descs, one 4K page
// buffer each (single page => physically contiguous by construction).
#define RTL8192EE_RX_COUNT          64
#define RTL8192EE_RX_BUF_SIZE       9216
// Advertised DMA capacity (Linux MAX_RECEIVE_BUFFER_SIZE 8192 + RX_DESC_SIZE 24).
// 4K was too small: an oversized frame left FS/LS clear forever and wedged the ring.
#define RTL8192EE_RX_DMA_LEN        (8192 + 24)
#define RTL8192EE_RX_DESC_BYTES     (RTL8192EE_RX_COUNT * 16)

// RCR accept-all for passive scan (v0.4): unicast+multicast+broadcast+
// promiscuous-physical with CRC/ICV filtering, Mgmt+Ctrl+Data frames.
// No BSSID match (we are not associated).
#define RCR_ACCEPT_ALL              0x0000380F
// Retain the CCMP MIC (and WEP/TKIP ICV) at the end of the RX packet.
// The driver strips the CCMP header/MIC itself, exactly as mac80211 does
// after RX_FLAG_DECRYPTED. Without APP_MIC the MAC removes the MIC and the
// RX length would still describe it, corrupting the last payload bytes.
#define RCR_APP_MIC                 (1U << 30)
#define RCR_APP_ICV                 (1U << 29)

// EFUSE logical map: 8 bytes per section; MAC is section 26 (offset 0xD0).
#define RTL8192EE_EFUSE_MAC_OFFSET  0xD0
#define RTL8192EE_EFUSE_MAC_SECTION (RTL8192EE_EFUSE_MAC_OFFSET / 8)
#define RTL8192EE_EFUSE_MAX_ADDR    512

#endif /* RTL8192EE_REGS_H */
