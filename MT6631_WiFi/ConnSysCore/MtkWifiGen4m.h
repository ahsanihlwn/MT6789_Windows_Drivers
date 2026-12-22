/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Portable freestanding MT6789 + MT6631 Wi-Fi Gen4m (CONNAC1.x soc2_1x1) engine:
 *   - LPCTL Driver-Own (0x18007000)
 *   - WPDMA TX/RX Ring & DMASHDL setup (0x18004000..0x18006FFF)
 *   - CONNAC v2 5-region firmware download (WPDMA Regions 0-2 + EMI Regions 3-4)
 *   - NIC Capability query (MAC address, HW/FW version)
 *   - Live 2.4/5 GHz scan (CMD_ID_SCAN_REQ_V2) & 802.11 Beacon/ProbeRsp parser
 *
 * Every register offset, bitmask, and wire format verified directly from shipped
 * MT6789 wlan_drv_gen4m_6789.ko.
 */
#ifndef MTK_WIFI6631_GEN4M_H_
#define MTK_WIFI6631_GEN4M_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MTK_WIFI6631_FW_COMMON_TRAILER_SIZE 36u /* 0x24 */
#define MTK_WIFI6631_FW_REGION_TRAILER_SIZE 40u /* 0x28 */
#define MTK_WIFI6631_FW_MAX_REGIONS         10u
#define MTK_WIFI6631_FW_CHUNK_SIZE          2048u /* 0x800 in wlanDownloadSectionV2 */

#define MTK_WIFI6631_FW_FEAT_ENCRYPT        (1u << 0) /* 0x01 */
#define MTK_WIFI6631_FW_FEAT_KEY_IDX_MASK   0x06u
#define MTK_WIFI6631_FW_FEAT_RESET_IV       (1u << 3) /* 0x08 */
#define MTK_WIFI6631_FW_FEAT_OVERRIDE_ADDR  (1u << 5) /* 0x20 */
#define MTK_WIFI6631_FW_FEAT_EMI_DL         (1u << 7) /* 0x80 */

#define MTK_WIFI6631_INIT_TXD_SIZE          0x40u /* 64 bytes: 32B HIF TXD + 32B INIT/CMD hdr */
#define MTK_WIFI6631_RXD_EVT_HDR_SIZE       0x14u /* 20 bytes: chip_info+0x54 / +0x58 */
#define MTK_WIFI6631_SCAN_REQ_V2_SIZE       0x4A4u /* 1188 bytes in scnSendScanReqV2 */

/* INIT_CMD / WIFI_CMD IDs verified from wlan_drv_gen4m_6789.ko */
#define MTK_WIFI6631_INIT_CMD_DL_CONFIG     0x01u
#define MTK_WIFI6631_INIT_CMD_WIFI_START    0x02u
#define MTK_WIFI6631_INIT_CMD_SCATTER_DATA  0x00u
#define MTK_WIFI6631_INIT_EVT_CMD_RESULT    0x01u

#define MTK_WIFI6631_CMD_BASIC_CONFIG       0x02u
#define MTK_WIFI6631_CMD_SCAN_REQ_V2        0x03u
#define MTK_WIFI6631_CMD_POWER_SAVE_MODE    0x05u
#define MTK_WIFI6631_CMD_ADD_REMOVE_KEY     0x07u
#define MTK_WIFI6631_CMD_SET_DOMAIN_INFO    0x0Fu
#define MTK_WIFI6631_CMD_BSS_ACTIVATE_CTRL  0x11u
#define MTK_WIFI6631_CMD_SET_BSS_INFO       0x12u
#define MTK_WIFI6631_CMD_UPDATE_STA_REC     0x13u
#define MTK_WIFI6631_CMD_REMOVE_STA_REC     0x14u
#define MTK_WIFI6631_CMD_PM_BSS_CONNECTED   0x16u
#define MTK_WIFI6631_CMD_BSS_ABORT          0x17u
#define MTK_WIFI6631_CMD_CH_PRIVILEGE       0x1Cu
#define MTK_WIFI6631_CMD_UPDATE_WMM_PARMS   0x1Du
#define MTK_WIFI6631_CMD_GET_NIC_CAPABILITY 0x80u
#define MTK_WIFI6631_EVT_NIC_CAPABILITY     0x01u
#define MTK_WIFI6631_EVT_RX_ADDBA           0x0Au
#define MTK_WIFI6631_EVT_RX_DELBA           0x0Bu
#define MTK_WIFI6631_EVT_SCAN_DONE          0x0Du
#define MTK_WIFI6631_EVT_CH_PRIVILEGE       0x15u
#define MTK_WIFI6631_EVT_TX_ADDBA           0x2Eu

/* Gen4m cipher suite IDs verified from mtk_cfg80211_add_key jump table */
#define MTK_WIFI6631_CIPHER_NONE            0u
#define MTK_WIFI6631_CIPHER_WEP40           1u
#define MTK_WIFI6631_CIPHER_TKIP            2u
#define MTK_WIFI6631_CIPHER_CCMP            4u
#define MTK_WIFI6631_CIPHER_WEP104          5u
#define MTK_WIFI6631_CIPHER_BIP             6u
#define MTK_WIFI6631_CIPHER_GCMP            11u

/* Gen4m WTBL entry indices verified from secPrivacySeekForBcEntry / secPrivacySeekForEntry */
#define MTK_WIFI6631_WTBL_BMC_IDX           4u
#define MTK_WIFI6631_WTBL_STA_IDX           5u

#define MTK_WIFI6631_MAX_RING_DESCS         128u
#define MTK_WIFI6631_TX_BUF_SIZE            2560u
#define MTK_WIFI6631_RX_BUF_SIZE            2048u
#define MTK_WIFI6631_MAX_SCAN_BSS           32u
#define MTK_WIFI6631_MAX_BEACON_BODY        512u
#define MTK_WIFI6631_MAX_ASSOC_FRAME        320u
#define MTK_WIFI6631_MAX_ETH_FRAME          1536u
#define MTK_WIFI6631_MAX_DOT11_FRAME        1664u

#define MTK_WIFI6631_RX_BA_MAX_TIDS         8u
#define MTK_WIFI6631_RX_BA_WIN_MAX          64u
#define MTK_WIFI6631_RX_BA_SN_MASK          0x0FFFu
#define MTK_WIFI6631_RX_BA_TIMEOUT_MS       50u

typedef struct {
  uint8_t  Valid;
  uint8_t  PendingDel;
  uint8_t  HasOverflow;
  uint8_t  Reserved;
  uint16_t WinSize;       /* 1..64 */
  uint16_t WinStart;      /* 0..4095: next expected SN */
  uint16_t FlushUntil;    /* 0..4095: force-pop/skip up to FlushUntil */
  uint16_t BufferedCount; /* occupied entries in Data[] */
  uint32_t FirstHoleMs;   /* timestamp (ms) when head hole appeared */
  uint16_t OverflowSn;
  uint16_t OverflowLen;
  uint8_t  OverflowData[MTK_WIFI6631_MAX_ETH_FRAME];
  uint8_t  Occupied[MTK_WIFI6631_RX_BA_WIN_MAX];
  uint16_t Len[MTK_WIFI6631_RX_BA_WIN_MAX];
  uint8_t  Data[MTK_WIFI6631_RX_BA_WIN_MAX][MTK_WIFI6631_MAX_ETH_FRAME];
} MTK_WIFI6631_RX_BA_TID;

typedef struct {
  MTK_WIFI6631_RX_BA_TID Tid[MTK_WIFI6631_RX_BA_MAX_TIDS];
} MTK_WIFI6631_RX_BA_STATE;

typedef struct {
  uint32_t DecompCrc;
  uint32_t DecompLen;
  uint32_t DecompBlkSize;
  uint32_t DestAddr;
  uint32_t Length;
  uint32_t FileOffset;
  uint8_t  FeatureSet;
} MTK_WIFI6631_FW_REGION;

typedef struct {
  uint8_t            ChipInfo;
  uint8_t            EcoCode;
  uint8_t            NumRegions;
  uint8_t            FormatVer;
  uint8_t            FormatFlag;
  char               RamVersion[11];
  char               BuildDate[16];
  uint32_t           TrailerCrc;
  uint32_t           OverrideEntryAddr;
  bool               HasOverrideEntry;
  uint32_t           TotalPayloadBytes;
  uint32_t           ReleaseInfoOffset;
  uint32_t           ReleaseInfoBytes;
  MTK_WIFI6631_FW_REGION Regions[MTK_WIFI6631_FW_MAX_REGIONS];
} MTK_WIFI6631_FW_IMAGE_INFO;

/* WPDMA TX/RX descriptor (16 bytes hardware layout) */
typedef struct {
  uint32_t Sdp0;
  uint32_t Ctrl0; /* BIT31=DDONE, BIT30=LS0, [29:16]=SDL0 */
  uint32_t Sdp1;
  uint32_t Ctrl1;
} MTK_WIFI6631_WPDMA_DESC;

typedef struct {
  uint32_t BaseReg;
  uint32_t CntReg;
  uint32_t CidxReg;
  uint32_t DidxReg;
  uint32_t RingSize;
} MTK_WIFI6631_WPDMA_RING_CFG;

/* Host-provided MMIO, EMI, cache, and delay operations */
typedef struct {
  void *Ctx;
  /* Offsets relative to 0x18004000 (covers 0x0000..0x2FFF: WPDMA + DMASHDL) */
  uint32_t (*ReadWpdma32)(void *Ctx, uint32_t OffFrom4000);
  void     (*WriteWpdma32)(void *Ctx, uint32_t OffFrom4000, uint32_t Val);
  /* Optional offsets relative to 0x18000000 (0x7000 WHLPCR, 0x7008, 0x80D0, 0xC1140) */
  uint32_t (*ReadBus32)(void *Ctx, uint32_t OffFrom18000000);
  void     (*WriteBus32)(void *Ctx, uint32_t OffFrom18000000, uint32_t Val);
  /* Write directly to CONNSYS EMI at (emi_base + EmiOffset) for Regions 3 & 4 */
  bool     (*WriteEmi)(void *Ctx, uint32_t EmiOffset, const uint8_t *Data, uint32_t Len);
  /* Optional ARM64 DMA cache maintenance (NULL if coherent/uncached) */
  void     (*CacheFlush)(void *Ctx, void *Va, size_t Len);
  void     (*CacheInv)(void *Ctx, void *Va, size_t Len);
  void     (*DelayUs)(void *Ctx, uint32_t Us);
} MTK_WIFI6631_OPS;

/* Caller-supplied DMA ring memory (must be < 4 GiB or 36-bit PA, 16-byte aligned) */
typedef struct {
  MTK_WIFI6631_WPDMA_DESC *DescVa;
  uint64_t             DescPa;
  uint8_t             *BufVa;     /* Count * BufStride bytes */
  uint64_t             BufPa;
  uint32_t             Count;     /* <= MTK_WIFI6631_MAX_RING_DESCS */
  uint32_t             BufStride; /* e.g. 2560 for TX, 2048 for RX */
  uint32_t             Cidx;
  uint32_t             Didx;
} MTK_WIFI6631_DMA_RING;

typedef struct {
  uint8_t  MacAddr[6];
  uint16_t Property;
  uint16_t HwVersion;
  uint16_t FwVersion;
  uint8_t  FwSubVersion;
  uint8_t  Valid;
  char     FwBuild[17];
} MTK_WIFI6631_NIC_CAPS;

typedef struct {
  uint8_t  Bssid[6];
  uint8_t  Channel;
  int8_t   RssiDbm;
  uint8_t  SsidLen;
  uint8_t  HasRsn;
  uint8_t  HasWpa;
  uint8_t  Privacy;
  uint8_t  IsProbeRsp;
  uint8_t  Reserved;
  uint16_t BodyLen;
  char     Ssid[33];
  uint8_t  Body[MTK_WIFI6631_MAX_BEACON_BODY]; /* 802.11 frame body after 24-byte MAC hdr */
} MTK_WIFI6631_SCAN_BSS;

typedef struct {
  uint8_t        Bssid[6];
  uint8_t        OwnMac[6];
  uint8_t        Ssid[32];
  uint8_t        SsidLen;
  uint8_t        Channel;
  uint8_t        Is5G;
  uint8_t        IsWpa2;
  uint8_t        CipherId;       /* MTK_WIFI6631_CIPHER_NONE / CCMP / TKIP */
  uint8_t        Reserved;
  uint16_t       CapInfo;        /* 802.11 Capability Info */
  const uint8_t *ExtraAssocIes;  /* Optional RSN/WPA IEs from OS */
  uint16_t       ExtraAssocIesLen;
} MTK_WIFI6631_CONNECT_REQ;

typedef struct {
  uint8_t  Connected;
  uint8_t  FailStage;            /* 0=ok, 1=act, 2=ch, 3=bss, 4=sta, 5=auth_tx, 6=auth_rx, 7=assoc_tx, 8=assoc_rx */
  uint16_t AuthStatusCode;
  uint16_t AssocStatusCode;
  uint16_t AssocId;
  uint8_t  WlanIdx;
  uint8_t  BmcWlanIdx;
  uint16_t AuthRspLen;
  uint16_t AssocReqBodyLen;
  uint16_t AssocRspBodyLen;
  uint8_t  AuthRspBody[64];
  uint8_t  AssocReqBody[MTK_WIFI6631_MAX_ASSOC_FRAME];
  uint8_t  AssocRspBody[MTK_WIFI6631_MAX_ASSOC_FRAME];
} MTK_WIFI6631_CONNECT_RESULT;

typedef enum {
  MTK_WIFI6631_TX_RING_DATA0 = 0, /* HW Ring 0  (0x4300) */
  MTK_WIFI6631_TX_RING_FWDL  = 1, /* HW Ring 3  (0x4330, INIT_CMD / FWDL) */
  MTK_WIFI6631_TX_RING_CMD   = 2  /* HW Ring 15 (0x43F0, Post-FWDL MCU CMD) */
} MTK_WIFI6631_TX_RING_ID;

typedef struct {
  MTK_WIFI6631_OPS      Ops;
  MTK_WIFI6631_DMA_RING TxDataRing; /* HW Ring 0  (0x4300) */
  MTK_WIFI6631_DMA_RING TxFwdlRing; /* HW Ring 3  (0x4330, INIT_CMD / FWDL) */
  MTK_WIFI6631_DMA_RING TxCmdRing;  /* HW Ring 15 (0x43F0, Post-FWDL MCU CMD) */
  MTK_WIFI6631_DMA_RING RxDataRing; /* RX Ring 0  (0x4400, Data & Mgmt) */
  MTK_WIFI6631_DMA_RING RxEvtRing;  /* RX Ring 1  (0x4410, Events) */
  uint8_t           CmdSeq;
  uint8_t           ScanSeq;
  uint8_t           ChToken;
  uint8_t           FwReady;
  uint8_t           DriverOwned;
  uint8_t           StaActivated;
  uint8_t           StaConnected;
  uint8_t           StaWlanIdx;
  uint8_t           StaBmcIdx;
  uint8_t           StaBssid[6];
  uint8_t           StaOwnMac[6];
  uint8_t           StaChannel;
  uint8_t           StaIs5G;
  uint16_t          StaAid;
  uint16_t          MgmtSeq;
  uint16_t          TxDataTokenSeq;
  uint32_t          LastErrorStage;
  uint32_t          LastSwSync0;
  uint32_t          TxCmdCount;
  uint32_t          TxDataCount;
  uint32_t          TxEapolCount;
  uint32_t          RxEvtCount;
  uint32_t          RxDataCount;
  uint32_t          RxEthCount;
  uint32_t          RxEapolCount;
  uint32_t          LastRxDw0;
  uint32_t          LastRxFc0;
  uint32_t          LastWaitRxSeen;
  uint32_t          LastEvtId;
  uint32_t          TxFreeDoneCount;
  uint32_t          TxTokenFreedCount;
  uint32_t          TxRingBusyCount;
  uint32_t          TxTokenStallResets;
  uint32_t          LastTxFreeSeenAtTick;
  uint32_t          TxTokenStallTicks;
  uint32_t          LastTxFreeDw0;
  uint32_t          LastTxFreeDw1;
  uint32_t          LastTxFreeDw2;
  uint32_t          Tx0FailCount;
  uint32_t          Tx0LastDesc0;
  uint8_t           TxDataFixedRate;
  uint8_t           ReservedPad[3];
  volatile uint8_t  TxSlotBusy[MTK_WIFI6631_MAX_RING_DESCS];
  uint32_t          RxDeauthCount;
  uint32_t          RxDeauthIgnoredCount;
  uint32_t          LastDeauthReason;
  /* Software RX Block Ack reordering state (optional caller-allocated ~780 KiB buffer) */
  MTK_WIFI6631_RX_BA_STATE *RxBa;
  uint32_t          RxNowMs;
  uint32_t          RxBaAddCount;
  uint32_t          RxBaDelCount;
  uint32_t          RxBaBarCount;
  uint32_t          RxBaReorderCount;
  uint32_t          RxBaDupDropCount;
  uint32_t          RxBaTimeoutCount;
  uint32_t          RxBaNoSnCount;
  uint32_t          LastRxDataDw0;
  uint32_t          LastRxG3Dw0;
  uint32_t          LastRxG3Dw1;
  uint32_t          LastRxBaInfo;
  uint32_t          LastAssocRspHtCap;
  uint32_t          LastAssocRspVhtCap;
  uint16_t          LastAssocRspVhtRxMcs;
  uint16_t          LastAssocRspVhtTxMcs;
  uint8_t           LastAssocRspHasVht;
  uint8_t           LastAssocRspSco;
  uint8_t           LastAssocRspVhtBw;
  uint8_t           LastAssocRspVhtS1;
  uint8_t           LastAssocRspVhtS2;
  uint8_t           LastAssocRspPad[3];
  uint32_t          Stage7Gp15[8]; /* DMASHDL GP15 snapshots across ConnectSta Stage 7 */
  /* Reusable scratch buffers (keeps stack frames < 256 B for UEFI & Windows kernel) */
  uint8_t           ScratchTx[MTK_WIFI6631_TX_BUF_SIZE];
  uint8_t           ScratchRx[MTK_WIFI6631_RX_BUF_SIZE];
  uint8_t           ScratchPay[MTK_WIFI6631_SCAN_REQ_V2_SIZE];
} MTK_WIFI6631_DEV;

/* Pure helpers (host unit-tested) */
bool MtkWifi6631ParseFwTrailer(const uint8_t *FileData, size_t FileSize,
                                MTK_WIFI6631_FW_IMAGE_INFO *Info);
void MtkWifi6631GetDefaultRings(MTK_WIFI6631_WPDMA_RING_CFG *TxDataRing0,
                                 MTK_WIFI6631_WPDMA_RING_CFG *TxCmdRing,
                                 MTK_WIFI6631_WPDMA_RING_CFG *RxDataRing0,
                                 MTK_WIFI6631_WPDMA_RING_CFG *RxEvtRing1);
uint32_t MtkWifi6631ComputeDataMode(uint8_t FeatureSet, bool IsWa);
uint32_t MtkWifi6631BuildInitCmd(uint8_t *OutBuf, uint32_t OutCap,
                                  uint8_t CmdId, uint8_t SeqNum,
                                  const uint8_t *Payload, uint32_t PayloadLen);
uint32_t MtkWifi6631BuildWifiCmd(uint8_t *OutBuf, uint32_t OutCap,
                                  uint8_t CmdId, uint8_t ExtCmdId,
                                  uint8_t SetQuery, uint8_t SeqNum,
                                  const uint8_t *Payload, uint32_t PayloadLen);
uint32_t MtkWifi6631BuildMgmtTxd(uint8_t *Out32, uint16_t FrameLen,
                                  uint8_t WlanIdx, uint8_t Fc0, bool Is5G);
uint32_t MtkWifi6631BuildSecEthTxd(uint8_t *Out32, uint16_t EthLen,
                                    uint8_t WlanIdx, bool Protected, bool Is5G);
uint32_t MtkWifi6631BuildDataEthTxdTxp(uint8_t *Out64, uint16_t EthLen,
                                        uint8_t WlanIdx, bool Protected,
                                        uint16_t TokenId, uint64_t PayloadPa);
uint32_t MtkWifi6631BuildAuthReqFrame(uint8_t *Out, uint32_t Cap,
                                       const uint8_t Bssid[6],
                                       const uint8_t OwnMac[6],
                                       uint16_t SeqNum);
uint32_t MtkWifi6631BuildAssocReqFrame(uint8_t *Out, uint32_t Cap,
                                        const MTK_WIFI6631_CONNECT_REQ *Req,
                                        uint16_t SeqNum,
                                        uint16_t *OutBodyOffset);
uint32_t MtkWifi6631BuildDeauthFrame(uint8_t *Out, uint32_t Cap,
                                      const uint8_t Bssid[6],
                                      const uint8_t OwnMac[6],
                                      uint16_t SeqNum, uint16_t Reason);
bool MtkWifi6631ParseNicCapabilityEvent(const uint8_t *RxBuf, uint32_t RxLen,
                                         MTK_WIFI6631_NIC_CAPS *Caps);
bool MtkWifi6631ParseRxBeacon(const uint8_t *RxBuf, uint32_t RxLen,
                               MTK_WIFI6631_SCAN_BSS *OutBss);
bool MtkWifi6631ParseRxEthFrame(const uint8_t *RxBuf, uint32_t RxLen,
                                 uint8_t *OutEth, uint32_t OutCap,
                                 uint32_t *OutEthLen, bool *OutIsDeauth);
bool MtkWifi6631MatchStaDeauth(const uint8_t *RxBuf, uint32_t RxLen,
                                const uint8_t StaBssid[6], const uint8_t StaOwnMac[6],
                                uint16_t *OutReason);
uint32_t MtkWifi6631EthToDot11(const uint8_t *Eth, uint32_t EthLen,
                                const uint8_t Bssid[6], uint16_t SeqNum,
                                uint8_t *OutDot11, uint32_t OutCap);
uint32_t MtkWifi6631Dot11ToEth(const uint8_t *Dot11, uint32_t Dot11Len,
                                uint8_t *OutEth, uint32_t OutCap,
                                bool *OutProtected);

/* Hardware operations */
bool MtkWifi6631ClaimDriverOwn(MTK_WIFI6631_DEV *Dev, uint32_t TimeoutMs);
bool MtkWifi6631InitWpdma(MTK_WIFI6631_DEV *Dev);
bool MtkWifi6631SetFwdlMode(MTK_WIFI6631_DEV *Dev, bool Enable);
bool MtkWifi6631TxRingSend(MTK_WIFI6631_DEV *Dev, MTK_WIFI6631_TX_RING_ID RingId,
                            const uint8_t *Packet, uint32_t Len,
                            uint32_t TimeoutMs);
int  MtkWifi6631RxRingPoll(MTK_WIFI6631_DEV *Dev, bool UseEvtRing,
                            uint8_t *OutBuf, uint32_t OutCap,
                            uint32_t *OutLen);
bool MtkWifi6631DownloadFw(MTK_WIFI6631_DEV *Dev,
                            const uint8_t *FwData, size_t FwSize,
                            MTK_WIFI6631_FW_IMAGE_INFO *OutInfo);
bool MtkWifi6631QueryNicCapability(MTK_WIFI6631_DEV *Dev,
                                    MTK_WIFI6631_NIC_CAPS *OutCaps,
                                    uint32_t TimeoutMs);
bool MtkWifi6631UpdateBasicConfig(MTK_WIFI6631_DEV *Dev);
bool MtkWifi6631SetDomainInfo(MTK_WIFI6631_DEV *Dev);
bool MtkWifi6631SetPowerSaveProfile(MTK_WIFI6631_DEV *Dev, uint8_t Profile);
bool MtkWifi6631UpdateWmmParms(MTK_WIFI6631_DEV *Dev, bool IsQbss);
bool MtkWifi6631PmIndicateBssConnected(MTK_WIFI6631_DEV *Dev, uint16_t Aid,
                                        uint16_t BeaconInterval, uint8_t DtimPeriod);
bool MtkWifi6631ScanNetworks(MTK_WIFI6631_DEV *Dev, bool ActiveScan,
                              MTK_WIFI6631_SCAN_BSS *OutList, uint32_t MaxBss,
                              uint32_t *OutCount, uint32_t TimeoutMs);
bool MtkWifi6631ActivateStaNetwork(MTK_WIFI6631_DEV *Dev, const uint8_t OwnMac[6],
                                    bool Activate);
bool MtkWifi6631SetChannelPrivilege(MTK_WIFI6631_DEV *Dev, uint8_t Channel,
                                     bool Is5G, bool Abort,
                                     uint32_t MaxIntervalMs);
bool MtkWifi6631UpdateBssInfo(MTK_WIFI6631_DEV *Dev, const MTK_WIFI6631_CONNECT_REQ *Req,
                               bool Connected, uint8_t StaRecIdx);
bool MtkWifi6631UpdateStaRec(MTK_WIFI6631_DEV *Dev, const MTK_WIFI6631_CONNECT_REQ *Req,
                              uint8_t StaState, uint16_t Aid);
bool MtkWifi6631RemoveStaRec(MTK_WIFI6631_DEV *Dev, uint8_t StaRecIdx, uint8_t WlanIdx);
bool MtkWifi6631SetCipherKey(MTK_WIFI6631_DEV *Dev, bool Add, bool Pairwise,
                              bool TxKey, uint8_t CipherId, uint8_t KeyId,
                              const uint8_t PeerMac[6], const uint8_t *KeyMat,
                              uint8_t KeyLen);
bool MtkWifi6631ConnectSta(MTK_WIFI6631_DEV *Dev, const MTK_WIFI6631_CONNECT_REQ *Req,
                            MTK_WIFI6631_CONNECT_RESULT *OutRes, uint32_t TimeoutMs);
bool MtkWifi6631DisconnectSta(MTK_WIFI6631_DEV *Dev);
bool MtkWifi6631CanSendDataEth(MTK_WIFI6631_DEV *Dev);
void MtkWifi6631ResetTxSlots(MTK_WIFI6631_DEV *Dev);
bool MtkWifi6631TxWatchdogTick(MTK_WIFI6631_DEV *Dev);
bool MtkWifi6631SendEthFrame(MTK_WIFI6631_DEV *Dev, const uint8_t *EthFrame,
                              uint32_t EthLen, bool Protected, bool ForceCmdRing);
int  MtkWifi6631PollRxEthFrame(MTK_WIFI6631_DEV *Dev, uint8_t *OutEth,
                                uint32_t OutCap, uint32_t *OutEthLen,
                                bool *OutIsDeauth);
int  MtkWifi6631PollRxEthFrameBatch(MTK_WIFI6631_DEV *Dev, uint8_t *OutEth,
                                     uint32_t OutCap, uint32_t *OutEthLen,
                                     bool *OutIsDeauth, uint32_t *DirtyRings);
void MtkWifi6631CommitRxRings(MTK_WIFI6631_DEV *Dev, uint32_t DirtyRings);
void MtkWifi6631RxBaReset(MTK_WIFI6631_DEV *Dev);
bool MtkWifi6631RxBaTick(MTK_WIFI6631_DEV *Dev, uint32_t NowMs);

#ifdef __cplusplus
}
#endif

#endif /* MTK_WIFI6631_GEN4M_H_ */
