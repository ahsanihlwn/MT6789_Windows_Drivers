/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "MtkWifiGen4m.h"
#include "MtkConnSysRegs.h"

static uint16_t ReadLe16(const uint8_t *P) {
  return (uint16_t)((uint16_t)P[0] | ((uint16_t)P[1] << 8));
}

static uint32_t ReadLe32(const uint8_t *P) {
  return (uint32_t)P[0] |
         ((uint32_t)P[1] << 8) |
         ((uint32_t)P[2] << 16) |
         ((uint32_t)P[3] << 24);
}

static void WriteLe16(uint8_t *P, uint16_t V) {
  P[0] = (uint8_t)(V & 0xFFu);
  P[1] = (uint8_t)((V >> 8) & 0xFFu);
}

static void WriteLe32(uint8_t *P, uint32_t V) {
  P[0] = (uint8_t)(V & 0xFFu);
  P[1] = (uint8_t)((V >> 8) & 0xFFu);
  P[2] = (uint8_t)((V >> 16) & 0xFFu);
  P[3] = (uint8_t)((V >> 24) & 0xFFu);
}

static void MemZero(void *Dst, size_t Len) {
  uint8_t *p = (uint8_t *)Dst;
  while (Len > 0u && (((uintptr_t)p & 7u) != 0u)) {
    *p++ = 0u;
    Len--;
  }
  {
    uint64_t *p64 = (uint64_t *)p;
    while (Len >= 32u) {
      p64[0] = 0u; p64[1] = 0u; p64[2] = 0u; p64[3] = 0u;
      p64 += 4; Len -= 32u;
    }
    while (Len >= 8u) {
      *p64++ = 0u;
      Len -= 8u;
    }
    p = (uint8_t *)p64;
  }
  while (Len-- > 0u) *p++ = 0u;
}

static void MemCopy(void *Dst, const void *Src, size_t Len) {
  uint8_t *d = (uint8_t *)Dst;
  const uint8_t *s = (const uint8_t *)Src;
  /* Align Src to 8 bytes first so Normal Non-Cacheable EMI reads always issue
   * 64-bit/128-bit DRAM transactions instead of 1-byte volatile loads. */
  while (Len > 0u && (((uintptr_t)s & 7u) != 0u)) {
    *d++ = *s++;
    Len--;
  }
  if (((uintptr_t)d & 7u) == 0u) {
    uint64_t *d64 = (uint64_t *)d;
    const uint64_t *s64 = (const uint64_t *)s;
    while (Len >= 32u) {
      uint64_t v0 = s64[0], v1 = s64[1], v2 = s64[2], v3 = s64[3];
      d64[0] = v0; d64[1] = v1; d64[2] = v2; d64[3] = v3;
      s64 += 4; d64 += 4; Len -= 32u;
    }
    while (Len >= 8u) {
      *d64++ = *s64++;
      Len -= 8u;
    }
    d = (uint8_t *)d64;
    s = (const uint8_t *)s64;
  } else {
    const uint64_t *s64 = (const uint64_t *)s;
    while (Len >= 8u) {
      uint64_t v = *s64++;
      d[0] = (uint8_t)(v);       d[1] = (uint8_t)(v >> 8);
      d[2] = (uint8_t)(v >> 16); d[3] = (uint8_t)(v >> 24);
      d[4] = (uint8_t)(v >> 32); d[5] = (uint8_t)(v >> 40);
      d[6] = (uint8_t)(v >> 48); d[7] = (uint8_t)(v >> 56);
      d += 8; Len -= 8u;
    }
    s = (const uint8_t *)s64;
  }
  while (Len-- > 0u) *d++ = *s++;
}

static uint32_t WpdmaRead(const MTK_WIFI6631_DEV *Dev, uint32_t BusOff) {
  if (!Dev || !Dev->Ops.ReadWpdma32 || BusOff < 0x4000u || BusOff >= 0x7000u) return 0u;
  return Dev->Ops.ReadWpdma32(Dev->Ops.Ctx, BusOff - 0x4000u);
}

static void WpdmaWrite(const MTK_WIFI6631_DEV *Dev, uint32_t BusOff, uint32_t Val) {
  if (!Dev || !Dev->Ops.WriteWpdma32 || BusOff < 0x4000u || BusOff >= 0x7000u) return;
  Dev->Ops.WriteWpdma32(Dev->Ops.Ctx, BusOff - 0x4000u, Val);
}

static void DelayUs(const MTK_WIFI6631_DEV *Dev, uint32_t Us) {
  if (Dev && Dev->Ops.DelayUs) Dev->Ops.DelayUs(Dev->Ops.Ctx, Us);
}

/* ==================== Firmware Trailer & Protocol Builders ==================== */

bool MtkWifi6631ParseFwTrailer(const uint8_t *FileData, size_t FileSize,
                                MTK_WIFI6631_FW_IMAGE_INFO *Info) {
  const uint8_t *common;
  size_t trailersTotal;
  size_t regionsStart;
  size_t cursor = 0;
  uint8_t i;
  size_t j;

  if (!FileData || !Info || FileSize <= MTK_WIFI6631_FW_COMMON_TRAILER_SIZE) return false;

  common = FileData + (FileSize - MTK_WIFI6631_FW_COMMON_TRAILER_SIZE);

  Info->ChipInfo          = common[0];
  Info->EcoCode           = common[1];
  Info->NumRegions        = common[2];
  Info->FormatVer         = common[3];
  Info->FormatFlag        = common[4];
  Info->TrailerCrc        = ReadLe32(common + 0x20u);
  Info->OverrideEntryAddr = 0u;
  Info->HasOverrideEntry  = false;
  Info->TotalPayloadBytes = 0u;
  Info->ReleaseInfoOffset = 0u;
  Info->ReleaseInfoBytes  = 0u;

  if (Info->NumRegions == 0u || Info->NumRegions > MTK_WIFI6631_FW_MAX_REGIONS) return false;
  if (Info->FormatVer != 2u) return false;

  for (j = 0; j < 10u; ++j) Info->RamVersion[j] = (char)common[0x07u + j];
  Info->RamVersion[10] = '\0';

  for (j = 0; j < 15u; ++j) Info->BuildDate[j] = (char)common[0x11u + j];
  Info->BuildDate[15] = '\0';

  trailersTotal = MTK_WIFI6631_FW_COMMON_TRAILER_SIZE +
                  (size_t)Info->NumRegions * MTK_WIFI6631_FW_REGION_TRAILER_SIZE;
  if (FileSize <= trailersTotal) return false;
  regionsStart = FileSize - trailersTotal;

  for (i = 0; i < Info->NumRegions; ++i) {
    const uint8_t *reg = FileData + regionsStart + (size_t)i * MTK_WIFI6631_FW_REGION_TRAILER_SIZE;
    MTK_WIFI6631_FW_REGION *dst = &Info->Regions[i];

    dst->DecompCrc     = ReadLe32(reg + 0x00u);
    dst->DecompLen     = ReadLe32(reg + 0x04u);
    dst->DecompBlkSize = ReadLe32(reg + 0x08u);
    dst->DestAddr      = ReadLe32(reg + 0x10u);
    dst->Length        = ReadLe32(reg + 0x14u);
    dst->FeatureSet    = reg[0x18u];
    dst->FileOffset    = (uint32_t)cursor;

    if (dst->Length > regionsStart || cursor > regionsStart - dst->Length) return false;
    cursor += dst->Length;

    if ((dst->FeatureSet & MTK_WIFI6631_FW_FEAT_OVERRIDE_ADDR) != 0u && !Info->HasOverrideEntry) {
      Info->HasOverrideEntry  = true;
      Info->OverrideEntryAddr = dst->DestAddr;
    }
  }

  Info->TotalPayloadBytes = (uint32_t)cursor;
  if (cursor < regionsStart && Info->FormatFlag != 0u) {
    Info->ReleaseInfoOffset = (uint32_t)cursor;
    Info->ReleaseInfoBytes  = (uint32_t)(regionsStart - cursor);
  }
  return true;
}

void MtkWifi6631GetDefaultRings(MTK_WIFI6631_WPDMA_RING_CFG *TxDataRing0,
                                 MTK_WIFI6631_WPDMA_RING_CFG *TxCmdRing,
                                 MTK_WIFI6631_WPDMA_RING_CFG *RxDataRing0,
                                 MTK_WIFI6631_WPDMA_RING_CFG *RxEvtRing1) {
  if (TxDataRing0) {
    TxDataRing0->BaseReg  = MTK_WIFI6631_WPDMA_TX_RING0_BASE;
    TxDataRing0->CntReg   = MTK_WIFI6631_WPDMA_TX_RING0_CNT;
    TxDataRing0->CidxReg  = MTK_WIFI6631_WPDMA_TX_RING0_CIDX;
    TxDataRing0->DidxReg  = MTK_WIFI6631_WPDMA_TX_RING0_DIDX;
    TxDataRing0->RingSize = 32u;
  }
  if (TxCmdRing) {
    TxCmdRing->BaseReg  = MTK_WIFI6631_WPDMA_TX_CMD_BASE;
    TxCmdRing->CntReg   = MTK_WIFI6631_WPDMA_TX_CMD_BASE + 0x04u;
    TxCmdRing->CidxReg  = MTK_WIFI6631_WPDMA_TX_CMD_BASE + 0x08u;
    TxCmdRing->DidxReg  = MTK_WIFI6631_WPDMA_TX_CMD_BASE + 0x0Cu;
    TxCmdRing->RingSize = 32u;
  }
  if (RxDataRing0) {
    RxDataRing0->BaseReg  = MTK_WIFI6631_WPDMA_RX_RING0_BASE;
    RxDataRing0->CntReg   = MTK_WIFI6631_WPDMA_RX_RING0_CNT;
    RxDataRing0->CidxReg  = MTK_WIFI6631_WPDMA_RX_RING0_CIDX;
    RxDataRing0->DidxReg  = MTK_WIFI6631_WPDMA_RX_RING0_DIDX;
    RxDataRing0->RingSize = 32u;
  }
  if (RxEvtRing1) {
    RxEvtRing1->BaseReg  = MTK_WIFI6631_WPDMA_RX_RING1_BASE;
    RxEvtRing1->CntReg   = MTK_WIFI6631_WPDMA_RX_RING1_BASE + 0x04u;
    RxEvtRing1->CidxReg  = MTK_WIFI6631_WPDMA_RX_RING1_BASE + 0x08u;
    RxEvtRing1->DidxReg  = MTK_WIFI6631_WPDMA_RX_RING1_BASE + 0x0Cu;
    RxEvtRing1->RingSize = 32u;
  }
}

/* Exact wlanGetConnacFwInfo (wlan_drv_gen4m_6789.ko 0x184e20..0x184e58) */
uint32_t MtkWifi6631ComputeDataMode(uint8_t FeatureSet, bool IsWa) {
  uint32_t mode = 0u;
  if ((FeatureSet & MTK_WIFI6631_FW_FEAT_ENCRYPT) != 0u) {
    mode = ((FeatureSet & 0x10u) != 0u) ? 0x49u : 0x09u;
    mode |= (uint32_t)(FeatureSet & 0x06u);
  }
  if (IsWa) mode |= 0x10u;
  mode |= 0x80000000u; /* DL_MODE_NEED_RSP */
  return mode;
}

/* Exact asicFillInitCmdTxd (wlan_drv_gen4m_6789.ko 0x17d038..0x17d178) */
uint32_t MtkWifi6631BuildInitCmd(uint8_t *OutBuf, uint32_t OutCap,
                                  uint8_t CmdId, uint8_t SeqNum,
                                  const uint8_t *Payload, uint32_t PayloadLen) {
  uint32_t total = MTK_WIFI6631_INIT_TXD_SIZE + PayloadLen;
  uint32_t aligned = (total + 3u) & ~3u;
  if (!OutBuf || aligned > OutCap || total > 0xFFFFu) return 0u;

  MemZero(OutBuf, aligned);
  WriteLe16(OutBuf + 0x00u, (uint16_t)total);
  if (CmdId != 0u) {
    WriteLe16(OutBuf + 0x02u, 0x8000u); /* MCU INIT CMD queue */
    OutBuf[0x07u] = 0x02u;              /* PKT_FT = CMD */
  } else {
    WriteLe16(OutBuf + 0x02u, 0xF800u); /* FWDL scatter data queue */
    OutBuf[0x07u] = 0x03u;              /* PKT_FT = FWDL */
  }
  OutBuf[0x05u] = 0xA0u;                /* TX_DESC_PACKET_TYPE_INIT_CMD */

  WriteLe16(OutBuf + 0x20u, (uint16_t)(total - 0x20u));
  OutBuf[0x24u] = CmdId;
  OutBuf[0x25u] = 0xA0u;                /* INIT_CMD_PACKET_TYPE_ID */
  OutBuf[0x27u] = SeqNum;

  if (Payload && PayloadLen > 0u) {
    MemCopy(OutBuf + MTK_WIFI6631_INIT_TXD_SIZE, Payload, PayloadLen);
  }
  return aligned;
}

/* Exact asicFillCmdTxd (wlan_drv_gen4m_6789.ko 0x17d198..0x17d2b4) */
uint32_t MtkWifi6631BuildWifiCmd(uint8_t *OutBuf, uint32_t OutCap,
                                  uint8_t CmdId, uint8_t ExtCmdId,
                                  uint8_t SetQuery, uint8_t SeqNum,
                                  const uint8_t *Payload, uint32_t PayloadLen) {
  uint32_t total = MTK_WIFI6631_INIT_TXD_SIZE + PayloadLen;
  uint32_t aligned = (total + 3u) & ~3u;
  if (!OutBuf || aligned > OutCap || total > 0xFFFFu) return 0u;

  MemZero(OutBuf, aligned);
  WriteLe16(OutBuf + 0x00u, (uint16_t)total);
  WriteLe16(OutBuf + 0x02u, 0x8000u);   /* MCU CMD queue */
  OutBuf[0x05u] = 0xA0u;
  OutBuf[0x07u] = 0x02u;                /* PKT_FT = CMD */

  WriteLe16(OutBuf + 0x20u, (uint16_t)(total - 0x20u));
  OutBuf[0x24u] = CmdId;
  OutBuf[0x25u] = 0xA0u;                /* CMD_PACKET_TYPE_ID */
  OutBuf[0x26u] = SetQuery;
  OutBuf[0x27u] = SeqNum;
  OutBuf[0x29u] = ExtCmdId;
  OutBuf[0x2Au] = 0x03u;                /* ucOption = 3 in asicFillCmdTxd */

  if (Payload && PayloadLen > 0u) {
    MemCopy(OutBuf + MTK_WIFI6631_INIT_TXD_SIZE, Payload, PayloadLen);
  }
  return aligned;
}

/* Exact wlanQueryNicCapability response parser (0x20e18..0x20f28, live RX1[5] verified) */
bool MtkWifi6631ParseNicCapabilityEvent(const uint8_t *RxBuf, uint32_t RxLen,
                                         MTK_WIFI6631_NIC_CAPS *Caps) {
  const uint8_t *ev;
  uint32_t dw0;
  uint32_t i;
  bool hasBuild = false;
  if (!RxBuf || !Caps || RxLen < MTK_WIFI6631_RXD_EVT_HDR_SIZE + 0x30u) return false;

  dw0 = ReadLe32(RxBuf);
  if (((dw0 >> 16) & 0xFFFFu) != 0xE000u) return false;

  ev = RxBuf + MTK_WIFI6631_RXD_EVT_HDR_SIZE;
  if (ev[0x04u] != MTK_WIFI6631_EVT_NIC_CAPABILITY) return false;

  MemZero(Caps, sizeof(*Caps));
  /* Stock wlanQueryNicCapability: ev+0x0C=HwVersion (0x6632), ev+0x0E=FwVersion (0x0002),
   * ev+0x10=DriverVer/Property, ev+0x12=SubVer/5GFlag, ev+0x14=MacAddr[6],
   * ev+0x20=FwBuildDate[16], ev+0x40=FwBranch[4] ("tk"). */
  Caps->HwVersion    = ReadLe16(ev + 0x0Cu);
  Caps->FwVersion    = ReadLe16(ev + 0x0Eu);
  Caps->Property     = ReadLe16(ev + 0x10u);
  Caps->FwSubVersion = ev[0x12u];
  for (i = 0; i < 6u; ++i) Caps->MacAddr[i] = ev[0x14u + i];
  for (i = 0; i < 16u; ++i) {
    uint8_t ch = ev[0x20u + i];
    if (ch >= 0x20u && ch < 0x7Fu) {
      Caps->FwBuild[i] = (char)ch;
      hasBuild = true;
    } else {
      Caps->FwBuild[i] = '\0';
    }
  }
  if (!hasBuild && RxLen >= MTK_WIFI6631_RXD_EVT_HDR_SIZE + 0x44u) {
    for (i = 0; i < 4u; ++i) {
      uint8_t ch = ev[0x40u + i];
      Caps->FwBuild[i] = (ch >= 0x20u && ch < 0x7Fu) ? (char)ch : '\0';
    }
  }
  Caps->FwBuild[16] = '\0';
  Caps->Valid = 1u;
  return true;
}

/* Parse CONNAC1 soc2_1x1 RXD + IEEE 802.11 Beacon (0x80) / Probe Response (0x50).
 * Live-verified against MT6789+MT6631 RX1[7..10] beacons and asicRxGetRcpiValueFromRxv:
 *   - 20-byte base RXD (0x00..0x13), dw0[15:0]=RxByteCount, dw0[27:24]=GrpVld (G4/G1/G2/G3)
 *   - Group 1 (16B), Group 2 (8B), Group 3 RXV (24B; RCPI0 = RXV[+0x0C] = dw3[7:0])
 *   - dw1[15:8] = Channel hint (e.g. 0x08, 0x0B)
 */
bool MtkWifi6631ParseRxBeacon(const uint8_t *RxBuf, uint32_t RxLen,
                               MTK_WIFI6631_SCAN_BSS *OutBss) {
  uint32_t dw0, pkt_len, grp_vld, mac_off;
  const uint8_t *mac;
  uint32_t mac_len, ie_pos;
  int8_t rssi = -100;
  uint8_t ch_hint = 0u;

  if (!RxBuf || !OutBss || RxLen < 64u) return false;

  dw0 = ReadLe32(RxBuf);
  /* Reject pure FW events (dw0[31:16] == 0xE000 with zero RXD groups) */
  if (((dw0 >> 16) & 0xFFFFu) == 0xE000u) return false;

  pkt_len = dw0 & 0xFFFFu;
  if (pkt_len >= 64u && pkt_len < RxLen) {
    RxLen = pkt_len;
  }

  /* Base CONNAC1 RXD is 20 bytes (MTK_WIFI6631_RXD_EVT_HDR_SIZE); add enabled Group4/1/2/3 */
  grp_vld = (dw0 >> 24) & 0x0Fu;
  mac_off = MTK_WIFI6631_RXD_EVT_HDR_SIZE;
  if (grp_vld & 0x01u) mac_off += 16u; /* Group 4 */
  if (grp_vld & 0x02u) mac_off += 16u; /* Group 1 */
  if (grp_vld & 0x04u) mac_off += 8u;  /* Group 2 */
  if (grp_vld & 0x08u) {
    /* Group 3 (RXV, 24 bytes): asicRxGetRcpiValueFromRxv reads RXV+0x0C [7:0] -> RSSI = RCPI/2 - 110 */
    if (mac_off + 24u <= RxLen) {
      uint8_t rcpi = RxBuf[mac_off + 12u];
      if (rcpi > 0u && rcpi <= 220u) {
        rssi = (int8_t)((int32_t)(rcpi / 2u) - 110);
      }
    }
    mac_off += 24u;
  }
  /* Channel hint in RXD dw1 bits [15:8] (live-verified: 0x3C180806 -> ch 8, 0x3C180B06 -> ch 11) */
  ch_hint = (uint8_t)((ReadLe32(RxBuf + 4u) >> 8) & 0xFFu);

  if (mac_off + 38u > RxLen) return false;
  mac = RxBuf + mac_off;
  mac_len = RxLen - mac_off;

  /* Check 802.11 Frame Control: Type=Mgmt(0), Subtype=Beacon(8 -> 0x80) or ProbeRsp(5 -> 0x50) */
  if ((mac[0] & 0xFCu) != 0x80u && (mac[0] & 0xFCu) != 0x50u) return false;

  MemZero(OutBss, sizeof(*OutBss));
  MemCopy(OutBss->Bssid, mac + 16u, 6u);
  OutBss->Channel    = ch_hint;
  OutBss->RssiDbm    = rssi;
  OutBss->Privacy    = (uint8_t)((ReadLe16(mac + 34u) & 0x0010u) ? 1u : 0u);
  OutBss->IsProbeRsp = (uint8_t)(((mac[0] & 0xFCu) == 0x50u) ? 1u : 0u);

  /* Walk tagged IEs starting at 24 (MAC hdr) + 12 (fixed params) = 36.
   * Track exact end of the last complete valid IE fitting within MTK_WIFI6631_MAX_BEACON_BODY
   * so Windows wificx.sys Dot11ValidateBeaconFrame never sees mid-IE truncation or trailing FCS. */
  {
    uint32_t valid_body_end = 12u;
    bool got_ds_ch = false;
    ie_pos = 36u;
    while (ie_pos + 2u <= mac_len) {
      uint8_t tag = mac[ie_pos];
      uint8_t len = mac[ie_pos + 1u];
      const uint8_t *val = mac + ie_pos + 2u;
      if (ie_pos + 2u + (uint32_t)len > mac_len) break;

      if (tag == 0u) { /* SSID (always first IE; ignore trailing zero padding) */
        if (ie_pos == 36u || (OutBss->SsidLen == 0u && len > 0u)) {
          uint8_t copy_len = (len <= 32u) ? len : 32u;
          OutBss->SsidLen = copy_len;
          if (copy_len > 0u) MemCopy(OutBss->Ssid, val, copy_len);
          OutBss->Ssid[copy_len] = '\0';
        } else if (len == 0u) {
          break; /* Trailing zero padding / FCS */
        }
      } else if (tag == 3u && len >= 1u) { /* DS Parameter Set (Channel) */
        OutBss->Channel = val[0];
        got_ds_ch = true;
      } else if (tag == 61u && len >= 1u && !got_ds_ch && val[0] > 0u) { /* HT Operation primary ch (5 GHz) */
        OutBss->Channel = val[0];
      } else if (tag == 48u) { /* RSN (WPA2/WPA3) */
        OutBss->HasRsn = 1u;
      } else if (tag == 221u && len >= 4u &&
                 val[0] == 0x00u && val[1] == 0x50u && val[2] == 0xF2u && val[3] == 0x01u) {
        OutBss->HasWpa = 1u;
      }
      ie_pos += 2u + (uint32_t)len;
      if (ie_pos - 24u <= MTK_WIFI6631_MAX_BEACON_BODY) {
        valid_body_end = ie_pos - 24u;
      }
    }
    if (mac_len >= 36u && valid_body_end <= MTK_WIFI6631_MAX_BEACON_BODY) {
      OutBss->BodyLen = (uint16_t)valid_body_end;
      MemCopy(OutBss->Body, mac + 24u, valid_body_end);
    }
  }
  return true;
}

/* ==================== Hardware LPCTL & WPDMA Operations ==================== */

bool MtkWifi6631ClaimDriverOwn(MTK_WIFI6631_DEV *Dev, uint32_t TimeoutMs) {
  uint32_t elapsed = 0u;
  if (!Dev) return false;
  if (!Dev->Ops.ReadBus32 || !Dev->Ops.WriteBus32) {
    /* Already claimed prior to OS handoff */
    Dev->DriverOwned = 1u;
    return true;
  }

  /* asicLowPowerOwnClear: write BIT1 (CLR_OWN) to 0x18007000, poll BIT0 == 0 */
  Dev->Ops.WriteBus32(Dev->Ops.Ctx, MTK_WIFI6631_LPCTL_WHLPCR, 0x00000002u);
  while (elapsed <= TimeoutMs) {
    uint32_t v = Dev->Ops.ReadBus32(Dev->Ops.Ctx, MTK_WIFI6631_LPCTL_WHLPCR);
    if ((v & 0x00000001u) == 0u) {
      Dev->DriverOwned = 1u;
      /* asicCapInit: HIF_TOP_MISC (0x7008) = 1; wlanAdapterStart: clear MDDP bit 23 (0x80D0) */
      Dev->Ops.WriteBus32(Dev->Ops.Ctx, MTK_WIFI6631_HIF_TOP_MISC, 0x00000001u);
      {
        uint32_t mddp = Dev->Ops.ReadBus32(Dev->Ops.Ctx, MTK_WIFI6631_MDDP_CFG);
        Dev->Ops.WriteBus32(Dev->Ops.Ctx, MTK_WIFI6631_MDDP_CFG, mddp & ~(1u << 23));
      }
      return true;
    }
    DelayUs(Dev, 1000u);
    elapsed++;
  }
  Dev->LastErrorStage = 1u;
  return false;
}

static bool WaitWpdmaIdle(const MTK_WIFI6631_DEV *Dev) {
  uint32_t i;
  for (i = 0; i < 100u; ++i) {
    uint32_t g = WpdmaRead(Dev, MTK_WIFI6631_WPDMA_GLO_CFG);
    if ((g & (MTK_WIFI6631_WPDMA_GLO_TX_BUSY | MTK_WIFI6631_WPDMA_GLO_RX_BUSY)) == 0u) return true;
    DelayUs(Dev, 1000u);
  }
  return false;
}

static void InitTxRingHw(MTK_WIFI6631_DEV *Dev, MTK_WIFI6631_DMA_RING *Ring,
                         uint32_t BaseReg, uint32_t SwExtIdx) {
  uint32_t i;
  if (!Ring->DescVa || Ring->Count == 0u) return;

  MemZero(Ring->DescVa, sizeof(MTK_WIFI6631_WPDMA_DESC) * Ring->Count);
  for (i = 0; i < Ring->Count; ++i) {
    Ring->DescVa[i].Ctrl0 = 0x80000000u; /* Mark initially DDONE (owned by host) */
  }
  if (Dev->Ops.CacheFlush) {
    Dev->Ops.CacheFlush(Dev->Ops.Ctx, Ring->DescVa, sizeof(MTK_WIFI6631_WPDMA_DESC) * Ring->Count);
  }

  Ring->Cidx = 0u;
  Ring->Didx = 0u;
  WpdmaWrite(Dev, BaseReg + 0x00u, (uint32_t)(Ring->DescPa & 0xFFFFFFFFULL));
  WpdmaWrite(Dev, BaseReg + 0x08u, 0u);
  WpdmaWrite(Dev, BaseReg + 0x04u, Ring->Count);
  WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_TX_EXT_BASE + SwExtIdx * 4u,
             (uint32_t)((Ring->DescPa >> 32) & 0xFu));
}

static void InitRxRingHw(MTK_WIFI6631_DEV *Dev, MTK_WIFI6631_DMA_RING *Ring,
                         uint32_t BaseReg, uint32_t RxIdx) {
  uint32_t i;
  if (!Ring->DescVa || !Ring->BufVa || Ring->Count == 0u) return;

  MemZero(Ring->DescVa, sizeof(MTK_WIFI6631_WPDMA_DESC) * Ring->Count);
  for (i = 0; i < Ring->Count; ++i) {
    uint64_t bpa = Ring->BufPa + (uint64_t)i * (uint64_t)Ring->BufStride;
    Ring->DescVa[i].Sdp0  = (uint32_t)(bpa & 0xFFFFFFFFULL);
    Ring->DescVa[i].Ctrl0 = ((Ring->BufStride & 0x3FFFu) << 16); /* DDONE=0 -> owned by HW */
    Ring->DescVa[i].Sdp1  = (uint32_t)((bpa >> 32) & 0xFu);
    Ring->DescVa[i].Ctrl1 = 0u;
  }
  if (Dev->Ops.CacheFlush) {
    Dev->Ops.CacheFlush(Dev->Ops.Ctx, Ring->DescVa, sizeof(MTK_WIFI6631_WPDMA_DESC) * Ring->Count);
    Dev->Ops.CacheFlush(Dev->Ops.Ctx, Ring->BufVa, (size_t)Ring->Count * Ring->BufStride);
  }

  Ring->Cidx = Ring->Count - 1u;
  Ring->Didx = 0u;
  WpdmaWrite(Dev, BaseReg + 0x00u, (uint32_t)(Ring->DescPa & 0xFFFFFFFFULL));
  WpdmaWrite(Dev, BaseReg + 0x08u, Ring->Cidx);
  WpdmaWrite(Dev, BaseReg + 0x04u, Ring->Count);
  WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_RX_EXT_BASE + RxIdx * 4u,
             (uint32_t)((Ring->DescPa >> 32) & 0xFu));
}

/* Exact asicPcieDmaShdlInit (0x17dbd0..0x17df48) with DMASHDL_BASE = 0x6000 */
static void InitDmaShdl(MTK_WIFI6631_DEV *Dev) {
  uint32_t v;
  uint32_t off;
  v = WpdmaRead(Dev, MTK_WIFI6631_DMASHDL_BASE + 0x1Cu);
  v = (v & 0xF000F000u) | 0x00180001u;
  WpdmaWrite(Dev, MTK_WIFI6631_DMASHDL_BASE + 0x1Cu, v);
  WpdmaWrite(Dev, MTK_WIFI6631_DMASHDL_BASE + 0x10u, 0xFFFC0000u);
  WpdmaWrite(Dev, MTK_WIFI6631_DMASHDL_BASE + 0x20u, 0x0FFF0003u);
  WpdmaWrite(Dev, MTK_WIFI6631_DMASHDL_BASE + 0x24u, 0x0FFF0003u);
  WpdmaWrite(Dev, MTK_WIFI6631_DMASHDL_BASE + 0x28u, 0u);
  WpdmaWrite(Dev, MTK_WIFI6631_DMASHDL_BASE + 0xD0u, 0x11110000u);
  for (off = 0x2Cu; off <= 0x58u; off += 4u) {
    WpdmaWrite(Dev, MTK_WIFI6631_DMASHDL_BASE + off, 0u);
  }
}

bool MtkWifi6631InitWpdma(MTK_WIFI6631_DEV *Dev) {
  uint32_t glo, ext0, axir;
  if (!Dev || !Dev->Ops.ReadWpdma32 || !Dev->Ops.WriteWpdma32) return false;
  if (!Dev->TxFwdlRing.DescVa || !Dev->TxCmdRing.DescVa || !Dev->RxEvtRing.DescVa) return false;

  /* 1. Disable WPDMA, mask interrupts, wait idle, reset ring pointers & PDMA logic (asicPdmaConfig(0)) */
  WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_INT_MSK, 0u);
  glo = WpdmaRead(Dev, MTK_WIFI6631_WPDMA_GLO_CFG);
  WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_GLO_CFG, glo & ~(MTK_WIFI6631_WPDMA_GLO_TX_EN | MTK_WIFI6631_WPDMA_GLO_RX_EN));
  if (!WaitWpdmaIdle(Dev)) {
    /* Force PDMA logic reset via WPDMA_RST_CTRL (0x4100: 0x20 -> 0x30 per asicPdmaConfig) */
    WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_RST_CTRL, 0x20u);
    DelayUs(Dev, 200u);
    WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_RST_CTRL, 0x30u);
    DelayUs(Dev, 200u);
    if (!WaitWpdmaIdle(Dev)) {
      Dev->LastErrorStage = 2u;
      return false;
    }
  } else {
    /* Clean PDMA logic pulse per asicPdmaConfig(0) so repeated sessions start cleanly */
    WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_RST_CTRL, 0x20u);
    DelayUs(Dev, 100u);
    WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_RST_CTRL, 0x30u);
    DelayUs(Dev, 100u);
  }

  /* Clear sleep protect (bit 0 = 0, asicPdmaConfig) AND PDMA_AXI_RREADY_FORCE_HIGH
   * (bit 1 = 0: wmt_drv.ko mtk_wcn_consys_hw_rst only asserts bit 1 during reset and
   * clears it to 0 before normal DMA; leaving bit 1 = 1 stalls AXI burst reads!). */
  axir = WpdmaRead(Dev, MTK_WIFI6631_WPDMA_AXI_RREADY);
  WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_AXI_RREADY, axir & ~(1u | MTK_WIFI6631_CONSYS_PDMA_AXI_BIT));

  WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_RST_PTR, 0xFFFFFFFFu);

  /* Clear any stale WPDMA interrupt status */
  WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_INT_STA, 0xFFFFFFFFu);

  /* 2. Program TX0 (DATA0 0x4300), TX3 (FWDL 0x4330, sw 4), TX15 (CMD 0x43F0, sw 3), RX0 (0x4400), RX1 (0x4410) */
  if (Dev->TxDataRing.DescVa && Dev->TxDataRing.Count > 0u) {
    InitTxRingHw(Dev, &Dev->TxDataRing, MTK_WIFI6631_WPDMA_TX_RING0_BASE, 0u);
  }
  InitTxRingHw(Dev, &Dev->TxFwdlRing, MTK_WIFI6631_WPDMA_TX_FWDL_BASE, 4u);
  WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_TX_EXT_BASE + 3u * 4u,
             (uint32_t)((Dev->TxFwdlRing.DescPa >> 32) & 0xFu));

  InitTxRingHw(Dev, &Dev->TxCmdRing, MTK_WIFI6631_WPDMA_TX_CMD_BASE, 3u);
  WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_TX_EXT_BASE + 15u * 4u,
             (uint32_t)((Dev->TxCmdRing.DescPa >> 32) & 0xFu));

  if (Dev->RxDataRing.DescVa && Dev->RxDataRing.Count > 0u) {
    InitRxRingHw(Dev, &Dev->RxDataRing, MTK_WIFI6631_WPDMA_RX_RING0_BASE, 0u);
  }
  InitRxRingHw(Dev, &Dev->RxEvtRing, MTK_WIFI6631_WPDMA_RX_RING1_BASE, 1u);

  /* 3. DMASHDL init (asicPcieDmaShdlInit) */
  InitDmaShdl(Dev);

  /* 4. Enable WPDMA per asicPdmaConfig (0x17e210..0x17e328) */
  glo = WpdmaRead(Dev, MTK_WIFI6631_WPDMA_GLO_CFG);
  glo = (glo & ~0x04000400u) | MTK_WIFI6631_WPDMA_GLO_ENABLE;
  WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_GLO_CFG, glo);
  WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_DELAY_INT_CFG, 0u);
  WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_PAUSE_RX_TH, 0x3Cu);
  ext0 = WpdmaRead(Dev, MTK_WIFI6631_WPDMA_GLO_CFG_EXT0);
  WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_GLO_CFG_EXT0, ext0 | 0x10u);
  WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_TX_PREFETCH, 0x00020002u);
  WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_RX_PREFETCH, 0x00020002u);
  /* asicSetDummyReg (0x17eac4): 0x40A8 = 0x13 */
  WpdmaWrite(Dev, 0x000040A8u, 0x13u);
  MtkWifi6631ResetTxSlots(Dev);
  return true;
}

bool MtkWifi6631SetFwdlMode(MTK_WIFI6631_DEV *Dev, bool Enable) {
  uint32_t glo;
  if (!Dev) return false;
  glo = WpdmaRead(Dev, MTK_WIFI6631_WPDMA_GLO_CFG);
  if (Enable) glo |= MTK_WIFI6631_WPDMA_GLO_FWDL_EN;
  else        glo &= ~MTK_WIFI6631_WPDMA_GLO_FWDL_EN;
  WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_GLO_CFG, glo);
  return true;
}

bool MtkWifi6631TxRingSend(MTK_WIFI6631_DEV *Dev, MTK_WIFI6631_TX_RING_ID RingId,
                            const uint8_t *Packet, uint32_t Len,
                            uint32_t TimeoutMs) {
  MTK_WIFI6631_DMA_RING *ring;
  uint32_t cidx_reg, idx, next_idx;
  uint8_t *buf;
  uint64_t bpa;
  uint32_t waited = 0u;

  if (!Dev || !Packet || Len == 0u) return false;
  if (RingId == MTK_WIFI6631_TX_RING_DATA0) {
    ring = &Dev->TxDataRing;
    cidx_reg = MTK_WIFI6631_WPDMA_TX_RING0_CIDX;
  } else if (RingId == MTK_WIFI6631_TX_RING_FWDL) {
    ring = &Dev->TxFwdlRing;
    cidx_reg = MTK_WIFI6631_WPDMA_TX_FWDL_BASE + 0x08u;
  } else {
    ring = &Dev->TxCmdRing;
    cidx_reg = MTK_WIFI6631_WPDMA_TX_CMD_BASE + 0x08u;
  }
  if (!ring->DescVa || !ring->BufVa || Len > ring->BufStride || ring->Count == 0u) return false;

  idx = ring->Cidx;
  /* Ensure slot is host-owned (DDONE=1) before reusing descriptor */
  {
    uint32_t pre;
    for (pre = 0u; pre < 50u; ++pre) {
      if (Dev->Ops.CacheInv) {
        Dev->Ops.CacheInv(Dev->Ops.Ctx, &ring->DescVa[idx], sizeof(MTK_WIFI6631_WPDMA_DESC));
      }
      if ((ring->DescVa[idx].Ctrl0 & 0x80000000u) != 0u) break;
      DelayUs(Dev, 100u);
    }
  }
  buf = ring->BufVa + (size_t)idx * ring->BufStride;
  bpa = ring->BufPa + (uint64_t)idx * (uint64_t)ring->BufStride;
  MemCopy(buf, Packet, Len);
  if (Dev->Ops.CacheFlush) Dev->Ops.CacheFlush(Dev->Ops.Ctx, buf, Len);

  /* halWpdmaWriteCmd / kalDevPortWrite descriptor layout */
  ring->DescVa[idx].Sdp0  = (uint32_t)(bpa & 0xFFFFFFFFULL);
  ring->DescVa[idx].Ctrl0 = 0x40000000u | ((Len & 0x3FFFu) << 16); /* LS0=1, DDONE=0 */
  ring->DescVa[idx].Sdp1  = 0u;
  ring->DescVa[idx].Ctrl1 = (uint32_t)((bpa >> 32) & 0xFu);
  if (Dev->Ops.CacheFlush) {
    Dev->Ops.CacheFlush(Dev->Ops.Ctx, &ring->DescVa[idx], sizeof(MTK_WIFI6631_WPDMA_DESC));
  }

  next_idx = (idx + 1u) % ring->Count;
  ring->Cidx = next_idx;
  WpdmaWrite(Dev, cidx_reg, next_idx);
  if (RingId != MTK_WIFI6631_TX_RING_DATA0) Dev->TxCmdCount++;

  /* Wait for WPDMA TX_WB_DDONE bit 31 */
  while (waited <= TimeoutMs * 10u) {
    if (Dev->Ops.CacheInv) {
      Dev->Ops.CacheInv(Dev->Ops.Ctx, &ring->DescVa[idx], sizeof(MTK_WIFI6631_WPDMA_DESC));
    }
    if ((ring->DescVa[idx].Ctrl0 & 0x80000000u) != 0u) {
      return true;
    }
    if (RingId == MTK_WIFI6631_TX_RING_CMD && waited >= 50u && (waited % 50u) == 0u) {
      uint32_t tmpLen = 0u;
      (void)MtkWifi6631RxRingPoll(Dev, true, Dev->ScratchRx, MTK_WIFI6631_RX_BUF_SIZE, &tmpLen);
    }
    DelayUs(Dev, 100u);
    waited++;
  }
  Dev->LastErrorStage = 3u;
  return false;
}

/* Returns: 1 if packet dequeued, 0 if ring empty, -1 on error */
static int RxRingPollInternal(MTK_WIFI6631_DEV *Dev, bool UseEvtRing,
                              uint8_t *OutBuf, uint32_t OutCap,
                              uint32_t *OutLen, bool DeferCidx) {
  MTK_WIFI6631_DMA_RING *ring;
  uint32_t cidx_reg, next_idx, ctrl0, rx_len;
  uint8_t *buf;
  uint64_t bpa;

  if (!Dev || !OutBuf || !OutLen) return -1;
  ring = UseEvtRing ? &Dev->RxEvtRing : &Dev->RxDataRing;
  cidx_reg = UseEvtRing ? (MTK_WIFI6631_WPDMA_RX_RING1_BASE + 0x08u) : MTK_WIFI6631_WPDMA_RX_RING0_CIDX;
  if (!ring->DescVa || !ring->BufVa || ring->Count == 0u) return -1;

  next_idx = (ring->Cidx + 1u) % ring->Count;
  if (Dev->Ops.CacheInv) {
    Dev->Ops.CacheInv(Dev->Ops.Ctx, &ring->DescVa[next_idx], sizeof(MTK_WIFI6631_WPDMA_DESC));
  }
  ctrl0 = ring->DescVa[next_idx].Ctrl0;
  if ((ctrl0 & 0x80000000u) == 0u) {
    return 0; /* Empty */
  }

  rx_len = (ctrl0 >> 16) & 0x3FFFu;
  buf = ring->BufVa + (size_t)next_idx * ring->BufStride;
  if (Dev->Ops.CacheInv) {
    Dev->Ops.CacheInv(Dev->Ops.Ctx, buf, (rx_len < ring->BufStride) ? rx_len : ring->BufStride);
  }
  if (rx_len > OutCap) rx_len = OutCap;
  if (rx_len > ring->BufStride) rx_len = ring->BufStride;
  MemCopy(OutBuf, buf, rx_len);
  *OutLen = rx_len;

  /* Replenish descriptor back to HW */
  bpa = ring->BufPa + (uint64_t)next_idx * (uint64_t)ring->BufStride;
  ring->DescVa[next_idx].Sdp0  = (uint32_t)(bpa & 0xFFFFFFFFULL);
  ring->DescVa[next_idx].Ctrl0 = ((ring->BufStride & 0x3FFFu) << 16);
  ring->DescVa[next_idx].Sdp1  = (uint32_t)((bpa >> 32) & 0xFu);
  ring->DescVa[next_idx].Ctrl1 = 0u;
  if (Dev->Ops.CacheFlush) {
    Dev->Ops.CacheFlush(Dev->Ops.Ctx, &ring->DescVa[next_idx], sizeof(MTK_WIFI6631_WPDMA_DESC));
  }

  ring->Cidx = next_idx;
  if (!DeferCidx) {
    WpdmaWrite(Dev, cidx_reg, next_idx);
  }
  if (UseEvtRing) Dev->RxEvtCount++;
  else            Dev->RxDataCount++;
  return 1;
}

int MtkWifi6631RxRingPoll(MTK_WIFI6631_DEV *Dev, bool UseEvtRing,
                           uint8_t *OutBuf, uint32_t OutCap,
                           uint32_t *OutLen) {
  return RxRingPollInternal(Dev, UseEvtRing, OutBuf, OutCap, OutLen, false);
}

static bool WaitInitCmdResult(MTK_WIFI6631_DEV *Dev, uint8_t ExpectSeq, uint32_t TimeoutMs) {
  uint8_t rx[256];
  uint32_t rxLen = 0u, elapsed = 0u;
  while (elapsed <= TimeoutMs * 10u) {
    int r = MtkWifi6631RxRingPoll(Dev, true, rx, sizeof(rx), &rxLen);
    if (r > 0 && rxLen >= MTK_WIFI6631_RXD_EVT_HDR_SIZE + 12u) {
      const uint8_t *ev = rx + MTK_WIFI6631_RXD_EVT_HDR_SIZE;
      if (ev[0x04u] == MTK_WIFI6631_INIT_EVT_CMD_RESULT && ev[0x05u] == ExpectSeq) {
        return ev[0x08u] == 0u; /* STATUS_SUCCESS */
      }
    }
    DelayUs(Dev, 100u);
    elapsed++;
  }
  return false;
}

/* ==================== CONNAC v2 5-Region Firmware Download ==================== */

bool MtkWifi6631DownloadFw(MTK_WIFI6631_DEV *Dev,
                            const uint8_t *FwData, size_t FwSize,
                            MTK_WIFI6631_FW_IMAGE_INFO *OutInfo) {
  MTK_WIFI6631_FW_IMAGE_INFO info;
  uint8_t *pkt;
  uint8_t i;

  if (!Dev || !FwData || !MtkWifi6631ParseFwTrailer(FwData, FwSize, &info)) {
    if (Dev) Dev->LastErrorStage = 10u;
    return false;
  }
  pkt = Dev->ScratchTx;
  if (OutInfo) MemCopy(OutInfo, &info, sizeof(info));

  MtkWifi6631SetFwdlMode(Dev, true);

  for (i = 0; i < info.NumRegions; ++i) {
    const MTK_WIFI6631_FW_REGION *reg = &info.Regions[i];
    const uint8_t *src = FwData + reg->FileOffset;

    if ((reg->FeatureSet & MTK_WIFI6631_FW_FEAT_EMI_DL) != 0u) {
      /* Regions 3 & 4 (0xF02F0000, 0xF0386000): wlanDownloadEMISection direct copy to EMI */
      uint32_t emi_off = reg->DestAddr & 0x00FFFFFFu;
      if (!Dev->Ops.WriteEmi || !Dev->Ops.WriteEmi(Dev->Ops.Ctx, emi_off, src, reg->Length)) {
        Dev->LastErrorStage = 20u + i;
        MtkWifi6631SetFwdlMode(Dev, false);
        return false;
      }
    } else {
      /* Regions 0..2: INIT_CMD_ID_DOWNLOAD_CONFIG + 2048B scatter chunks over TX Ring 3 */
      uint8_t cfg[12];
      uint32_t pktLen, off = 0u;
      uint8_t seq = ++Dev->CmdSeq;
      uint32_t dataMode = MtkWifi6631ComputeDataMode(reg->FeatureSet, false);

      WriteLe32(cfg + 0u, reg->DestAddr);
      WriteLe32(cfg + 4u, reg->Length);
      WriteLe32(cfg + 8u, dataMode);
      pktLen = MtkWifi6631BuildInitCmd(pkt, MTK_WIFI6631_TX_BUF_SIZE, MTK_WIFI6631_INIT_CMD_DL_CONFIG,
                                        seq, cfg, sizeof(cfg));
      if (pktLen == 0u || !MtkWifi6631TxRingSend(Dev, MTK_WIFI6631_TX_RING_FWDL, pkt, pktLen, 500u) ||
          !WaitInitCmdResult(Dev, seq, 1000u)) {
        Dev->LastErrorStage = 30u + i;
        MtkWifi6631SetFwdlMode(Dev, false);
        return false;
      }

      while (off < reg->Length) {
        uint32_t chunk = reg->Length - off;
        if (chunk > MTK_WIFI6631_FW_CHUNK_SIZE) chunk = MTK_WIFI6631_FW_CHUNK_SIZE;
        pktLen = MtkWifi6631BuildInitCmd(pkt, MTK_WIFI6631_TX_BUF_SIZE, MTK_WIFI6631_INIT_CMD_SCATTER_DATA,
                                          ++Dev->CmdSeq, src + off, chunk);
        if (pktLen == 0u || !MtkWifi6631TxRingSend(Dev, MTK_WIFI6631_TX_RING_FWDL, pkt, pktLen, 500u)) {
          Dev->LastErrorStage = 40u + i;
          MtkWifi6631SetFwdlMode(Dev, false);
          return false;
        }
        off += chunk;
      }
    }
  }

  /* INIT_CMD_ID_WIFI_START (0x02): 8-byte payload { u4Override, u4Address } */
  {
    uint8_t start[8];
    uint32_t pktLen;
    uint8_t seq = ++Dev->CmdSeq;
    WriteLe32(start + 0u, info.HasOverrideEntry ? 1u : 0u);
    WriteLe32(start + 4u, info.OverrideEntryAddr);
    pktLen = MtkWifi6631BuildInitCmd(pkt, MTK_WIFI6631_TX_BUF_SIZE, MTK_WIFI6631_INIT_CMD_WIFI_START,
                                      seq, start, sizeof(start));
    if (pktLen == 0u || !MtkWifi6631TxRingSend(Dev, MTK_WIFI6631_TX_RING_FWDL, pkt, pktLen, 500u) ||
        !WaitInitCmdResult(Dev, seq, 2000u)) {
      Dev->LastErrorStage = 50u;
      MtkWifi6631SetFwdlMode(Dev, false);
      return false;
    }
  }

  MtkWifi6631SetFwdlMode(Dev, false);

  /* Poll WF_MCU_CFG sw_sync0 (0x180C1140) until (val & 0x6) == 0x6 (if ReadBus32 available) */
  if (Dev->Ops.ReadBus32) {
    uint32_t ms;
    for (ms = 0; ms < 2000u; ++ms) {
      uint32_t sync = Dev->Ops.ReadBus32(Dev->Ops.Ctx, MTK_WIFI6631_SW_SYNC0);
      Dev->LastSwSync0 = sync;
      if ((sync & 0x06u) == 0x06u) {
        Dev->FwReady = 1u;
        return true;
      }
      DelayUs(Dev, 1000u);
    }
    Dev->LastErrorStage = 60u;
    return false;
  }

  /* In disjoint Windows mode without 0x180C1000, wait 50 ms then confirm via GET_NIC_CAPABILITY */
  DelayUs(Dev, 50000u);
  Dev->FwReady = 1u;
  return true;
}

/* ==================== Post-FWDL NIC Capability & Live Scan ==================== */

bool MtkWifi6631QueryNicCapability(MTK_WIFI6631_DEV *Dev,
                                    MTK_WIFI6631_NIC_CAPS *OutCaps,
                                    uint32_t TimeoutMs) {
  uint8_t cmd[MTK_WIFI6631_INIT_TXD_SIZE + 0x74u];
  uint8_t zeroPayload[0x74u];
  uint8_t rx[512];
  uint32_t pktLen, rxLen = 0u, elapsed = 0u;

  if (!Dev || !OutCaps) return false;
  MemZero(zeroPayload, sizeof(zeroPayload));
  pktLen = MtkWifi6631BuildWifiCmd(cmd, sizeof(cmd), MTK_WIFI6631_CMD_GET_NIC_CAPABILITY,
                                    0u, 0u, ++Dev->CmdSeq, zeroPayload, sizeof(zeroPayload));
  if (pktLen == 0u || !MtkWifi6631TxRingSend(Dev, MTK_WIFI6631_TX_RING_CMD, cmd, pktLen, 500u)) {
    Dev->LastErrorStage = 70u;
    return false;
  }

  while (elapsed <= TimeoutMs * 2u) {
    int r = MtkWifi6631RxRingPoll(Dev, true, rx, sizeof(rx), &rxLen);
    if (r > 0 && MtkWifi6631ParseNicCapabilityEvent(rx, rxLen, OutCaps)) {
      return true;
    }
    DelayUs(Dev, 500u);
    elapsed++;
  }
  Dev->LastErrorStage = 71u;
  return false;
}

static bool BssidEqual(const uint8_t a[6], const uint8_t b[6]) {
  uint32_t i;
  for (i = 0; i < 6u; ++i) if (a[i] != b[i]) return false;
  return true;
}

static void RecordScanBss(MTK_WIFI6631_SCAN_BSS *OutList, uint32_t MaxBss,
                          uint32_t *Count, const MTK_WIFI6631_SCAN_BSS *Bss) {
  uint32_t i;
  for (i = 0; i < *Count; ++i) {
    if (BssidEqual(OutList[i].Bssid, Bss->Bssid)) {
      if (Bss->SsidLen > 0u && OutList[i].SsidLen == 0u) MemCopy(&OutList[i], Bss, sizeof(*Bss));
      else if (Bss->RssiDbm > OutList[i].RssiDbm) OutList[i].RssiDbm = Bss->RssiDbm;
      return;
    }
  }
  if (*Count < MaxBss) {
    MemCopy(&OutList[(*Count)++], Bss, sizeof(*Bss));
  }
}

bool MtkWifi6631ScanNetworks(MTK_WIFI6631_DEV *Dev, bool ActiveScan,
                              MTK_WIFI6631_SCAN_BSS *OutList, uint32_t MaxBss,
                              uint32_t *OutCount, uint32_t TimeoutMs) {
  /* Exact scnSendScanReqV2 (wlan_drv_gen4m_6789.ko 0x149768..0x14985c):
   *   - arChannelList[32]    at +0xA0..+0xDF, count ucChannelListNum    at +0x9F (max 32!)
   *   - arChannelListExt[32] at +0x33E..+0x37D, count ucChannelListExtNum at +0x33A (idx >= 32!)
   * Order all non-DFS 2.4 GHz (1..13) + 5 GHz UNII-1 (36..48) + UNII-3 (149..165, incl. iPhone
   * 5 GHz hotspot ch 149) FIRST in slots 0..21, followed by DFS UNII-2 (52..64) & UNII-2e (100..144). */
  static const uint8_t kChList[][2] = {
    { 1u,  1u }, { 1u,  2u }, { 1u,  3u }, { 1u,  4u }, { 1u,  5u },
    { 1u,  6u }, { 1u,  7u }, { 1u,  8u }, { 1u,  9u }, { 1u, 10u },
    { 1u, 11u }, { 1u, 12u }, { 1u, 13u },
    { 2u, 36u }, { 2u, 40u }, { 2u, 44u }, { 2u, 48u },
    { 2u, 149u }, { 2u, 153u }, { 2u, 157u }, { 2u, 161u }, { 2u, 165u },
    { 2u, 52u }, { 2u, 56u }, { 2u, 60u }, { 2u, 64u },
    { 2u, 100u }, { 2u, 104u }, { 2u, 108u }, { 2u, 112u },
    { 2u, 116u }, { 2u, 120u }, { 2u, 124u }, { 2u, 128u },
    { 2u, 132u }, { 2u, 136u }, { 2u, 140u }, { 2u, 144u }
  };
  uint8_t *scanPay;
  uint8_t *cmd;
  uint8_t *rx;
  uint32_t pktLen, i, totalCh, count = 0u, elapsed = 0u;
  bool scanDone = false;

  if (!Dev || !OutList || !OutCount || MaxBss == 0u) return false;
  *OutCount = 0u;

  scanPay = Dev->ScratchPay;
  cmd     = Dev->ScratchTx;
  rx      = Dev->ScratchRx;
  totalCh = (uint32_t)(sizeof(kChList) / sizeof(kChList[0]));
  MemZero(scanPay, MTK_WIFI6631_SCAN_REQ_V2_SIZE);
  scanPay[0x00u] = ++Dev->ScanSeq;
  scanPay[0x01u] = 0u;                    /* ucBssIndex = 0 */
  scanPay[0x02u] = ActiveScan ? 1u : 0u;  /* ucScanType */
  scanPay[0x03u] = 0x01u;                 /* ucSSIDType = wildcard */
  scanPay[0x07u] = 0x01u;                 /* ucVersion = 1 */
  WriteLe16(scanPay + 0x98u, 20u);        /* u2ChannelMinDwellTime */
  WriteLe16(scanPay + 0x9Au, 55u);        /* u2ChannelDwellTime (38 ch x 55ms ~= 2.09s) */
  scanPay[0x9Eu] = 4u;                    /* ucChannelType = SPECIFIED_LIST */
  scanPay[0x9Fu] = (totalCh > 32u) ? 32u : (uint8_t)totalCh;
  scanPay[0x33Au] = (totalCh > 32u) ? (uint8_t)(totalCh - 32u) : 0u;
  for (i = 0; i < totalCh && i < 64u; ++i) {
    if (i < 32u) {
      scanPay[0xA0u + i * 2u + 0u] = kChList[i][0];
      scanPay[0xA0u + i * 2u + 1u] = kChList[i][1];
    } else {
      scanPay[0x33Eu + (i - 32u) * 2u + 0u] = kChList[i][0];
      scanPay[0x33Eu + (i - 32u) * 2u + 1u] = kChList[i][1];
    }
  }
  WriteLe16(scanPay + 0x33Cu, 55u);
  for (i = 0; i < 6u; ++i) scanPay[0x458u + i] = 0xFFu; /* Broadcast BSSID */

  pktLen = MtkWifi6631BuildWifiCmd(cmd, MTK_WIFI6631_TX_BUF_SIZE, MTK_WIFI6631_CMD_SCAN_REQ_V2,
                                    0u, 1u, ++Dev->CmdSeq, scanPay, MTK_WIFI6631_SCAN_REQ_V2_SIZE);
  if (pktLen == 0u || !MtkWifi6631TxRingSend(Dev, MTK_WIFI6631_TX_RING_CMD, cmd, pktLen, 500u)) {
    Dev->LastErrorStage = 80u;
    return false;
  }

  while (elapsed < TimeoutMs && !scanDone) {
    uint32_t rxLen = 0u;
    int gotAny = 0;

    /* Drain RX0 (Data & 802.11 Mgmt Beacons/Probe Responses if routed to RX0) */
    while (MtkWifi6631RxRingPoll(Dev, false, rx, MTK_WIFI6631_RX_BUF_SIZE, &rxLen) > 0) {
      MTK_WIFI6631_SCAN_BSS bss;
      gotAny = 1;
      if (MtkWifi6631ParseRxBeacon(rx, rxLen, &bss)) {
        RecordScanBss(OutList, MaxBss, &count, &bss);
      }
    }

    /* Drain RX1 (Events AND CONNAC1 soc2_1x1 802.11 Mgmt Beacons/ProbeRsp!) */
    while (MtkWifi6631RxRingPoll(Dev, true, rx, MTK_WIFI6631_RX_BUF_SIZE, &rxLen) > 0) {
      MTK_WIFI6631_SCAN_BSS bss;
      gotAny = 1;
      if (rxLen >= MTK_WIFI6631_RXD_EVT_HDR_SIZE + 8u &&
          ((ReadLe32(rx) >> 16) & 0xFFFFu) == 0xE000u) {
        const uint8_t *ev = rx + MTK_WIFI6631_RXD_EVT_HDR_SIZE;
        if (ev[0x04u] == MTK_WIFI6631_EVT_SCAN_DONE) {
          scanDone = true;
        }
      } else if (MtkWifi6631ParseRxBeacon(rx, rxLen, &bss)) {
        RecordScanBss(OutList, MaxBss, &count, &bss);
      }
    }

    if (!gotAny) {
      DelayUs(Dev, 1000u);
      elapsed++;
    }
  }

  *OutCount = count;
  return scanDone || count > 0u;
}

/* ==================== CONNAC1 TXD/TXP, 802.11 Mgmt & RX Eth Helpers ==================== */

uint32_t MtkWifi6631BuildMgmtTxd(uint8_t *Out32, uint16_t FrameLen,
                                  uint8_t WlanIdx, uint8_t Fc0, bool Is5G) {
  uint8_t ftype = (uint8_t)((Fc0 >> 2) & 0x03u);
  uint8_t subtype = (uint8_t)((Fc0 >> 4) & 0x0Fu);
  if (!Out32 || FrameLen < 24u) return 0u;
  MemZero(Out32, 32u);
  /* Exact nic_txd_v1_compose for 802.11 Mgmt frame (eSrc=TX_PACKET_MGMT, TC4 -> Port=1 Q=1) */
  WriteLe16(Out32 + 0x00u, (uint16_t)(32u + FrameLen));
  Out32[0x02u] = 0x0Eu; /* (24B MAC hdr + 4) >> 1 */
  Out32[0x03u] = 0x84u; /* Port=1 (CPU), Q_IDX=1 (TC4) */
  Out32[0x04u] = WlanIdx;
  Out32[0x05u] = 0xCCu; /* Bit7=Long32B | Bits[6:5]=2 (802.11 normal) | Bits[4:0]=12 (24B/2) */
  Out32[0x06u] = 0x00u; /* TID=0 */
  Out32[0x07u] = 0x02u; /* PKT_FT=2 (Mgmt/CMD), OwnMacIdx=0 */
  Out32[0x08u] = (uint8_t)((ftype << 4) | subtype);
  Out32[0x0Au] = 0x3Du; /* Lifetime = 2000ms ((2000*1000)>>15 = 61) */
  Out32[0x0Bu] = 0x80u; /* BIT7 = FixedRate */
  WriteLe16(Out32 + 0x0Cu, 0xF000u); /* RetryLimit = 30 (0x1E << 11) */
  WriteLe16(Out32 + 0x1Au, Is5G ? 0x004Bu : 0x0000u); /* 6Mbps OFDM (5G) or 1Mbps CCK (2.4G) */
  return 32u;
}

uint32_t MtkWifi6631BuildSecEthTxd(uint8_t *Out32, uint16_t EthLen,
                                    uint8_t WlanIdx, bool Protected, bool Is5G) {
  if (!Out32 || EthLen < 14u) return 0u;
  MemZero(Out32, 32u);
  /* Exact nic_txd_v1_compose_security_frame (EAPOL 0x888E over TX Ring 15) */
  WriteLe16(Out32 + 0x00u, (uint16_t)(32u + EthLen));
  Out32[0x02u] = 0x08u; /* 802.3 header translation offset */
  Out32[0x03u] = 0x84u; /* Port=1 (CPU), Q_IDX=1 */
  Out32[0x04u] = WlanIdx;
  Out32[0x05u] = 0x90u; /* Bit7=Long32B | HF=0 (802.3) | Bit4=E (Ethernet) */
  Out32[0x06u] = 0x00u;
  Out32[0x07u] = 0x02u; /* PKT_FT=2 (CMD/Sec), OwnMacIdx=0 */
  Out32[0x0Au] = 0x3Du; /* Lifetime = 2000ms */
  Out32[0x0Bu] = 0x80u; /* FixedRate */
  WriteLe16(Out32 + 0x0Cu, (uint16_t)(0xF000u | (Protected ? 0x0002u : 0x0000u)));
  WriteLe16(Out32 + 0x1Au, Is5G ? 0x004Bu : 0x0000u);
  return 32u;
}

uint32_t MtkWifi6631BuildDataEthTxdTxp(uint8_t *Out64, uint16_t EthLen,
                                        uint8_t WlanIdx, bool Protected,
                                        uint16_t TokenId, uint64_t PayloadPa) {
  uint16_t lenHi;
  if (!Out64 || EthLen < 14u || EthLen > 0x0FFFu) return 0u;
  MemZero(Out64, 64u);
  /* Exact nic_txd_v1_compose + fillTxDescTxByteCount for 802.3 Data (Cut-Through TX Ring 0) */
  WriteLe16(Out64 + 0x00u, (uint16_t)(32u + EthLen));
  Out64[0x02u] = 0x08u;
  Out64[0x03u] = 0x04u; /* Port=0 (LMAC), Q_IDX=1 (AC1/BE) */
  Out64[0x04u] = WlanIdx;
  Out64[0x05u] = 0x90u; /* Long32B | HF=0 (802.3 HW translation) | Bit4=E */
  Out64[0x06u] = 0x00u; /* TID=0 */
  Out64[0x07u] = 0x00u; /* PKT_FT=0 (Cut-Through per mt66xx_chip_info_soc2_1x1+0x99), OwnMacIdx=0 */
  WriteLe16(Out64 + 0x0Cu, (uint16_t)(0xF000u | (Protected ? 0x0002u : 0x0000u)));

  /* Exact fillTxDescAppendByHostV2 (32B TXP at offset 0x20..0x3F) */
  WriteLe16(Out64 + 0x20u, (uint16_t)((TokenId & 0x0FFFu) | 0x8000u));
  WriteLe32(Out64 + 0x28u, (uint32_t)(PayloadPa & 0xFFFFFFFFULL));
  lenHi = (uint16_t)(0x8000u |
                     (((uint32_t)(PayloadPa >> 20)) & 0x7000u) |
                     (EthLen & 0x0FFFu));
  WriteLe16(Out64 + 0x2Cu, lenHi);
  return 64u;
}

uint32_t MtkWifi6631BuildAuthReqFrame(uint8_t *Out, uint32_t Cap,
                                       const uint8_t Bssid[6],
                                       const uint8_t OwnMac[6],
                                       uint16_t SeqNum) {
  if (!Out || !Bssid || !OwnMac || Cap < 30u) return 0u;
  MemZero(Out, 30u);
  Out[0] = 0xB0u; /* Mgmt / Authentication */
  Out[1] = 0x00u;
  WriteLe16(Out + 2u, 0u);
  MemCopy(Out + 4u, Bssid, 6u);   /* DA = BSSID */
  MemCopy(Out + 10u, OwnMac, 6u); /* SA = OwnMac */
  MemCopy(Out + 16u, Bssid, 6u);  /* BSSID */
  WriteLe16(Out + 22u, (uint16_t)((SeqNum & 0x0FFFu) << 4));
  /* Auth body: Alg=0 (Open System), Seq=1, Status=0 */
  WriteLe16(Out + 24u, 0u);
  WriteLe16(Out + 26u, 1u);
  WriteLe16(Out + 28u, 0u);
  return 30u;
}

uint32_t MtkWifi6631BuildAssocReqFrame(uint8_t *Out, uint32_t Cap,
                                        const MTK_WIFI6631_CONNECT_REQ *Req,
                                        uint16_t SeqNum,
                                        uint16_t *OutBodyOffset) {
  static const uint8_t kRates24[]  = { 0x82u, 0x84u, 0x8Bu, 0x96u, 0x0Cu, 0x12u, 0x18u, 0x24u };
  static const uint8_t kExtRates[] = { 0x30u, 0x48u, 0x60u, 0x6Cu };
  static const uint8_t kRates50[]  = { 0x8Cu, 0x12u, 0x98u, 0x24u, 0xB0u, 0x48u, 0x60u, 0x6Cu };
  /* Compliant 1x1 HT Capabilities IE (26B body, MCS 0..7):
   *   2.4 GHz: 0x012C (20MHz | SMPS=disabled | SGI20 | RxSTBC1)
   *   5 GHz:   0x016E (20/40MHz | SMPS=disabled | SGI20 | SGI40 | RxSTBC1) */
  static const uint8_t kHtCap24[26] = {
    0x2Cu, 0x01u,
    0x17u,        /* A-MPDU params: MaxRxAmpdu=64KB(3), MinSpacing=4us(5) */
    0xFFu, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
  };
  static const uint8_t kHtCap50[26] = {
    0x6Eu, 0x01u,
    0x17u,
    0xFFu, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
  };
  /* Exact 1x1 802.11ac VHT Capabilities IE (Tag 191, 12B body, rlmFillVhtCapIE 0x121e18):
   *   VHT Cap Info = 0x03800120 (MaxAmpduExp=7 | RxSTBC 1SS | SGI80 | 80MHz | MaxMpdu=3895B)
   *   Rx/Tx VHT MCS Map = 0xFFFE (1SS MCS 0..9 supported, SS2..8 unsupported) */
  static const uint8_t kVhtCap50[12] = {
    0x20u, 0x01u, 0x80u, 0x03u,
    0xFEu, 0xFFu, 0x00u, 0x00u,
    0xFEu, 0xFFu, 0x00u, 0x00u
  };
  /* Minimal WMM/WME Info Element (7B) */
  static const uint8_t kWmmInfo[7] = {
    0x00u, 0x50u, 0xF2u, 0x02u, 0x00u, 0x01u, 0x00u
  };
  uint32_t pos = 0u;
  uint16_t capInfo;
  uint8_t ssidLen;

  if (!Out || !Req || Cap < 128u) return 0u;
  ssidLen = (Req->SsidLen <= 32u) ? Req->SsidLen : 32u;

  /* 24-byte 802.11 MAC header */
  MemZero(Out, 28u);
  Out[0] = 0x00u; /* Mgmt / Association Request */
  Out[1] = 0x00u;
  MemCopy(Out + 4u, Req->Bssid, 6u);
  MemCopy(Out + 10u, Req->OwnMac, 6u);
  MemCopy(Out + 16u, Req->Bssid, 6u);
  WriteLe16(Out + 22u, (uint16_t)((SeqNum & 0x0FFFu) << 4));
  pos = 24u;
  if (OutBodyOffset) *OutBodyOffset = 24u;

  /* Fixed fields: Capability Info (2B) + Listen Interval (2B) */
  capInfo = Req->CapInfo;
  if (capInfo == 0u) {
    capInfo = (uint16_t)(0x0421u | (Req->IsWpa2 ? 0x0010u : 0x0000u)); /* ESS | ShortPreamble | ShortSlot | Privacy */
  } else {
    capInfo = (uint16_t)((capInfo & 0x0431u) | 0x0001u); /* Keep ESS/Privacy/ShortPreamble/ShortSlot */
  }
  WriteLe16(Out + pos, capInfo);
  WriteLe16(Out + pos + 2u, 10u); /* Listen interval = 10 */
  pos += 4u;

  /* IE 0: SSID */
  if (pos + 2u + ssidLen > Cap) return 0u;
  Out[pos++] = 0u;
  Out[pos++] = ssidLen;
  if (ssidLen > 0u) {
    MemCopy(Out + pos, Req->Ssid, ssidLen);
    pos += ssidLen;
  }

  /* IE 1: Supported Rates (+ IE 50 Extended Rates on 2.4 GHz) */
  if (!Req->Is5G) {
    if (pos + 2u + sizeof(kRates24) + 2u + sizeof(kExtRates) > Cap) return 0u;
    Out[pos++] = 1u;
    Out[pos++] = (uint8_t)sizeof(kRates24);
    MemCopy(Out + pos, kRates24, sizeof(kRates24));
    pos += (uint32_t)sizeof(kRates24);

    Out[pos++] = 50u;
    Out[pos++] = (uint8_t)sizeof(kExtRates);
    MemCopy(Out + pos, kExtRates, sizeof(kExtRates));
    pos += (uint32_t)sizeof(kExtRates);
  } else {
    if (pos + 2u + sizeof(kRates50) > Cap) return 0u;
    Out[pos++] = 1u;
    Out[pos++] = (uint8_t)sizeof(kRates50);
    MemCopy(Out + pos, kRates50, sizeof(kRates50));
    pos += (uint32_t)sizeof(kRates50);
  }

  /* IE 45: HT Capabilities (1x1) */
  if (pos + 2u + sizeof(kHtCap24) <= Cap) {
    Out[pos++] = 45u;
    Out[pos++] = (uint8_t)sizeof(kHtCap24);
    MemCopy(Out + pos, Req->Is5G ? kHtCap50 : kHtCap24, sizeof(kHtCap24));
    pos += (uint32_t)sizeof(kHtCap24);
  }

  /* IE 191: VHT Capabilities (5 GHz 802.11ac 1x1 VHT80) */
  if (Req->Is5G && pos + 2u + sizeof(kVhtCap50) <= Cap) {
    Out[pos++] = 191u;
    Out[pos++] = (uint8_t)sizeof(kVhtCap50);
    MemCopy(Out + pos, kVhtCap50, sizeof(kVhtCap50));
    pos += (uint32_t)sizeof(kVhtCap50);
  }

  /* Extra Assoc Request IEs from OS (RSN IE for WPA2-PSK, etc.) */
  if (Req->ExtraAssocIes && Req->ExtraAssocIesLen > 0u) {
    if (pos + Req->ExtraAssocIesLen > Cap) return 0u;
    MemCopy(Out + pos, Req->ExtraAssocIes, Req->ExtraAssocIesLen);
    pos += Req->ExtraAssocIesLen;
  }

  /* WMM Info IE (vendor 221) if room */
  if (pos + 2u + sizeof(kWmmInfo) <= Cap) {
    Out[pos++] = 221u;
    Out[pos++] = (uint8_t)sizeof(kWmmInfo);
    MemCopy(Out + pos, kWmmInfo, sizeof(kWmmInfo));
    pos += (uint32_t)sizeof(kWmmInfo);
  }

  return pos;
}

uint32_t MtkWifi6631BuildDeauthFrame(uint8_t *Out, uint32_t Cap,
                                      const uint8_t Bssid[6],
                                      const uint8_t OwnMac[6],
                                      uint16_t SeqNum, uint16_t Reason) {
  if (!Out || !Bssid || !OwnMac || Cap < 26u) return 0u;
  MemZero(Out, 26u);
  Out[0] = 0xC0u; /* Mgmt / Deauthentication */
  Out[1] = 0x00u;
  MemCopy(Out + 4u, Bssid, 6u);
  MemCopy(Out + 10u, OwnMac, 6u);
  MemCopy(Out + 16u, Bssid, 6u);
  WriteLe16(Out + 22u, (uint16_t)((SeqNum & 0x0FFFu) << 4));
  WriteLe16(Out + 24u, Reason);
  return 26u;
}

/* Helper to locate payload offset inside CONNAC1 RXD (exact nic_rxd_v1_fill_rfb logic) */
static bool ParseConnac1RxdPayload(const uint8_t *RxBuf, uint32_t RxLen,
                                   uint32_t *OutPayOff, uint32_t *OutPayLen,
                                   uint8_t *OutHdrTrans, uint8_t *OutPktType) {
  uint32_t dw0, pktLen, grpVld, hdrOff, pad;
  uint8_t pktType, hdrTrans;

  if (!RxBuf || RxLen < MTK_WIFI6631_RXD_EVT_HDR_SIZE) return false;
  dw0 = ReadLe32(RxBuf);
  if (((dw0 >> 16) & 0xFFFFu) == 0xE000u) return false; /* Pure MCU event */

  pktType = (uint8_t)((dw0 >> 29) & 0x07u);
  pktLen  = dw0 & 0xFFFFu;
  if (pktLen >= MTK_WIFI6631_RXD_EVT_HDR_SIZE && pktLen < RxLen) {
    RxLen = pktLen;
  }

  /* Group valid bits in dw0[27:24] -> Group4(bit28? wait: RXD+2 u16 bits 9..12):
   * nic_rxd_v1_fill_rfb:
   *   bit12 (dw0 bit28): Group4 (16B)
   *   bit9  (dw0 bit25): Group1 (16B)
   *   bit10 (dw0 bit26): Group2 (8B)
   *   bit11 (dw0 bit27): Group3 (24B)
   * Also check dw0 bit24 (legacy G4 in beacon parser) — wait: bit25..28 are bits 9..12 of u16 at RXD+2!
   */
  grpVld = (dw0 >> 25) & 0x0Fu; /* bits 9..12 of *(uint16_t*)(RxBuf+2) */
  hdrOff = MTK_WIFI6631_RXD_EVT_HDR_SIZE;
  if (grpVld & 0x08u) hdrOff += 16u; /* bit12: Group 4 */
  if (grpVld & 0x01u) hdrOff += 16u; /* bit9:  Group 1 */
  if (grpVld & 0x02u) hdrOff += 8u;  /* bit10: Group 2 */
  if (grpVld & 0x04u) hdrOff += 24u; /* bit11: Group 3 */

  /* nic_rxd_v1_fill_rfb: pad = (RxBuf[6] >> 5) & 2 (2-byte header offset padding if HO=1) */
  pad = ((uint32_t)RxBuf[6] >> 5) & 0x02u;
  hdrOff += pad;
  hdrTrans = (uint8_t)((RxBuf[6] >> 7) & 0x01u);

  if (hdrOff >= RxLen) return false;
  if (OutPayOff)   *OutPayOff = hdrOff;
  if (OutPayLen)   *OutPayLen = RxLen - hdrOff;
  if (OutHdrTrans) *OutHdrTrans = hdrTrans;
  if (OutPktType)  *OutPktType = pktType;
  return true;
}

bool MtkWifi6631ParseRxEthFrame(const uint8_t *RxBuf, uint32_t RxLen,
                                 uint8_t *OutEth, uint32_t OutCap,
                                 uint32_t *OutEthLen, bool *OutIsDeauth) {
  uint32_t payOff = 0u, payLen = 0u;
  uint8_t hdrTrans = 0u, pktType = 0u;
  const uint8_t *p;

  if (OutEthLen) *OutEthLen = 0u;
  if (OutIsDeauth) *OutIsDeauth = false;
  if (!RxBuf || !OutEth || !OutEthLen) return false;

  if (!ParseConnac1RxdPayload(RxBuf, RxLen, &payOff, &payLen, &hdrTrans, &pktType)) {
    return false;
  }
  /* Accept CONNAC1 Normal RX (pktType == 2 on RX0, or pktType == 7 non-0xE000 on RX1) */
  if (pktType != 2u && pktType != 7u) return false;

  p = RxBuf + payOff;

  if (hdrTrans != 0u) {
    /* CONNAC1 hardware already translated 802.11 Data -> 802.3 Ethernet! */
    if (payLen < 14u || payLen > OutCap) return false;
    MemCopy(OutEth, p, payLen);
    *OutEthLen = payLen;
    return true;
  }

  /* Raw 802.11 frame (HdrTrans == 0) */
  if (payLen < 24u) return false;
  {
    uint8_t fc0 = p[0];
    uint8_t fc1 = p[1];
    uint8_t ftype = (uint8_t)(fc0 & 0x0Cu);

    /* Detect AP Deauth (0xC0) or Disassoc (0xA0) */
    if (ftype == 0x00u) {
      uint8_t sub = (uint8_t)(fc0 & 0xFCu);
      if (sub == 0xC0u || sub == 0xA0u) {
        if (OutIsDeauth) *OutIsDeauth = true;
      }
      return false;
    }

    /* Only Data frames (type == 2 -> 0x08), skip Null Data (subtype bit 2 = 0x40) */
    if (ftype != 0x08u || (fc0 & 0x40u) != 0u) return false;

    {
      uint32_t macHdrLen = 24u;
      const uint8_t *da;
      const uint8_t *sa;
      const uint8_t *llc;
      uint32_t llcOff;
      uint32_t bodyLen;

      if ((fc1 & 0x03u) == 0x03u) macHdrLen += 6u; /* 4-address WDS */
      if ((fc0 & 0x80u) != 0u)    macHdrLen += 2u; /* QoS Control */
      if ((fc1 & 0x80u) != 0u)    macHdrLen += 4u; /* HT Control */

      /* Determine DA/SA from DS flags */
      if ((fc1 & 0x02u) != 0u) {
        /* FromDS=1 (AP -> STA): Addr1=DA, Addr2=BSSID, Addr3=SA */
        da = p + 4u;
        sa = p + 16u;
      } else {
        da = p + 4u;
        sa = p + 10u;
      }

      llcOff = macHdrLen;
      /* Check LLC/SNAP (AA AA 03 00 00 00) at llcOff, or +8 if HW left 8B CCMP/TKIP IV */
      if (llcOff + 8u <= payLen &&
          p[llcOff] == 0xAAu && p[llcOff + 1u] == 0xAAu && p[llcOff + 2u] == 0x03u) {
        llc = p + llcOff;
      } else if (llcOff + 16u <= payLen &&
                 p[llcOff + 8u] == 0xAAu && p[llcOff + 9u] == 0xAAu && p[llcOff + 10u] == 0x03u) {
        llcOff += 8u;
        llc = p + llcOff;
      } else {
        return false;
      }

      bodyLen = payLen - (llcOff + 8u);
      if (14u + bodyLen > OutCap) return false;

      MemCopy(OutEth + 0u, da, 6u);
      MemCopy(OutEth + 6u, sa, 6u);
      OutEth[12u] = llc[6u]; /* EtherType high */
      OutEth[13u] = llc[7u]; /* EtherType low */
      if (bodyLen > 0u) {
        MemCopy(OutEth + 14u, llc + 8u, bodyLen);
      }
      *OutEthLen = 14u + bodyLen;
      return true;
    }
  }
}

static bool IsBroadcastMac(const uint8_t a[6]) {
  return (a[0] == 0xFFu && a[1] == 0xFFu && a[2] == 0xFFu &&
          a[3] == 0xFFu && a[4] == 0xFFu && a[5] == 0xFFu);
}

/* Verify that a received 802.11 Deauthentication (0xC0) or Disassociation (0xA0)
 * frame actually came from our active AP (TA==BSSID==StaBssid) and targets our
 * station MAC (or broadcast). Prevents neighbor AP/client deauths on the same
 * channel from spontaneously tearing down an active connection. */
bool MtkWifi6631MatchStaDeauth(const uint8_t *RxBuf, uint32_t RxLen,
                                const uint8_t StaBssid[6], const uint8_t StaOwnMac[6],
                                uint16_t *OutReason) {
  uint32_t payOff = 0u, payLen = 0u;
  uint8_t hdrTrans = 0u, pktType = 0u;
  const uint8_t *p;
  uint8_t fc0, ftype, sub;

  if (OutReason) *OutReason = 0u;
  if (!RxBuf || !StaBssid || !StaOwnMac) return false;
  if ((StaBssid[0] | StaBssid[1] | StaBssid[2] |
       StaBssid[3] | StaBssid[4] | StaBssid[5]) == 0u) {
    return false;
  }
  if (!ParseConnac1RxdPayload(RxBuf, RxLen, &payOff, &payLen, &hdrTrans, &pktType)) {
    return false;
  }
  if ((pktType != 2u && pktType != 7u) || hdrTrans != 0u || payLen < 26u) return false;

  p = RxBuf + payOff;
  fc0 = p[0];
  ftype = (uint8_t)(fc0 & 0x0Cu);
  sub   = (uint8_t)(fc0 & 0xFCu);
  if (ftype != 0x00u || (sub != 0xC0u && sub != 0xA0u)) return false;

  /* Require AP sender (Addr2=TA) AND BSS (Addr3=BSSID) to match our connected AP */
  if (!BssidEqual(p + 10u, StaBssid) || !BssidEqual(p + 16u, StaBssid)) return false;
  /* Require receiver (Addr1=RA/DA) to be our own MAC or broadcast */
  if (!BssidEqual(p + 4u, StaOwnMac) && !IsBroadcastMac(p + 4u)) return false;

  if (OutReason) *OutReason = ReadLe16(p + 24u);
  return true;
}

/* Convert 802.3 Ethernet -> Native 802.11 Data (FromDS=1) + 8-byte RFC1042/802.1H LLC/SNAP.
 * Matches Windows 11 WiFiCx/nwifi.sys NdisMediumNative802_11 lower-edge contract verified
 * at nwifi.sys 0x1400211d5..0x140021255 and 0x140038b8d..0x140038c49. */
uint32_t MtkWifi6631EthToDot11(const uint8_t *Eth, uint32_t EthLen,
                                const uint8_t Bssid[6], uint16_t SeqNum,
                                uint8_t *OutDot11, uint32_t OutCap) {
  uint32_t payLen, totalLen;
  uint16_t ethType;

  if (!Eth || !Bssid || !OutDot11 || EthLen < 14u) return 0u;
  payLen = EthLen - 14u;
  totalLen = 24u + 8u + payLen;
  if (totalLen > OutCap) return 0u;

  /* 24-byte 802.11 Data MAC header (FromDS=1, ToDS=0, Protected=0, Frag=0) */
  OutDot11[0] = 0x08u; /* Version=0, Type=Data(2), Subtype=0 */
  OutDot11[1] = 0x02u; /* FromDS=1 (bit 9 of FC) */
  OutDot11[2] = 0x00u; /* Duration */
  OutDot11[3] = 0x00u;
  MemCopy(OutDot11 + 4u,  Eth + 0u, 6u); /* Addr1 = RA / DA */
  MemCopy(OutDot11 + 10u, Bssid,    6u); /* Addr2 = TA / BSSID */
  MemCopy(OutDot11 + 16u, Eth + 6u, 6u); /* Addr3 = SA */
  WriteLe16(OutDot11 + 22u, (uint16_t)((SeqNum & 0x0FFFu) << 4));

  /* 8-byte LLC/SNAP header (RFC 1042 OUI 00-00-00, or 802.1H 00-00-F8 for AARP/IPX) */
  ethType = (uint16_t)(((uint16_t)Eth[12] << 8) | (uint16_t)Eth[13]);
  OutDot11[24u] = 0xAAu;
  OutDot11[25u] = 0xAAu;
  OutDot11[26u] = 0x03u;
  OutDot11[27u] = 0x00u;
  OutDot11[28u] = 0x00u;
  OutDot11[29u] = (ethType == 0x80F3u || ethType == 0x8137u) ? 0xF8u : 0x00u;
  OutDot11[30u] = Eth[12u];
  OutDot11[31u] = Eth[13u];

  if (payLen > 0u) {
    MemCopy(OutDot11 + 32u, Eth + 14u, payLen);
  }
  return totalLen;
}

/* Convert Native 802.11 Data + LLC/SNAP (from nwifi.sys TX) -> 802.3 Ethernet for CONNAC1 HW. */
uint32_t MtkWifi6631Dot11ToEth(const uint8_t *Dot11, uint32_t Dot11Len,
                                uint8_t *OutEth, uint32_t OutCap,
                                bool *OutProtected) {
  uint8_t fc0, fc1, ds;
  uint32_t macHdrLen = 24u;
  const uint8_t *da;
  const uint8_t *sa;
  uint32_t payLen;

  if (OutProtected) *OutProtected = false;
  if (!Dot11 || !OutEth || Dot11Len < 32u) return 0u;

  fc0 = Dot11[0];
  fc1 = Dot11[1];
  /* Must be 802.11 Data frame (type == 2 -> 0x08) and not Null Data (0x40) */
  if ((fc0 & 0x0Cu) != 0x08u || (fc0 & 0x40u) != 0u) return 0u;

  ds = (uint8_t)(fc1 & 0x03u);
  if (ds == 0x03u) macHdrLen += 6u;       /* 4-address WDS */
  if ((fc0 & 0x80u) != 0u) macHdrLen += 2u; /* QoS Control */
  if ((fc1 & 0x80u) != 0u) macHdrLen += 4u; /* HT Control */

  uint32_t llcOff = macHdrLen;
  if (llcOff + 8u <= Dot11Len &&
      Dot11[llcOff + 0u] == 0xAAu && Dot11[llcOff + 1u] == 0xAAu &&
      Dot11[llcOff + 2u] == 0x03u) {
    /* Standard immediate LLC/SNAP */
  } else if (llcOff + 10u <= Dot11Len &&
             Dot11[llcOff + 2u] == 0xAAu && Dot11[llcOff + 3u] == 0xAAu &&
             Dot11[llcOff + 4u] == 0x03u) {
    llcOff += 2u; /* 4-byte aligned QoS padding */
  } else if (llcOff + 16u <= Dot11Len &&
             Dot11[llcOff + 8u] == 0xAAu && Dot11[llcOff + 9u] == 0xAAu &&
             Dot11[llcOff + 10u] == 0x03u) {
    llcOff += 8u; /* 8-byte CCMP/TKIP IV header from OS */
  } else if (llcOff + 18u <= Dot11Len &&
             Dot11[llcOff + 10u] == 0xAAu && Dot11[llcOff + 11u] == 0xAAu &&
             Dot11[llcOff + 12u] == 0x03u) {
    llcOff += 10u;
  } else {
    return 0u;
  }

  if (ds == 0x01u) {
    /* ToDS=1, FromDS=0 (STA -> AP): Addr1=BSSID, Addr2=SA, Addr3=DA */
    da = Dot11 + 16u;
    sa = Dot11 + 10u;
  } else if (ds == 0x02u) {
    /* ToDS=0, FromDS=1 (AP -> STA): Addr1=DA, Addr2=BSSID, Addr3=SA */
    da = Dot11 + 4u;
    sa = Dot11 + 16u;
  } else if (ds == 0x03u) {
    /* WDS: Addr3=DA, Addr4=SA */
    da = Dot11 + 16u;
    sa = Dot11 + 24u;
  } else {
    /* IBSS / Direct: Addr1=DA, Addr2=SA */
    da = Dot11 + 4u;
    sa = Dot11 + 10u;
  }

  payLen = Dot11Len - (llcOff + 8u);
  if (14u + payLen > OutCap) return 0u;

  MemCopy(OutEth + 0u, da, 6u);
  MemCopy(OutEth + 6u, sa, 6u);
  OutEth[12u] = Dot11[llcOff + 6u];
  OutEth[13u] = Dot11[llcOff + 7u];
  if (payLen > 0u) {
    MemCopy(OutEth + 14u, Dot11 + llcOff + 8u, payLen);
  }
  if (OutProtected) *OutProtected = ((fc1 & 0x40u) != 0u);
  return 14u + payLen;
}

/* ==================== MT6789 STA Control Commands ==================== */

bool MtkWifi6631ActivateStaNetwork(MTK_WIFI6631_DEV *Dev, const uint8_t OwnMac[6],
                                    bool Activate) {
  uint8_t pay[12];
  uint32_t pktLen;
  if (!Dev || !OwnMac) return false;
  MemZero(pay, sizeof(pay));
  /* Exact nicActivateNetworkEx / nicDeactivateNetworkEx (CMD 0x11, 12B) */
  pay[0] = 0u; /* ucBssIndex = 0 (AIS STA) */
  pay[1] = Activate ? 1u : 0u;
  pay[2] = 0u; /* ucNetworkType = NETWORK_TYPE_AIS */
  pay[3] = 0u; /* ucOwnMacAddrIndex = 0 */
  MemCopy(pay + 4u, OwnMac, 6u);
  pay[10] = MTK_WIFI6631_WTBL_BMC_IDX; /* ucBMCWlanIndex = 4 */
  pay[11] = 0u;

  pktLen = MtkWifi6631BuildWifiCmd(Dev->ScratchTx, MTK_WIFI6631_TX_BUF_SIZE,
                                    MTK_WIFI6631_CMD_BSS_ACTIVATE_CTRL, 0u, 1u,
                                    ++Dev->CmdSeq, pay, sizeof(pay));
  return pktLen > 0u && MtkWifi6631TxRingSend(Dev, MTK_WIFI6631_TX_RING_CMD, Dev->ScratchTx, pktLen, 500u);
}

bool MtkWifi6631SetChannelPrivilege(MTK_WIFI6631_DEV *Dev, uint8_t Channel,
                                     bool Is5G, bool Abort,
                                     uint32_t MaxIntervalMs) {
  uint8_t pay[24];
  uint32_t pktLen;
  if (!Dev) return false;
  MemZero(pay, sizeof(pay));
  /* Exact cnmChMngrRequestPrivilege / cnmChMngrAbortPrivilege (CMD 0x1C, 24B) */
  if (!Abort) Dev->ChToken = (uint8_t)(Dev->ChToken + 1u);
  if (Dev->ChToken == 0u) Dev->ChToken = 1u;

  pay[0] = 0u; /* ucBssIndex = 0 */
  pay[1] = Dev->ChToken;
  pay[2] = Abort ? 1u : 0u; /* ucAction: 0=REQ, 1=ABORT */
  if (!Abort) {
    pay[3] = Channel;
    pay[4] = 0u; /* ucRfSco = SCN */
    pay[5] = Is5G ? 2u : 1u; /* ucRfBand */
    pay[6] = 0u; /* ucRfChannelWidth = 20/40 */
    pay[7] = 0u; /* S1 */
    pay[8] = 0u; /* S2 */
    pay[9] = 0u; /* ucReqType = CH_REQ_TYPE_JOIN */
    pay[10] = 0u; /* ucDBDCBand = 0 */
    WriteLe32(pay + 12u, (MaxIntervalMs > 0u) ? MaxIntervalMs : 5000u);
  } else {
    pay[10] = 0u; /* ucDBDCBand = 0 */
  }

  pktLen = MtkWifi6631BuildWifiCmd(Dev->ScratchTx, MTK_WIFI6631_TX_BUF_SIZE,
                                    MTK_WIFI6631_CMD_CH_PRIVILEGE, 0u, 1u,
                                    ++Dev->CmdSeq, pay, sizeof(pay));
  return pktLen > 0u && MtkWifi6631TxRingSend(Dev, MTK_WIFI6631_TX_RING_CMD, Dev->ScratchTx, pktLen, 500u);
}

bool MtkWifi6631UpdateBasicConfig(MTK_WIFI6631_DEV *Dev) {
  uint8_t pay[12];
  uint32_t pktLen;
  if (!Dev) return false;
  /* Exact wlanUpdateBasicConfig (wlan_drv_gen4m_6789.ko 0x21744..0x21830): CMD 0x02, 12B */
  MemZero(pay, sizeof(pay));
  pktLen = MtkWifi6631BuildWifiCmd(Dev->ScratchTx, MTK_WIFI6631_TX_BUF_SIZE,
                                    MTK_WIFI6631_CMD_BASIC_CONFIG, 0u, 1u,
                                    ++Dev->CmdSeq, pay, sizeof(pay));
  return pktLen > 0u && MtkWifi6631TxRingSend(Dev, MTK_WIFI6631_TX_RING_CMD, Dev->ScratchTx, pktLen, 500u);
}

bool MtkWifi6631SetDomainInfo(MTK_WIFI6631_DEV *Dev) {
  /* Exact rlmDomainSendDomainInfoCmd (wlan_drv_gen4m_6789.ko 0x12ab68..0x12ad80): CMD 0x0F, 56B (0x38).
   * Enables 2.4 GHz (ch 1..13, 20MHz) + all four 5 GHz sub-bands (UNII-1/2/2e/3, up to 80MHz VHT). */
  static const uint8_t kSubBands[5][5] = {
    { 0x81u, 1u, 1u,   1u, 13u }, /* 2.4 GHz: ch 1..13 */
    { 0x73u, 2u, 4u,  36u,  4u }, /* 5 GHz UNII-1: 36,40,44,48 */
    { 0x76u, 2u, 4u,  52u,  4u }, /* 5 GHz UNII-2: 52,56,60,64 */
    { 0x79u, 2u, 4u, 100u, 12u }, /* 5 GHz UNII-2e: 100..144 */
    { 0x7Cu, 2u, 4u, 149u,  5u }  /* 5 GHz UNII-3: 149..165 */
  };
  uint8_t pay[0x38u];
  uint32_t i, pktLen;
  if (!Dev) return false;
  MemZero(pay, sizeof(pay));
  /* u2CountryCode = "00" (world/universal regulatory domain), u2Reserved = 0 */
  pay[0x00u] = '0';
  pay[0x01u] = '0';
  for (i = 0u; i < 5u; ++i) {
    uint8_t *sb = pay + 0x04u + i * 8u;
    sb[0] = kSubBands[i][0]; /* ucRegClass */
    sb[1] = kSubBands[i][1]; /* ucBand (1=2.4G, 2=5G) */
    sb[2] = kSubBands[i][2]; /* ucChannelSpan */
    sb[3] = kSubBands[i][3]; /* ucFirstChannelNum */
    sb[4] = kSubBands[i][4]; /* ucNumChannels */
  }
  pay[0x34u] = 0u; /* uc2G4Bandwidth = MAX_BW_20MHZ */
  pay[0x35u] = 2u; /* uc5GBandwidth  = MAX_BW_80MHZ */
  pktLen = MtkWifi6631BuildWifiCmd(Dev->ScratchTx, MTK_WIFI6631_TX_BUF_SIZE,
                                    MTK_WIFI6631_CMD_SET_DOMAIN_INFO, 0u, 1u,
                                    ++Dev->CmdSeq, pay, sizeof(pay));
  return pktLen > 0u && MtkWifi6631TxRingSend(Dev, MTK_WIFI6631_TX_RING_CMD, Dev->ScratchTx, pktLen, 500u);
}

bool MtkWifi6631SetPowerSaveProfile(MTK_WIFI6631_DEV *Dev, uint8_t Profile) {
  uint8_t pay[4];
  uint32_t pktLen;
  if (!Dev) return false;
  /* Exact nicConfigPowerSaveProfile (wlan_drv_gen4m_6789.ko 0x492a4..0x4932c): CMD 0x05, 4B */
  MemZero(pay, sizeof(pay));
  pay[0] = 0u;      /* ucBssIndex = 0 */
  pay[1] = Profile; /* 0 = CAM (Continuous Active Mode), 1 = Fast PS, 2 = Max PS */
  pktLen = MtkWifi6631BuildWifiCmd(Dev->ScratchTx, MTK_WIFI6631_TX_BUF_SIZE,
                                    MTK_WIFI6631_CMD_POWER_SAVE_MODE, 0u, 1u,
                                    ++Dev->CmdSeq, pay, sizeof(pay));
  return pktLen > 0u && MtkWifi6631TxRingSend(Dev, MTK_WIFI6631_TX_RING_CMD, Dev->ScratchTx, pktLen, 500u);
}

bool MtkWifi6631UpdateWmmParms(MTK_WIFI6631_DEV *Dev, bool IsQbss) {
  /* Exact nicQmUpdateWmmParms (0x4a324..0x4a418) + mqmUpdateEdcaParameters (0x66548..0x66590):
   * CMD 0x1D, 44B = 4 x 10B AC_QUE_PARMS (CWmin, CWmax, TxopLimit, Aifsn, IsACM, Acm) + 4B tail.
   * Default IEEE 802.11 WMM EDCA values: BE(15,1023,0,3), BK(15,1023,0,7), VI(7,15,94,2), VO(3,7,47,2). */
  static const uint16_t kDefEdca[4][4] = {
    { 15u, 1023u,  0u, 3u }, /* AC0: BE */
    { 15u, 1023u,  0u, 7u }, /* AC1: BK */
    {  7u,   15u, 94u, 2u }, /* AC2: VI */
    {  3u,    7u, 47u, 2u }  /* AC3: VO */
  };
  uint8_t pay[44];
  uint32_t i, pktLen;
  if (!Dev) return false;
  MemZero(pay, sizeof(pay));
  for (i = 0u; i < 4u; ++i) {
    uint8_t *ac = pay + i * 10u;
    WriteLe16(ac + 0u, kDefEdca[i][0]); /* u2CWmin */
    WriteLe16(ac + 2u, kDefEdca[i][1]); /* u2CWmax */
    WriteLe16(ac + 4u, kDefEdca[i][2]); /* u2TxopLimit */
    WriteLe16(ac + 6u, kDefEdca[i][3]); /* u2Aifsn */
    ac[8u] = 0u;                        /* ucIsACMSet */
    ac[9u] = 0u;                        /* ucAcm */
  }
  pay[0x28u] = 0u;                /* ucBssIndex = 0 */
  pay[0x29u] = IsQbss ? 1u : 0u;  /* ucIsQBSS */
  pay[0x2Au] = 0u;                /* ucWmmSet = 0 */
  pay[0x2Bu] = 0u;
  pktLen = MtkWifi6631BuildWifiCmd(Dev->ScratchTx, MTK_WIFI6631_TX_BUF_SIZE,
                                    MTK_WIFI6631_CMD_UPDATE_WMM_PARMS, 0u, 1u,
                                    ++Dev->CmdSeq, pay, sizeof(pay));
  return pktLen > 0u && MtkWifi6631TxRingSend(Dev, MTK_WIFI6631_TX_RING_CMD, Dev->ScratchTx, pktLen, 500u);
}

bool MtkWifi6631PmIndicateBssConnected(MTK_WIFI6631_DEV *Dev, uint16_t Aid,
                                        uint16_t BeaconInterval, uint8_t DtimPeriod) {
  uint8_t pay[12];
  uint32_t pktLen;
  if (!Dev) return false;
  /* Exact nicPmIndicateBssConnected (wlan_drv_gen4m_6789.ko 0x48ef0..0x48f80): CMD 0x16, 12B */
  MemZero(pay, sizeof(pay));
  pay[0x00u] = 0u; /* ucBssIndex = 0 */
  pay[0x01u] = (DtimPeriod > 0u) ? DtimPeriod : 1u;
  WriteLe16(pay + 0x02u, (uint16_t)(Aid & 0x3FFFu));
  WriteLe16(pay + 0x04u, (BeaconInterval > 0u) ? BeaconInterval : 100u);
  WriteLe16(pay + 0x06u, 0u); /* u2AtimWindow */
  pay[0x08u] = 0u;            /* fgIsUapsdConnection */
  pay[0x09u] = 0u;            /* ucBmpDeliveryAC */
  pay[0x0Au] = 0u;            /* ucBmpTriggerAC */
  pay[0x0Bu] = 0u;
  pktLen = MtkWifi6631BuildWifiCmd(Dev->ScratchTx, MTK_WIFI6631_TX_BUF_SIZE,
                                    MTK_WIFI6631_CMD_PM_BSS_CONNECTED, 0u, 1u,
                                    ++Dev->CmdSeq, pay, sizeof(pay));
  return pktLen > 0u && MtkWifi6631TxRingSend(Dev, MTK_WIFI6631_TX_RING_CMD, Dev->ScratchTx, pktLen, 500u);
}

bool MtkWifi6631UpdateBssInfo(MTK_WIFI6631_DEV *Dev, const MTK_WIFI6631_CONNECT_REQ *Req,
                               bool Connected, uint8_t StaRecIdx) {
  uint8_t pay[0x74u];
  uint32_t pktLen;
  uint8_t ssidLen;
  uint16_t opRates;
  uint16_t basicRates;
  if (!Dev || !Req) return false;
  MemZero(pay, sizeof(pay));
  ssidLen    = (Req->SsidLen <= 32u) ? Req->SsidLen : 32u;
  /* Exact wlan_drv_gen4m_6789.ko nicUpdateRateParams bitmasks:
   * 2.4G: 1/2/5.5/11M (0x000F) + 6..54M (0x3FC0) = 0x3FCF; 5G: 6..54M = 0x3FC0, basic 6/12/24M = 0x0540 */
  opRates    = Req->Is5G ? 0x3FC0u : 0x3FCFu;
  basicRates = Req->Is5G ? 0x0540u : 0x000Fu;

  /* Exact nicUpdateBssEx (0x486ec..0x48a84) + rlmFillSyncCmdParam (0x1253dc..0x125470)
   * + nicTxUpdateBssDefaultRate (0x53bec..0x53c50): CMD 0x12, 0x74 = 116B */
  pay[0x00u] = 0u; /* ucBssIndex */
  pay[0x01u] = Connected ? 0u : 1u; /* PARAM_MEDIA_STATE_CONNECTED=0, DISCONNECTED=1 */
  pay[0x02u] = 0u; /* OP_MODE_INFRASTRUCTURE */
  pay[0x03u] = ssidLen;
  if (ssidLen > 0u) MemCopy(pay + 0x04u, Req->Ssid, ssidLen);
  MemCopy(pay + 0x24u, Req->Bssid, 6u);
  pay[0x2Au] = 1u; /* ucIsQBSS */
  WriteLe16(pay + 0x2Cu, opRates);    /* u2OperationalRateSet ([BssInfo+0xAC] -> [sp+0x5C]) */
  WriteLe16(pay + 0x2Eu, basicRates); /* u2BSSBasicRateSet ([BssInfo+0xAE] -> [sp+0x5E]) */
  pay[0x30u] = Connected ? StaRecIdx : 0xFEu;
  WriteLe16(pay + 0x32u, Req->Is5G ? 0x004Bu : 0x0000u); /* u2HwDefaultFixedRateCode ([BssInfo+0x23C] -> [sp+0x62]) */
  pay[0x34u] = Req->Is5G ? 1u : 0u; /* ucNonHTBasicPhyType (0=CCK/2.4G, 1=OFDM/5G) */
  pay[0x35u] = Req->IsWpa2 ? 7u : 0u; /* ucAuthMode: 0=OPEN, 7=AUTH_MODE_WPA2_PSK (nicUpdateBssEx 0x48920) */
  pay[0x36u] = (Req->CipherId == MTK_WIFI6631_CIPHER_CCMP) ? 6u :
               ((Req->CipherId == MTK_WIFI6631_CIPHER_TKIP) ? 4u : 1u); /* ucEncStatus */
  /* ucPhyTypeSet: 2.4G=HR_DSSS|ERP|HT(0x13), 5G=OFDM|HT(0x18) or OFDM|HT|VHT(0x38, rlmRecIeInfoForClient bit5) */
  pay[0x37u] = Req->Is5G ? ((Connected && Dev->LastAssocRspHasVht) ? 0x38u : 0x18u) : 0x13u;
  pay[0x3Au] = MTK_WIFI6631_WTBL_BMC_IDX; /* ucBMCWlanIndex = 4 */

  /* rlmFillSyncCmdParam (0x1253dc..0x125474) at offset 0x44 */
  pay[0x44u + 0x00u] = 0u; /* ucBssIndex */
  pay[0x44u + 0x01u] = Req->Is5G ? 2u : 1u; /* ucRfBand */
  pay[0x44u + 0x02u] = (Req->Channel > 0u) ? Req->Channel : 1u; /* ucPrimaryChannel */
  pay[0x44u + 0x03u] = (Req->Is5G && Connected &&
                        (Dev->LastAssocRspSco == 1u || Dev->LastAssocRspSco == 3u))
                           ? Dev->LastAssocRspSco : 0u; /* ucRfSco: 0=SCN, 1=SCA, 3=SCB */
  pay[0x44u + 0x0Du] = 1u; /* ucUseShortPreamble */
  pay[0x44u + 0x0Eu] = 1u; /* ucUseShortSlotTime */
  if (Req->Is5G && Connected && Dev->LastAssocRspHasVht &&
      Dev->LastAssocRspVhtBw == 1u && Dev->LastAssocRspVhtS1 > 0u) {
    pay[0x44u + 0x0Fu] = 1u; /* ucVhtChannelWidth = CW_80MHZ (BssInfo+0x160 -> rlmSync+0x0F) */
    pay[0x44u + 0x10u] = Dev->LastAssocRspVhtS1; /* ucVhtChannelFrequencyS1 */
    pay[0x44u + 0x11u] = 0u; /* ucVhtChannelFrequencyS2 */
  }
  WriteLe16(pay + 0x44u + 0x12u, basicRates); /* rlmSync.u2BSSBasicRateSet ([BssInfo+0xAE] -> [x0+0x12]) */
  pay[0x44u + 0x14u] = 1u; /* ucRxNss = 1 (1x1) */
  pay[0x44u + 0x15u] = 1u; /* ucTxNss = 1 */

  pay[0x5Au] = 4u; /* ucMaxTxPwr (nicUpdateBssEx +0x8a - 0x30) */
  pay[0x5Bu] = 0u; /* ucWmmSet */
  pay[0x5Du] = 1u; /* ucNss */

  pktLen = MtkWifi6631BuildWifiCmd(Dev->ScratchTx, MTK_WIFI6631_TX_BUF_SIZE,
                                    MTK_WIFI6631_CMD_SET_BSS_INFO, 0u, 1u,
                                    ++Dev->CmdSeq, pay, sizeof(pay));
  return pktLen > 0u && MtkWifi6631TxRingSend(Dev, MTK_WIFI6631_TX_RING_CMD, Dev->ScratchTx, pktLen, 500u);
}

bool MtkWifi6631UpdateStaRec(MTK_WIFI6631_DEV *Dev, const MTK_WIFI6631_CONNECT_REQ *Req,
                              uint8_t StaState, uint16_t Aid) {
  uint8_t pay[0xA8u];
  uint32_t pktLen;
  if (!Dev || !Req) return false;
  MemZero(pay, sizeof(pay));

  /* Exact cnmStaSendUpdateCmd (CMD 0x13, 0xA8 = 168B) + aisFsmStateInit_JOIN (0xff93c) */
  pay[0x00u] = 0u;    /* ucIndex = 0 (STA rec 0) */
  pay[0x01u] = 0x41u; /* ucStaType = STA_TYPE_LEGACY_AP (0x40 AP_MASK | 0x01 LEGACY_MASK) */
  MemCopy(pay + 0x02u, Req->Bssid, 6u);
  WriteLe16(pay + 0x08u, (uint16_t)(Aid & 0x3FFFu));
  WriteLe16(pay + 0x0Au, 10u); /* u2ListenInterval */
  pay[0x0Cu] = 0u; /* ucBssIndex = 0 */
  pay[0x0Du] = Req->Is5G ? ((StaState >= 2u && Dev->LastAssocRspHasVht) ? 0x38u : 0x18u) : 0x13u;
  WriteLe16(pay + 0x0Eu, Req->Is5G ? 0x3FC0u : 0x3FCFu); /* u2DesiredNonHTRateSet */
  WriteLe16(pay + 0x10u, Req->Is5G ? 0x0540u : 0x000Fu); /* u2BSSBasicRateSet */
  pay[0x12u] = 1u; /* ucIsQoS */
  pay[0x13u] = 0u; /* ucIsUapsdSupported */
  pay[0x14u] = StaState; /* Exact ENUM_STA_STATE: 0=STA_STATE_1, 1=STA_STATE_2, 2=STA_STATE_3 */
  pay[0x15u] = 0xFFu; /* ucMcsSet (MCS 0..7) */
  pay[0x18u] = 0xFFu; /* aucRxMcsBitmask[0] */
  /* Exact cnmStaSendUpdateCmd (0x11bc04..0x11bc8c) + rlmRecIeInfoForClient (0x123c60..0x123d18):
   *   +0x28..0x29 = u2HtCapInfo (StaRec+0x54, IE45+2..3) — NOT 802.11 u2CapInfo!
   *   +0x2A..0x2B = u2HtExtendedCap (StaRec+0x58, IE45+21..22 = 0)
   *   +0x2C..0x2F = u4TxBfCap (StaRec+0x5C = 0)
   *   +0x30       = ucAmpduParam (StaRec+0x56, IE45+4)
   *   +0x31       = ucAselCap (StaRec+0x60 = 0)
   *   +0x32       = ucVhtOpMode (StaRec+0x79)
   *   +0x38..0x3B = u4VhtCapInfo (StaRec+0x64)
   *   +0x3C..0x3D = u2VhtRxMcsMap (StaRec+0x68)
   *   +0x3E..0x3F = u2VhtRxHighestSupportedDataRate (StaRec+0x6C)
   *   +0x40..0x41 = u2VhtTxMcsMap (StaRec+0x6E)
   *   +0x42..0x43 = u2VhtTxHighestSupportedDataRate (StaRec+0x70) */
  {
    uint16_t ourHtMask = Req->Is5G ? 0x016Eu : 0x012Cu;
    uint16_t htCapInfo = ourHtMask;
    uint8_t ampduParam = 0x17u;
    if ((Dev->LastAssocRspHtCap & 0x00010000u) != 0u) {
      uint16_t apHt = (uint16_t)(Dev->LastAssocRspHtCap & 0xFFFFu);
      /* Intersect AP HT Cap with our 1x1 radio caps; keep SMPS disabled (0x0C) */
      htCapInfo = (uint16_t)((apHt & ourHtMask) | 0x000Cu);
      ampduParam = (uint8_t)((Dev->LastAssocRspHtCap >> 24) & 0x1Fu);
    }
    WriteLe16(pay + 0x28u, htCapInfo);
    WriteLe16(pay + 0x2Au, 0x0000u);
    WriteLe32(pay + 0x2Cu, 0x00000000u);
    pay[0x30u] = ampduParam;
    pay[0x31u] = 0x00u;
    pay[0x32u] = 0x00u;
    if (Req->Is5G && StaState >= 2u && Dev->LastAssocRspHasVht) {
      uint16_t apTx1 = (uint16_t)(Dev->LastAssocRspVhtTxMcs & 0x0003u);
      uint16_t apRx1 = (uint16_t)(Dev->LastAssocRspVhtRxMcs & 0x0003u);
      uint16_t rxMcs = (apTx1 <= 2u) ? (uint16_t)(0xFFFCu | apTx1) : 0xFFFCu;
      uint16_t txMcs = (apRx1 <= 2u) ? (uint16_t)(0xFFFCu | apRx1) : 0xFFFCu;
      WriteLe32(pay + 0x38u, Dev->LastAssocRspVhtCap & 0x03800120u);
      WriteLe16(pay + 0x3Cu, rxMcs);
      WriteLe16(pay + 0x3Eu, 0x0000u);
      WriteLe16(pay + 0x40u, txMcs);
      WriteLe16(pay + 0x42u, 0x0000u);
    }
  }
  pay[0x33u] = 0u;    /* fgIsNeedResp = 0 (avoid piling up unsolicited RX1 events) */
  pay[0x36u] = MTK_WIFI6631_WTBL_STA_IDX; /* ucWlanIndex = 5 (verified cnmStaSendUpdateCmd+0xf8) */
  pay[0x37u] = 0xFFu; /* ucBMCWlanIndex unused */
  pay[0x44u] = 3u; /* ucRtsPolicy = 3 when SigTaRts==0 (cnmStaSendUpdateCmd 0x11be54..0x11be60) */
  pay[0x45u] = 1u; /* ucNss = 1 (cnmStaSendUpdateCmd 0x11bc8c) */
  /* Exact cnmStaSendUpdateCmd (0x11bbdc) + nicTxUpdateStaRecDefaultRate (0x53d40):
   * [StaRec+0x30] -> CMD+0x4A is u2HwDefaultFixedRateCode (2.4G=0x0000 CCK 1M, 5G=0x004B OFDM 6M),
   * NOT an operational rate bitmask! */
  WriteLe16(pay + 0x4Au, Req->Is5G ? 0x004Bu : 0x0000u);
  /* Exact wlanInitFeatureOption + cnmStaSendUpdateCmd (0x11bd20..0x11bdf8):
   * Enable TX & RX A-MPDU Block Ack (64-MPDU window, 8192B max AMPDU len at +0x84) in N9;
   * leave A-MSDU-in-AMPDU (0x80/0x81) at 0 so every received MPDU stays a single Ethernet frame. */
  pay[0x4Cu] = 1u;    /* ucAmpduTx (x24+0x29A = 1) */
  pay[0x4Du] = 1u;    /* ucAmpduRx (x24+0x29B = 1) */
  pay[0x5Cu] = 0x40u; /* ucTxBaSize (x24+0x2E4 = 64) */
  pay[0x5Du] = 0x40u; /* ucRxBaSize (x24+0x2E5/2E6 = 64) */
  WriteLe32(pay + 0x84u, 0x00002000u); /* u4MaxAmpduLen = 8192 (wlanInitFeatureOption 0x1cd14) */

  pktLen = MtkWifi6631BuildWifiCmd(Dev->ScratchTx, MTK_WIFI6631_TX_BUF_SIZE,
                                    MTK_WIFI6631_CMD_UPDATE_STA_REC, 0u, 1u,
                                    ++Dev->CmdSeq, pay, sizeof(pay));
  return pktLen > 0u && MtkWifi6631TxRingSend(Dev, MTK_WIFI6631_TX_RING_CMD, Dev->ScratchTx, pktLen, 500u);
}

bool MtkWifi6631RemoveStaRec(MTK_WIFI6631_DEV *Dev, uint8_t StaRecIdx, uint8_t WlanIdx) {
  uint8_t pay[4];
  uint32_t pktLen;
  if (!Dev) return false;
  /* Exact cnmStaRecFree (wlan_drv_gen4m_6789.ko 0x11c138..0x11c178): CMD 0x14, 4 bytes */
  pay[0] = 0u;
  pay[1] = StaRecIdx;
  pay[2] = WlanIdx;
  pay[3] = 0u;
  pktLen = MtkWifi6631BuildWifiCmd(Dev->ScratchTx, MTK_WIFI6631_TX_BUF_SIZE,
                                    MTK_WIFI6631_CMD_REMOVE_STA_REC, 0u, 1u,
                                    ++Dev->CmdSeq, pay, sizeof(pay));
  return pktLen > 0u && MtkWifi6631TxRingSend(Dev, MTK_WIFI6631_TX_RING_CMD, Dev->ScratchTx, pktLen, 500u);
}

bool MtkWifi6631SetCipherKey(MTK_WIFI6631_DEV *Dev, bool Add, bool Pairwise,
                              bool TxKey, uint8_t CipherId, uint8_t KeyId,
                              const uint8_t PeerMac[6], const uint8_t *KeyMat,
                              uint8_t KeyLen) {
  uint8_t pay[0x40u];
  uint32_t pktLen;
  if (!Dev || !PeerMac || KeyLen > 32u) return false;
  MemZero(pay, sizeof(pay));

  /* Exact wlanoidSetAddKey (CMD 0x07, 0x40 = 64B) */
  pay[0x00u] = Add ? 1u : 0u;
  pay[0x01u] = TxKey ? 1u : 0u;
  pay[0x02u] = Pairwise ? 1u : 0u;
  pay[0x03u] = 0u; /* ucIsAuthenticator = 0 (STA supplicant) */
  MemCopy(pay + 0x04u, PeerMac, 6u);
  pay[0x0Au] = 0u; /* ucBssIdx = 0 */
  pay[0x0Bu] = CipherId; /* 4=CCMP, 2=TKIP, 1=WEP40, 5=WEP104 */
  pay[0x0Cu] = KeyId;
  pay[0x0Du] = KeyLen;
  pay[0x0Eu] = Pairwise ? MTK_WIFI6631_WTBL_STA_IDX : MTK_WIFI6631_WTBL_BMC_IDX;
  pay[0x0Fu] = 0u;
  if (Add && KeyMat && KeyLen > 0u) {
    MemCopy(pay + 0x10u, KeyMat, KeyLen);
    /* TKIP MIC swap per mtk_cfg80211_add_key (+0x10..+0x17 <-> +0x18..+0x1F) */
    if (CipherId == MTK_WIFI6631_CIPHER_TKIP && KeyLen >= 32u) {
      MemCopy(pay + 0x10u + 16u, KeyMat + 24u, 8u);
      MemCopy(pay + 0x10u + 24u, KeyMat + 16u, 8u);
    }
  }

  pktLen = MtkWifi6631BuildWifiCmd(Dev->ScratchTx, MTK_WIFI6631_TX_BUF_SIZE,
                                    MTK_WIFI6631_CMD_ADD_REMOVE_KEY, 0u, 1u,
                                    ++Dev->CmdSeq, pay, sizeof(pay));
  return pktLen > 0u && MtkWifi6631TxRingSend(Dev, MTK_WIFI6631_TX_RING_CMD, Dev->ScratchTx, pktLen, 500u);
}

static bool SendMgmtFrame(MTK_WIFI6631_DEV *Dev, const uint8_t *Frame, uint32_t FrameLen,
                          uint8_t WlanIdx, bool Is5G) {
  uint32_t total = 32u + FrameLen;
  if (!Dev || !Frame || FrameLen < 24u || total > MTK_WIFI6631_TX_BUF_SIZE) return false;
  if (MtkWifi6631BuildMgmtTxd(Dev->ScratchTx, (uint16_t)FrameLen, WlanIdx, Frame[0], Is5G) == 0u) {
    return false;
  }
  MemCopy(Dev->ScratchTx + 32u, Frame, FrameLen);
  return MtkWifi6631TxRingSend(Dev, MTK_WIFI6631_TX_RING_CMD, Dev->ScratchTx, total, 500u);
}

/* Poll RX0 & RX1 for a specific 802.11 Mgmt subtype from TargetBssid */
static bool WaitMgmtResponse(MTK_WIFI6631_DEV *Dev, const uint8_t TargetBssid[6],
                             uint8_t ExpectFc0, uint8_t *OutBody, uint32_t BodyCap,
                             uint16_t *OutBodyLen, uint32_t TimeoutMs) {
  uint32_t elapsed = 0u;
  uint8_t *rx = Dev->ScratchRx;

  while (elapsed < TimeoutMs) {
    int ringIdx;
    int gotAny = 0;

    for (ringIdx = 0; ringIdx < 2; ++ringIdx) {
      uint32_t rxLen = 0u;
      while (MtkWifi6631RxRingPoll(Dev, ringIdx == 1, rx, MTK_WIFI6631_RX_BUF_SIZE, &rxLen) > 0) {
        uint32_t payOff = 0u, payLen = 0u;
        uint8_t hdrTrans = 0u, pktType = 0u;
        uint32_t rawDw0 = (rxLen >= 4u) ? ReadLe32(rx) : 0u;
        gotAny = 1;
        Dev->LastWaitRxSeen++;
        if (((rawDw0 >> 16) & 0xFFFFu) != 0xE000u) {
          Dev->LastRxDw0 = rawDw0;
        } else if (rxLen >= MTK_WIFI6631_RXD_EVT_HDR_SIZE + 8u) {
          Dev->LastEvtId = rx[MTK_WIFI6631_RXD_EVT_HDR_SIZE + 4u];
        }
        if (!ParseConnac1RxdPayload(rx, rxLen, &payOff, &payLen, &hdrTrans, &pktType)) continue;
        /* Live CONNAC1 soc2_1x1 delivers 802.11 Mgmt frames on RX1 with pktType == 7 (0xEE01xxxx)
         * or RX0 with pktType == 2! */
        if ((pktType != 2u && pktType != 7u) || hdrTrans != 0u || payLen < 26u) continue;
        {
          const uint8_t *mac = rx + payOff;
          if ((mac[0] & 0xFCu) != 0x80u) {
            Dev->LastRxFc0 = (uint32_t)mac[0] | ((uint32_t)mac[1] << 8) | ((uint32_t)payOff << 16);
          }
          if ((mac[0] & 0xFCu) != ExpectFc0) continue;
          /* Match SA (mac+10) or BSSID (mac+16) against TargetBssid */
          if (!BssidEqual(mac + 16u, TargetBssid) && !BssidEqual(mac + 10u, TargetBssid)) continue;
          /* For Authentication Response, require AuthSeq == 2 (AP reply) */
          if (ExpectFc0 == 0xB0u && (payLen < 30u || ReadLe16(mac + 26u) != 2u)) continue;
          {
            uint32_t bodyLen = payLen - 24u;
            if (bodyLen > BodyCap) bodyLen = BodyCap;
            if (OutBody && bodyLen > 0u) MemCopy(OutBody, mac + 24u, bodyLen);
            if (OutBodyLen) *OutBodyLen = (uint16_t)bodyLen;
            return true;
          }
        }
      }
    }

    if (!gotAny) {
      DelayUs(Dev, 1000u);
      elapsed++;
    }
  }
  return false;
}

bool MtkWifi6631ConnectSta(MTK_WIFI6631_DEV *Dev, const MTK_WIFI6631_CONNECT_REQ *Req,
                            MTK_WIFI6631_CONNECT_RESULT *OutRes, uint32_t TimeoutMs) {
  uint8_t *mgmt;
  uint32_t mgmtCap = MTK_WIFI6631_SCAN_REQ_V2_SIZE;
  uint32_t mgmtLen;
  uint16_t bodyOff = 24u;
  uint32_t waitMs = (TimeoutMs >= 600u) ? (TimeoutMs / 2u) : 600u;
  bool gotAuth = false, gotAssoc = false;
  uint32_t attempt;

  if (!Dev || !Req || !OutRes) return false;
  mgmt = Dev->ScratchPay;
  MemZero(OutRes, sizeof(*OutRes));
  OutRes->WlanIdx    = MTK_WIFI6631_WTBL_STA_IDX;
  OutRes->BmcWlanIdx = MTK_WIFI6631_WTBL_BMC_IDX;

  if (Dev->StaConnected) {
    MtkWifi6631DisconnectSta(Dev);
  }
  MtkWifi6631RxBaReset(Dev);
  Dev->LastAssocRspHtCap = 0u;
  Dev->LastRxDw0 = 0u;
  Dev->LastRxFc0 = 0u;
  Dev->LastWaitRxSeen = 0u;
  Dev->LastEvtId = 0u;

  /* 1. Activate AIS STA network with our MAC address (once per firmware session)
   *    and force Continuous Active Mode (CAM = 0) so N9 MCU never sleeps on link up. */
  if (!Dev->StaActivated) {
    if (!MtkWifi6631ActivateStaNetwork(Dev, Req->OwnMac, true)) {
      OutRes->FailStage = 1u;
      return false;
    }
    (void)MtkWifi6631SetPowerSaveProfile(Dev, 0u);
    Dev->StaActivated = 1u;
  }

  /* 2. Request channel privilege for join & settle briefly */
  if (!MtkWifi6631SetChannelPrivilege(Dev, (Req->Channel > 0u) ? Req->Channel : 1u,
                                       Req->Is5G != 0u, false, 5000u)) {
    OutRes->FailStage = 2u;
    return false;
  }
  /* Drain any CH_PRIVILEGE grant event on RX1 (up to 120ms) */
  {
    uint32_t ms;
    for (ms = 0u; ms < 120u; ++ms) {
      uint32_t rxLen = 0u;
      if (MtkWifi6631RxRingPoll(Dev, true, Dev->ScratchRx, MTK_WIFI6631_RX_BUF_SIZE, &rxLen) > 0) {
        if (rxLen >= MTK_WIFI6631_RXD_EVT_HDR_SIZE + 8u &&
            ((ReadLe32(Dev->ScratchRx) >> 16) & 0xFFFFu) == 0xE000u) {
          const uint8_t *ev = Dev->ScratchRx + MTK_WIFI6631_RXD_EVT_HDR_SIZE;
          if (ev[0x04u] == MTK_WIFI6631_EVT_CH_PRIVILEGE) break;
        }
      }
      DelayUs(Dev, 1000u);
    }
  }

  /* 3. Program pre-join BSS info & STA record (STA_STATE_1 = 0, WTBL 5) */
  if (!MtkWifi6631UpdateBssInfo(Dev, Req, false, 0xFEu)) {
    OutRes->FailStage = 3u;
    MtkWifi6631SetChannelPrivilege(Dev, Req->Channel, Req->Is5G != 0u, true, 0u);
    return false;
  }
  if (!MtkWifi6631UpdateStaRec(Dev, Req, 0u, 0u)) {
    OutRes->FailStage = 4u;
    MtkWifi6631SetChannelPrivilege(Dev, Req->Channel, Req->Is5G != 0u, true, 0u);
    return false;
  }

  /* 4. 802.11 Open System Authentication (up to 2 attempts) */
  for (attempt = 0u; attempt < 2u && !gotAuth; ++attempt) {
    mgmtLen = MtkWifi6631BuildAuthReqFrame(mgmt, mgmtCap, Req->Bssid, Req->OwnMac, ++Dev->MgmtSeq);
    if (mgmtLen == 0u || !SendMgmtFrame(Dev, mgmt, mgmtLen, MTK_WIFI6631_WTBL_STA_IDX, Req->Is5G != 0u)) {
      OutRes->FailStage = 5u;
      MtkWifi6631SetChannelPrivilege(Dev, Req->Channel, Req->Is5G != 0u, true, 0u);
      return false;
    }
    if (WaitMgmtResponse(Dev, Req->Bssid, 0xB0u, OutRes->AuthRspBody,
                         sizeof(OutRes->AuthRspBody), &OutRes->AuthRspLen, waitMs / 2u)) {
      if (OutRes->AuthRspLen >= 6u) {
        OutRes->AuthStatusCode = ReadLe16(OutRes->AuthRspBody + 4u);
        gotAuth = true;
      }
    }
  }
  if (!gotAuth || OutRes->AuthStatusCode != 0u) {
    OutRes->FailStage = 6u;
    (void)MtkWifi6631UpdateBssInfo(Dev, Req, false, 0xFEu);
    (void)MtkWifi6631RemoveStaRec(Dev, 0u, MTK_WIFI6631_WTBL_STA_IDX);
    MtkWifi6631SetChannelPrivilege(Dev, Req->Channel, Req->Is5G != 0u, true, 0u);
    return false;
  }

  /* 5. Per wlan_drv_gen4m_6789.ko cnmStaRecChangeState(0->1): DO NOT send CMD 0x13
   * between AuthRsp and AssocReq; WTBL 5 transitions directly to STA_STATE_3 (2) after AssocRsp. */

  /* 6. 802.11 Association Request -> Association Response (up to 2 attempts) */
  for (attempt = 0u; attempt < 2u && !gotAssoc; ++attempt) {
    mgmtLen = MtkWifi6631BuildAssocReqFrame(mgmt, mgmtCap, Req, ++Dev->MgmtSeq, &bodyOff);
    if (mgmtLen == 0u || !SendMgmtFrame(Dev, mgmt, mgmtLen, MTK_WIFI6631_WTBL_STA_IDX, Req->Is5G != 0u)) {
      OutRes->FailStage = 7u;
      (void)MtkWifi6631UpdateBssInfo(Dev, Req, false, 0xFEu);
      (void)MtkWifi6631RemoveStaRec(Dev, 0u, MTK_WIFI6631_WTBL_STA_IDX);
      MtkWifi6631SetChannelPrivilege(Dev, Req->Channel, Req->Is5G != 0u, true, 0u);
      return false;
    }
    if (mgmtLen > bodyOff) {
      uint32_t bl = mgmtLen - bodyOff;
      if (bl > sizeof(OutRes->AssocReqBody)) bl = sizeof(OutRes->AssocReqBody);
      MemCopy(OutRes->AssocReqBody, mgmt + bodyOff, bl);
      OutRes->AssocReqBodyLen = (uint16_t)bl;
    }
    if (WaitMgmtResponse(Dev, Req->Bssid, 0x10u, OutRes->AssocRspBody,
                         sizeof(OutRes->AssocRspBody), &OutRes->AssocRspBodyLen, waitMs / 2u)) {
      if (OutRes->AssocRspBodyLen >= 6u) {
        OutRes->AssocStatusCode = ReadLe16(OutRes->AssocRspBody + 2u);
        OutRes->AssocId         = (uint16_t)(ReadLe16(OutRes->AssocRspBody + 4u) & 0x3FFFu);
        gotAssoc = true;
      }
    }
  }
  if (!gotAssoc || OutRes->AssocStatusCode != 0u) {
    OutRes->FailStage = 8u;
    (void)MtkWifi6631UpdateBssInfo(Dev, Req, false, 0xFEu);
    (void)MtkWifi6631RemoveStaRec(Dev, 0u, MTK_WIFI6631_WTBL_STA_IDX);
    MtkWifi6631SetChannelPrivilege(Dev, Req->Channel, Req->Is5G != 0u, true, 0u);
    return false;
  }

  /* Extract AP HT Cap (IE 45), HT Operation (IE 61), VHT Cap (IE 191), and VHT Operation (IE 192)
   * from AssocRspBody (after 6B fixed fields) */
  Dev->LastAssocRspHtCap    = 0u;
  Dev->LastAssocRspVhtCap   = 0u;
  Dev->LastAssocRspVhtRxMcs = 0xFFFFu;
  Dev->LastAssocRspVhtTxMcs = 0xFFFFu;
  Dev->LastAssocRspHasVht   = 0u;
  Dev->LastAssocRspSco      = 0u;
  Dev->LastAssocRspVhtBw    = 0u;
  Dev->LastAssocRspVhtS1    = 0u;
  Dev->LastAssocRspVhtS2    = 0u;
  {
    uint32_t pos = 6u;
    while (pos + 2u <= OutRes->AssocRspBodyLen) {
      uint8_t tag = OutRes->AssocRspBody[pos];
      uint8_t len = OutRes->AssocRspBody[pos + 1u];
      const uint8_t *val = OutRes->AssocRspBody + pos + 2u;
      if (pos + 2u + (uint32_t)len > OutRes->AssocRspBodyLen) break;
      if (tag == 45u && len >= 3u) {
        uint16_t apHt = ReadLe16(val);
        uint8_t apAmpdu = val[2];
        Dev->LastAssocRspHtCap = ((uint32_t)apAmpdu << 24) | 0x00010000u | (uint32_t)apHt;
      } else if (tag == 61u && len >= 2u) {
        Dev->LastAssocRspSco = (uint8_t)(val[1] & 0x03u); /* 0=SCN, 1=SCA, 3=SCB */
      } else if (tag == 191u && len >= 12u) {
        Dev->LastAssocRspVhtCap   = ReadLe32(val + 0u);
        Dev->LastAssocRspVhtRxMcs = ReadLe16(val + 4u);
        Dev->LastAssocRspVhtTxMcs = ReadLe16(val + 8u);
        Dev->LastAssocRspHasVht   = 1u;
      } else if (tag == 192u && len >= 3u) {
        Dev->LastAssocRspVhtBw = val[0];
        Dev->LastAssocRspVhtS1 = val[1];
        Dev->LastAssocRspVhtS2 = val[2];
      }
      pos += 2u + (uint32_t)len;
    }
  }

  /* 7. Exact stock aisFsmJoinCompleteAction (0x10669c..0x1066ac) + aisUpdateBssInfoForJOIN:
   *    (a) Update WMM EDCA parms (CMD 0x1D)
   *    (b) Update BSS to MEDIA_STATE_CONNECTED (CMD 0x12) BEFORE STA_STATE_3
   *    (c) Advance STA record to STA_STATE_3 (2, Associated) (CMD 0x13, ucStaType=0x41)
   *    (d) Indicate PM BSS connected (CMD 0x16) & enforce CAM active mode (CMD 0x05)
   *    (e) Release join-time channel privilege (CMD 0x1C ABORT) & drain RX1 events */
  Dev->Stage7Gp15[0] = WpdmaRead(Dev, MTK_WIFI6631_DMASHDL_BASE + 0x17Cu);
  (void)MtkWifi6631UpdateWmmParms(Dev, true);
  DelayUs(Dev, 2000u);
  Dev->Stage7Gp15[1] = WpdmaRead(Dev, MTK_WIFI6631_DMASHDL_BASE + 0x17Cu);
  (void)MtkWifi6631UpdateBssInfo(Dev, Req, true, 0u);
  DelayUs(Dev, 2000u);
  Dev->Stage7Gp15[2] = WpdmaRead(Dev, MTK_WIFI6631_DMASHDL_BASE + 0x17Cu);
  (void)MtkWifi6631UpdateStaRec(Dev, Req, 2u, OutRes->AssocId);
  DelayUs(Dev, 5000u);
  Dev->Stage7Gp15[3] = WpdmaRead(Dev, MTK_WIFI6631_DMASHDL_BASE + 0x17Cu);
  (void)MtkWifi6631PmIndicateBssConnected(Dev, OutRes->AssocId, 100u, 1u);
  DelayUs(Dev, 2000u);
  Dev->Stage7Gp15[4] = WpdmaRead(Dev, MTK_WIFI6631_DMASHDL_BASE + 0x17Cu);
  (void)MtkWifi6631SetPowerSaveProfile(Dev, 0u);
  DelayUs(Dev, 2000u);
  Dev->Stage7Gp15[5] = WpdmaRead(Dev, MTK_WIFI6631_DMASHDL_BASE + 0x17Cu);
  (void)MtkWifi6631SetChannelPrivilege(Dev, Req->Channel, Req->Is5G != 0u, true, 0u);
  DelayUs(Dev, 2000u);
  Dev->Stage7Gp15[6] = WpdmaRead(Dev, MTK_WIFI6631_DMASHDL_BASE + 0x17Cu);
  {
    uint32_t d, tmpLen = 0u;
    for (d = 0u; d < 16u; ++d) {
      if (MtkWifi6631RxRingPoll(Dev, true, Dev->ScratchRx, MTK_WIFI6631_RX_BUF_SIZE, &tmpLen) <= 0) break;
    }
  }
  Dev->Stage7Gp15[7] = WpdmaRead(Dev, MTK_WIFI6631_DMASHDL_BASE + 0x17Cu);

  Dev->StaConnected = 1u;
  MtkWifi6631ResetTxSlots(Dev);
  Dev->StaWlanIdx   = MTK_WIFI6631_WTBL_STA_IDX;
  Dev->StaBmcIdx    = MTK_WIFI6631_WTBL_BMC_IDX;
  MemCopy(Dev->StaBssid, Req->Bssid, 6u);
  MemCopy(Dev->StaOwnMac, Req->OwnMac, 6u);
  Dev->StaChannel   = (Req->Channel > 0u) ? Req->Channel : 1u;
  Dev->StaIs5G      = Req->Is5G;
  Dev->StaAid       = OutRes->AssocId;

  OutRes->Connected = 1u;
  OutRes->FailStage = 0u;
  return true;
}

bool MtkWifi6631DisconnectSta(MTK_WIFI6631_DEV *Dev) {
  MTK_WIFI6631_CONNECT_REQ clrReq;
  uint8_t abortPay[4];
  uint32_t pktLen;
  bool okBss, okRm;

  if (!Dev) return false;

  MemZero(&clrReq, sizeof(clrReq));
  MemCopy(clrReq.Bssid, Dev->StaBssid, 6u);
  MemCopy(clrReq.OwnMac, Dev->StaOwnMac, 6u);
  clrReq.Channel = Dev->StaChannel ? Dev->StaChannel : 1u;
  clrReq.Is5G    = Dev->StaIs5G;

  /* Exact stock aisFsmDisconnect (0x10165c..0x1016f0) + wlanSetRemoveKey (0x35334) + cnmStaRecFree (0x11c178):
   * 0) Remove stale pairwise (WTBL 5) & group (WTBL 4, keyId 1 & 2) cipher keys so AP #2 starts clean
   * 1) CMD 0x17 BSS_ABORT {ucBssIndex=0, 0, 0, 0}
   * 2) CMD 0x12 UpdateBssInfo(DISCONNECTED, StaRecIdx=0xFE)
   * 3) CMD 0x14 RemoveStaRec(ucIndex=0, ucWlanIndex=5) */
  if ((Dev->StaBssid[0] | Dev->StaBssid[1] | Dev->StaBssid[2] |
       Dev->StaBssid[3] | Dev->StaBssid[4] | Dev->StaBssid[5]) != 0u) {
    (void)MtkWifi6631SetCipherKey(Dev, false, true,  false, MTK_WIFI6631_CIPHER_NONE, 0u, Dev->StaBssid, NULL, 0u);
    (void)MtkWifi6631SetCipherKey(Dev, false, false, false, MTK_WIFI6631_CIPHER_NONE, 1u, Dev->StaBssid, NULL, 0u);
    (void)MtkWifi6631SetCipherKey(Dev, false, false, false, MTK_WIFI6631_CIPHER_NONE, 2u, Dev->StaBssid, NULL, 0u);
  }
  MemZero(abortPay, sizeof(abortPay));
  pktLen = MtkWifi6631BuildWifiCmd(Dev->ScratchTx, MTK_WIFI6631_TX_BUF_SIZE,
                                    MTK_WIFI6631_CMD_BSS_ABORT, 0u, 1u,
                                    ++Dev->CmdSeq, abortPay, sizeof(abortPay));
  if (pktLen > 0u) {
    (void)MtkWifi6631TxRingSend(Dev, MTK_WIFI6631_TX_RING_CMD, Dev->ScratchTx, pktLen, 500u);
  }
  okBss = MtkWifi6631UpdateBssInfo(Dev, &clrReq, false, 0xFEu);
  okRm  = MtkWifi6631RemoveStaRec(Dev, 0u, MTK_WIFI6631_WTBL_STA_IDX);
  {
    uint32_t d, tmpLen = 0u;
    for (d = 0u; d < 32u; ++d) {
      if (MtkWifi6631RxRingPoll(Dev, false, Dev->ScratchRx, MTK_WIFI6631_RX_BUF_SIZE, &tmpLen) <= 0) break;
    }
    for (d = 0u; d < 32u; ++d) {
      if (MtkWifi6631RxRingPoll(Dev, true, Dev->ScratchRx, MTK_WIFI6631_RX_BUF_SIZE, &tmpLen) <= 0) break;
    }
  }

  Dev->StaConnected = 0u;
  Dev->StaAid       = 0u;
  MtkWifi6631RxBaReset(Dev);
  MtkWifi6631ResetTxSlots(Dev);
  return okBss && okRm;
}

void MtkWifi6631ResetTxSlots(MTK_WIFI6631_DEV *Dev) {
  uint32_t i;
  if (!Dev) return;
  for (i = 0u; i < MTK_WIFI6631_MAX_RING_DESCS; ++i) {
    Dev->TxSlotBusy[i] = 0u;
  }
  Dev->TxTokenStallTicks    = 0u;
  Dev->LastTxFreeSeenAtTick = Dev->TxFreeDoneCount;
}

bool MtkWifi6631CanSendDataEth(MTK_WIFI6631_DEV *Dev) {
  MTK_WIFI6631_DMA_RING *ring;
  uint32_t idx;
  if (!Dev || !Dev->StaConnected) return false;
  ring = &Dev->TxDataRing;
  if (!ring->DescVa || !ring->BufVa || ring->Count == 0u || ring->Count > MTK_WIFI6631_MAX_RING_DESCS) {
    return false;
  }
  idx = ring->Cidx;
  if (idx >= ring->Count || Dev->TxSlotBusy[idx] != 0u) return false;
  if (Dev->Ops.CacheInv) {
    Dev->Ops.CacheInv(Dev->Ops.Ctx, &ring->DescVa[idx], sizeof(MTK_WIFI6631_WPDMA_DESC));
  }
  return (ring->DescVa[idx].Ctrl0 & 0x80000000u) != 0u;
}

bool MtkWifi6631TxWatchdogTick(MTK_WIFI6631_DEV *Dev) {
  uint32_t idx;
  if (!Dev || !Dev->StaConnected || Dev->TxDataRing.Count == 0u ||
      Dev->TxDataRing.Count > MTK_WIFI6631_MAX_RING_DESCS) {
    return false;
  }
  idx = Dev->TxDataRing.Cidx;
  if (idx < Dev->TxDataRing.Count && Dev->TxSlotBusy[idx] != 0u) {
    if (Dev->TxFreeDoneCount == Dev->LastTxFreeSeenAtTick) {
      Dev->TxTokenStallTicks++;
      if (Dev->TxTokenStallTicks >= 20u) {
        /* 500ms without any TX_FREE_DONE while TX0 head slot is blocked: recover like halReturnTimeoutMsduToken */
        MtkWifi6631ResetTxSlots(Dev);
        Dev->TxTokenStallResets++;
        return true;
      }
    } else {
      Dev->LastTxFreeSeenAtTick = Dev->TxFreeDoneCount;
      Dev->TxTokenStallTicks    = 0u;
    }
  } else {
    Dev->LastTxFreeSeenAtTick = Dev->TxFreeDoneCount;
    Dev->TxTokenStallTicks    = 0u;
  }
  return false;
}

bool MtkWifi6631SendEthFrame(MTK_WIFI6631_DEV *Dev, const uint8_t *EthFrame,
                              uint32_t EthLen, bool Protected, bool ForceCmdRing) {
  uint16_t etherType;
  bool isEapol;

  if (!Dev || !EthFrame || EthLen < 14u || EthLen > MTK_WIFI6631_MAX_ETH_FRAME) return false;
  if (!Dev->StaConnected) return false;

  etherType = (uint16_t)(((uint16_t)EthFrame[12] << 8) | (uint16_t)EthFrame[13]);
  isEapol   = (etherType == 0x888Eu);

  /* EAPOL (0x888E) and forced security frames go over TX Ring 15 (exact nic_txd_v1_compose_security_frame) */
  if (isEapol || ForceCmdRing) {
    MTK_WIFI6631_DMA_RING *ring = &Dev->TxCmdRing;
    uint32_t total = 32u + EthLen;
    uint32_t idx, next_idx;
    uint8_t *buf;
    uint64_t bpa;
    uint32_t spin;

    if (!ring->DescVa || !ring->BufVa || total > ring->BufStride || ring->Count == 0u) return false;
    idx = ring->Cidx;
    for (spin = 0u; spin < 20u; ++spin) {
      if (Dev->Ops.CacheInv) Dev->Ops.CacheInv(Dev->Ops.Ctx, &ring->DescVa[idx], sizeof(MTK_WIFI6631_WPDMA_DESC));
      if ((ring->DescVa[idx].Ctrl0 & 0x80000000u) != 0u) break;
      DelayUs(Dev, 10u);
    }
    if ((ring->DescVa[idx].Ctrl0 & 0x80000000u) == 0u) return false;

    buf = ring->BufVa + (size_t)idx * ring->BufStride;
    bpa = ring->BufPa + (uint64_t)idx * (uint64_t)ring->BufStride;
    MtkWifi6631BuildSecEthTxd(buf, (uint16_t)EthLen, Dev->StaWlanIdx, Protected, Dev->StaIs5G != 0u);
    MemCopy(buf + 32u, EthFrame, EthLen);
    if (Dev->Ops.CacheFlush) Dev->Ops.CacheFlush(Dev->Ops.Ctx, buf, total);

    ring->DescVa[idx].Sdp0  = (uint32_t)(bpa & 0xFFFFFFFFULL);
    ring->DescVa[idx].Ctrl0 = 0x40000000u | ((total & 0x3FFFu) << 16);
    ring->DescVa[idx].Sdp1  = 0u;
    ring->DescVa[idx].Ctrl1 = (uint32_t)((bpa >> 32) & 0xFu);
    if (Dev->Ops.CacheFlush) Dev->Ops.CacheFlush(Dev->Ops.Ctx, &ring->DescVa[idx], sizeof(MTK_WIFI6631_WPDMA_DESC));

    next_idx = (idx + 1u) % ring->Count;
    ring->Cidx = next_idx;
    WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_TX_CMD_BASE + 0x08u, next_idx);
    Dev->TxCmdCount++;
    if (isEapol) Dev->TxEapolCount++;
    else         Dev->TxDataCount++;
    return true;
  }

  /* Normal 802.3 Data (ARP/IPv4/DHCP/ICMP/TCP/UDP) -> Cut-Through TX Ring 0 (32B TXD + 32B TXP -> PayloadPa) */
  {
    MTK_WIFI6631_DMA_RING *ring = &Dev->TxDataRing;
    uint32_t idx, next_idx;
    uint8_t *buf;
    uint64_t bpa;
    uint16_t tokenId;

    if (!ring->DescVa || !ring->BufVa || 64u + EthLen > ring->BufStride ||
        ring->Count == 0u || ring->Count > MTK_WIFI6631_MAX_RING_DESCS) {
      return false;
    }
    idx = ring->Cidx;
    if (idx >= ring->Count) return false;

    /* 1-to-1 Cut-Through buffer ownership: never overwrite PayloadPa before N9 returns TX_FREE_DONE
     * for tokenId==idx, and never busy-spin at DISPATCH_LEVEL — return false so NetAdapterCx applies
     * zero-drop backpressure until RX1 TX_FREE_DONE frees the slot. */
    if (Dev->TxSlotBusy[idx] != 0u) {
      Dev->TxRingBusyCount++;
      return false;
    }
    if (Dev->Ops.CacheInv) Dev->Ops.CacheInv(Dev->Ops.Ctx, &ring->DescVa[idx], sizeof(MTK_WIFI6631_WPDMA_DESC));
    if ((ring->DescVa[idx].Ctrl0 & 0x80000000u) == 0u) {
      Dev->Tx0LastDesc0 = ring->DescVa[idx].Ctrl0;
      Dev->Tx0FailCount++;
      return false;
    }

    buf = ring->BufVa + (size_t)idx * ring->BufStride;
    bpa = ring->BufPa + (uint64_t)idx * (uint64_t)ring->BufStride;
    tokenId = (uint16_t)idx;
    Dev->TxDataTokenSeq++;

    MtkWifi6631BuildDataEthTxdTxp(buf, (uint16_t)EthLen, Dev->StaWlanIdx, Protected,
                                   tokenId, bpa + 64ULL);
    if (Dev->TxDataFixedRate != 0u) {
      bool isMc = ((EthFrame[0] & 0x01u) != 0u);
      uint16_t rateCode = Dev->StaIs5G ? 0x004Bu : 0x0000u; /* Basic: 6M OFDM (5G) / 1M CCK (2.4G) */
      if (!isMc) {
        if (Dev->TxDataFixedRate == 2u)      rateCode = 0x0049u; /* 24 Mbps OFDM */
        else if (Dev->TxDataFixedRate == 3u) rateCode = 0x004Cu; /* 54 Mbps OFDM */
        else if (Dev->TxDataFixedRate == 4u) rateCode = 0x0087u; /* HT-MM MCS 7 (65 Mbps) */
        else if (Dev->TxDataFixedRate == 5u) rateCode = 0x0085u; /* HT-MM MCS 5 (52 Mbps) */
      }
      buf[0x0Bu] |= 0x80u; /* FixedRate */
      WriteLe16(buf + 0x1Au, rateCode);
    }
    MemCopy(buf + 64u, EthFrame, EthLen);
    /* Mark slot busy BEFORE posting descriptor + CIDX so TX_FREE_DONE on RX1 cannot race ahead */
    Dev->TxSlotBusy[idx] = 1u;
    if (Dev->Ops.CacheFlush) Dev->Ops.CacheFlush(Dev->Ops.Ctx, buf, 64u + EthLen);

    /* halWpdmaFillTxRing: SDL0 = 0x40 (32B TXD + 32B TXP), LS0=1, DDONE=0 */
    ring->DescVa[idx].Sdp0  = (uint32_t)(bpa & 0xFFFFFFFFULL);
    ring->DescVa[idx].Ctrl0 = 0x40000000u | (0x40u << 16);
    ring->DescVa[idx].Sdp1  = 0u;
    ring->DescVa[idx].Ctrl1 = (uint32_t)((bpa >> 32) & 0xFu);
    if (Dev->Ops.CacheFlush) Dev->Ops.CacheFlush(Dev->Ops.Ctx, &ring->DescVa[idx], sizeof(MTK_WIFI6631_WPDMA_DESC));

    next_idx = (idx + 1u) % ring->Count;
    ring->Cidx = next_idx;
    WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_TX_RING0_CIDX, next_idx);
    Dev->TxDataCount++;
    return true;
  }
}

void MtkWifi6631CommitRxRings(MTK_WIFI6631_DEV *Dev, uint32_t DirtyRings) {
  if (!Dev || DirtyRings == 0u) return;
  if ((DirtyRings & 0x01u) != 0u && Dev->RxDataRing.Count > 0u) {
    WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_RX_RING0_CIDX, Dev->RxDataRing.Cidx);
  }
  if ((DirtyRings & 0x02u) != 0u && Dev->RxEvtRing.Count > 0u) {
    WpdmaWrite(Dev, MTK_WIFI6631_WPDMA_RX_RING1_BASE + 0x08u, Dev->RxEvtRing.Cidx);
  }
}

/* ==================== Software RX Block Ack Reordering (CONNAC1) ==================== */

void MtkWifi6631RxBaReset(MTK_WIFI6631_DEV *Dev) {
  if (!Dev || !Dev->RxBa) return;
  MemZero(Dev->RxBa, sizeof(MTK_WIFI6631_RX_BA_STATE));
}

static void RxBaHandleAddBa(MTK_WIFI6631_DEV *Dev, const uint8_t *Ev, uint32_t EvLen) {
  uint8_t staRecIdx, tid;
  uint16_t baParam, winSize, winStart;
  MTK_WIFI6631_RX_BA_TID *t;

  if (!Dev || !Dev->RxBa || !Ev || EvLen < 0x14u) return;
  /* Exact qmHandleEventRxAddBa (wlan_drv_gen4m_6789.ko 0x656c4..0x65710):
   *   ev[0x0C] = ucStaRecIdx (0 for AP STA rec)
   *   ev[0x0E..0x0F] = u2BaParam (TID = bits[5:2], WinSize = bits[15:6])
   *   ev[0x12..0x13] = u2WinStartSeqNum (WinStart = bits[15:4]) */
  staRecIdx = Ev[0x0Cu];
  if (staRecIdx != 0u) return;
  baParam  = ReadLe16(Ev + 0x0Eu);
  tid      = (uint8_t)((baParam >> 2) & 0x0Fu);
  winSize  = (uint16_t)((baParam >> 6) & 0x03FFu);
  winStart = (uint16_t)((ReadLe16(Ev + 0x12u) >> 4) & MTK_WIFI6631_RX_BA_SN_MASK);
  if (tid >= MTK_WIFI6631_RX_BA_MAX_TIDS) return;
  if (winSize == 0u) winSize = 1u;
  if (winSize > MTK_WIFI6631_RX_BA_WIN_MAX) winSize = MTK_WIFI6631_RX_BA_WIN_MAX;

  t = &Dev->RxBa->Tid[tid];
  MemZero(t, sizeof(*t));
  t->Valid      = 1u;
  t->WinSize    = winSize;
  t->WinStart   = winStart;
  t->FlushUntil = winStart;
  Dev->LastRxBaInfo = ((uint32_t)tid << 24) | ((uint32_t)winSize << 16) | (uint32_t)winStart;
  Dev->RxBaAddCount++;
}

static void RxBaHandleDelBa(MTK_WIFI6631_DEV *Dev, const uint8_t *Ev, uint32_t EvLen) {
  uint8_t staRecIdx, tid;
  MTK_WIFI6631_RX_BA_TID *t;

  if (!Dev || !Dev->RxBa || !Ev || EvLen < 0x0Eu) return;
  /* Exact qmHandleEventRxDelBa (wlan_drv_gen4m_6789.ko 0x65a14..0x65a50):
   *   ev[0x0C] = ucStaRecIdx, ev[0x0D] = ucTid */
  staRecIdx = Ev[0x0Cu];
  tid       = Ev[0x0Du];
  if (staRecIdx != 0u || tid >= MTK_WIFI6631_RX_BA_MAX_TIDS) return;

  t = &Dev->RxBa->Tid[tid];
  if (!t->Valid) return;
  Dev->RxBaDelCount++;
  if (t->BufferedCount == 0u && t->HasOverflow == 0u) {
    t->Valid      = 0u;
    t->PendingDel = 0u;
  } else {
    t->PendingDel = 1u;
    t->FlushUntil = (uint16_t)((t->WinStart + t->WinSize) & MTK_WIFI6631_RX_BA_SN_MASK);
  }
}

static void RxBaHandleBar(MTK_WIFI6631_DEV *Dev, const uint8_t *Mac, uint32_t MacLen) {
  uint8_t tid;
  uint16_t startSn, diffWin, diffFlush;
  MTK_WIFI6631_RX_BA_TID *t;

  if (!Dev || !Dev->RxBa || !Mac || MacLen < 20u) return;
  /* Exact qmProcessBarFrame (wlan_drv_gen4m_6789.ko 0x64258..0x642dc):
   *   fc0 == 0x84, TA at Mac+0x0A, TID = ReadLe16(Mac+0x10) >> 12,
   *   StartSn = ReadLe16(Mac+0x12) >> 4 */
  if (Mac[0] != 0x84u) return;
  if (!BssidEqual(Mac + 10u, Dev->StaBssid)) return;
  tid     = (uint8_t)(ReadLe16(Mac + 0x10u) >> 12);
  startSn = (uint16_t)((ReadLe16(Mac + 0x12u) >> 4) & MTK_WIFI6631_RX_BA_SN_MASK);
  if (tid >= MTK_WIFI6631_RX_BA_MAX_TIDS) return;

  t = &Dev->RxBa->Tid[tid];
  if (!t->Valid) return;
  Dev->RxBaBarCount++;
  diffWin   = (uint16_t)((startSn - t->WinStart) & MTK_WIFI6631_RX_BA_SN_MASK);
  diffFlush = (uint16_t)((startSn - t->FlushUntil) & MTK_WIFI6631_RX_BA_SN_MASK);
  if (diffWin > 0u && diffWin < 2048u && diffFlush > 0u && diffFlush < 2048u) {
    t->FlushUntil = startSn;
  }
}

static bool ExtractConnac1RxBaMeta(const uint8_t *RxBuf, uint32_t RxLen,
                                   uint8_t *OutWlanIdx, uint8_t *OutTid,
                                   uint16_t *OutSn, bool *OutHasSn) {
  uint32_t dw0, payOff = 0u, payLen = 0u;
  uint8_t hdrTrans = 0u, pktType = 0u;

  if (!RxBuf || RxLen < MTK_WIFI6631_RXD_EVT_HDR_SIZE) return false;
  dw0 = ReadLe32(RxBuf);
  /* Exact nic_rxd_v1_fill_rfb (0x57410, 0x57494) + qmProcessPktWithReordering (0x640f4..0x64108):
   *   WlanIdx = RxBuf[0x08], TID = RxBuf[0x09] & 0x0F,
   *   Group4 valid = dw0 bit 28 (RxBuf+2 bit 12) at RxBuf+0x14 -> SN = ReadLe16(g4 + 0x08) >> 4 */
  *OutWlanIdx = RxBuf[0x08u];
  *OutTid     = (uint8_t)(RxBuf[0x09u] & 0x0Fu);
  *OutSn      = 0u;
  *OutHasSn   = false;

  if ((dw0 & (1u << 28)) != 0u && RxLen >= MTK_WIFI6631_RXD_EVT_HDR_SIZE + 16u) {
    *OutSn    = (uint16_t)((ReadLe16(RxBuf + MTK_WIFI6631_RXD_EVT_HDR_SIZE + 8u) >> 4) & MTK_WIFI6631_RX_BA_SN_MASK);
    *OutHasSn = true;
    return true;
  }
  if (ParseConnac1RxdPayload(RxBuf, RxLen, &payOff, &payLen, &hdrTrans, &pktType) &&
      hdrTrans == 0u && payLen >= 24u) {
    *OutSn    = (uint16_t)((ReadLe16(RxBuf + payOff + 22u) >> 4) & MTK_WIFI6631_RX_BA_SN_MASK);
    *OutHasSn = true;
    return true;
  }
  return true;
}

static int RxBaPopReady(MTK_WIFI6631_DEV *Dev, uint8_t *OutEth, uint32_t OutCap, uint32_t *OutEthLen) {
  uint32_t tid;
  if (!Dev || !Dev->RxBa || !OutEth || !OutEthLen) return 0;

  for (tid = 0u; tid < MTK_WIFI6631_RX_BA_MAX_TIDS; ++tid) {
    MTK_WIFI6631_RX_BA_TID *t = &Dev->RxBa->Tid[tid];
    if (!t->Valid) continue;

    for (;;) {
      uint32_t slot = t->WinStart & (MTK_WIFI6631_RX_BA_WIN_MAX - 1u);
      bool flushing = (t->WinStart != t->FlushUntil);

      if (t->Occupied[slot] != 0u) {
        uint16_t len = t->Len[slot];
        bool okCopy = (len >= 14u && len <= OutCap);
        /* Copy out BEFORE releasing/reusing Data[slot] for Overflow! */
        if (okCopy) {
          MemCopy(OutEth, t->Data[slot], len);
          *OutEthLen = len;
        }
        t->Occupied[slot] = 0u;
        if (t->BufferedCount > 0u) t->BufferedCount--;
        t->WinStart = (uint16_t)((t->WinStart + 1u) & MTK_WIFI6631_RX_BA_SN_MASK);
        if (!flushing) {
          t->FlushUntil = t->WinStart;
        }
        if (t->HasOverflow != 0u) {
          uint16_t odiff = (uint16_t)((t->OverflowSn - t->WinStart) & MTK_WIFI6631_RX_BA_SN_MASK);
          if (odiff < t->WinSize) {
            uint32_t oslot = t->OverflowSn & (MTK_WIFI6631_RX_BA_WIN_MAX - 1u);
            if (t->Occupied[oslot] == 0u) {
              MemCopy(t->Data[oslot], t->OverflowData, t->OverflowLen);
              t->Len[oslot]      = t->OverflowLen;
              t->Occupied[oslot] = 1u;
              t->BufferedCount++;
            }
            t->HasOverflow = 0u;
          }
        }
        if (t->BufferedCount > 0u) {
          t->FirstHoleMs = Dev->RxNowMs;
        } else if (t->PendingDel != 0u && t->WinStart == t->FlushUntil && t->HasOverflow == 0u) {
          t->Valid      = 0u;
          t->PendingDel = 0u;
        }
        if (okCopy) return 1;
        continue;
      }

      if (flushing) {
        if (t->BufferedCount == 0u) {
          /* O(1) skip when no buffered frames remain in window */
          t->WinStart = t->FlushUntil;
        } else {
          t->WinStart = (uint16_t)((t->WinStart + 1u) & MTK_WIFI6631_RX_BA_SN_MASK);
        }
        continue;
      }

      if (t->HasOverflow != 0u) {
        uint16_t odiff = (uint16_t)((t->OverflowSn - t->WinStart) & MTK_WIFI6631_RX_BA_SN_MASK);
        if (odiff < t->WinSize) {
          uint32_t oslot = t->OverflowSn & (MTK_WIFI6631_RX_BA_WIN_MAX - 1u);
          if (t->Occupied[oslot] == 0u) {
            MemCopy(t->Data[oslot], t->OverflowData, t->OverflowLen);
            t->Len[oslot]      = t->OverflowLen;
            t->Occupied[oslot] = 1u;
            t->BufferedCount++;
            if (t->BufferedCount == 1u) t->FirstHoleMs = Dev->RxNowMs;
          }
          t->HasOverflow = 0u;
          if (odiff == 0u) continue;
        } else {
          t->WinStart   = (uint16_t)((t->OverflowSn - t->WinSize + 1u) & MTK_WIFI6631_RX_BA_SN_MASK);
          t->FlushUntil = t->WinStart;
          continue;
        }
      }

      if (t->PendingDel != 0u && t->BufferedCount == 0u) {
        t->Valid      = 0u;
        t->PendingDel = 0u;
      }
      break;
    }
  }
  return 0;
}

/* Process a received unicast Ethernet frame (already in OutEth[0..EthLen-1]) through
 * the TID's RX BA reorder window.
 * Returns 1 if OutEth holds a frame ready for immediate delivery, 0 if buffered/dropped. */
static int RxBaProcessFrame(MTK_WIFI6631_DEV *Dev, uint8_t Tid, uint16_t Sn,
                            uint8_t *OutEth, uint32_t OutCap, uint32_t *OutEthLen) {
  MTK_WIFI6631_RX_BA_TID *t = &Dev->RxBa->Tid[Tid];
  uint32_t ethLen = *OutEthLen;
  uint16_t diff = (uint16_t)((Sn - t->WinStart) & MTK_WIFI6631_RX_BA_SN_MASK);

  /* Case 1: In-order fast path (zero extra memcpy!) */
  if (diff == 0u && t->WinStart == t->FlushUntil && t->HasOverflow == 0u) {
    t->WinStart   = (uint16_t)((t->WinStart + 1u) & MTK_WIFI6631_RX_BA_SN_MASK);
    t->FlushUntil = t->WinStart;
    if (t->BufferedCount > 0u) {
      t->FirstHoleMs = Dev->RxNowMs;
    }
    return 1;
  }

  /* Case 2: Old duplicate (FallBehind: diff >= 2048) */
  if (diff >= 2048u) {
    Dev->RxBaDupDropCount++;
    *OutEthLen = 0u;
    return 0;
  }

  /* Case 3: Inside reorder window (0 < diff < WinSize) */
  if (diff < t->WinSize) {
    uint32_t slot = Sn & (MTK_WIFI6631_RX_BA_WIN_MAX - 1u);
    if (t->Occupied[slot] != 0u) {
      Dev->RxBaDupDropCount++;
      *OutEthLen = 0u;
      return 0;
    }
    if (ethLen <= MTK_WIFI6631_MAX_ETH_FRAME) {
      MemCopy(t->Data[slot], OutEth, ethLen);
      t->Len[slot]      = (uint16_t)ethLen;
      t->Occupied[slot] = 1u;
      t->BufferedCount++;
      if (t->BufferedCount == 1u) {
        t->FirstHoleMs = Dev->RxNowMs;
      }
      Dev->RxBaReorderCount++;
    }
    *OutEthLen = 0u;
    return 0;
  }

  /* Case 4: Ahead of window (WinSize <= diff < 2048) — advance window & flush older slots safely */
  {
    uint16_t targetStart = (uint16_t)((Sn - t->WinSize + 1u) & MTK_WIFI6631_RX_BA_SN_MASK);
    uint16_t flushDiff   = (uint16_t)((targetStart - t->FlushUntil) & MTK_WIFI6631_RX_BA_SN_MASK);
    if (flushDiff > 0u && flushDiff < 2048u) {
      t->FlushUntil = targetStart;
    }
    if (ethLen <= MTK_WIFI6631_MAX_ETH_FRAME) {
      MemCopy(t->OverflowData, OutEth, ethLen);
      t->OverflowSn  = Sn;
      t->OverflowLen = (uint16_t)ethLen;
      t->HasOverflow = 1u;
      Dev->RxBaReorderCount++;
    }
    *OutEthLen = 0u;
    return RxBaPopReady(Dev, OutEth, OutCap, OutEthLen);
  }
}

bool MtkWifi6631RxBaTick(MTK_WIFI6631_DEV *Dev, uint32_t NowMs) {
  uint32_t tid;
  bool anyFlushed = false;
  if (!Dev || !Dev->RxBa) return false;
  Dev->RxNowMs = NowMs;

  for (tid = 0u; tid < MTK_WIFI6631_RX_BA_MAX_TIDS; ++tid) {
    MTK_WIFI6631_RX_BA_TID *t = &Dev->RxBa->Tid[tid];
    if (!t->Valid || t->BufferedCount == 0u) continue;
    if (t->WinStart != t->FlushUntil || t->HasOverflow != 0u) {
      anyFlushed = true;
      continue;
    }
    if ((uint32_t)(NowMs - t->FirstHoleMs) >= MTK_WIFI6631_RX_BA_TIMEOUT_MS) {
      uint16_t step;
      for (step = 1u; step < t->WinSize; ++step) {
        uint16_t cand = (uint16_t)((t->WinStart + step) & MTK_WIFI6631_RX_BA_SN_MASK);
        if (t->Occupied[cand & (MTK_WIFI6631_RX_BA_WIN_MAX - 1u)] != 0u) {
          t->FlushUntil = cand;
          Dev->RxBaTimeoutCount++;
          anyFlushed = true;
          break;
        }
      }
    }
  }
  return anyFlushed;
}

static void CountDeliveredEth(MTK_WIFI6631_DEV *Dev, const uint8_t *Eth, uint32_t EthLen) {
  Dev->RxEthCount++;
  if (EthLen >= 14u && Eth[12] == 0x88u && Eth[13] == 0x8Eu) {
    Dev->RxEapolCount++;
  }
}

/* Drain ready RX BA frames first, then RX1 (MCU events: RX_ADDBA/RX_DELBA/TX_FREE_DONE),
 * then RX0 (data & BAR frames). Checking RX1 before RX0 guarantees EVENT_ID_RX_ADDBA is
 * processed before the A-MPDU burst that immediately follows it on RX0.
 * Returns: 1 if an 802.3 Ethernet frame was produced, 0 if none available, -1 on AP deauth/disassoc. */
static int PollRxEthFrameInternal(MTK_WIFI6631_DEV *Dev, uint8_t *OutEth,
                                  uint32_t OutCap, uint32_t *OutEthLen,
                                  bool *OutIsDeauth, bool DeferCidx,
                                  uint32_t *DirtyRings) {
  uint8_t *rx;
  int pass;
  uint32_t budget;

  if (OutEthLen) *OutEthLen = 0u;
  if (OutIsDeauth) *OutIsDeauth = false;
  if (!Dev || !OutEth || !OutEthLen) return 0;

  /* 0. Deliver any already-ordered/flushed frame from SW RX BA reorder buffer */
  if (RxBaPopReady(Dev, OutEth, OutCap, OutEthLen) > 0) {
    CountDeliveredEth(Dev, OutEth, *OutEthLen);
    return 1;
  }

  rx = Dev->ScratchRx;
  /* Pass 0: RX1 (events/TX_FREE_DONE/mgmt); Pass 1: RX0 (data/BAR/mgmt) */
  for (pass = 0; pass < 2; ++pass) {
    bool useEvt = (pass == 0);
    uint32_t maxBudget = useEvt ? 96u : 64u;
    for (budget = 0u; budget < maxBudget; ++budget) {
      uint32_t rxLen = 0u;
      bool isDeauth = false;
      uint32_t dw0 = 0u;
      int r = RxRingPollInternal(Dev, useEvt, rx, MTK_WIFI6631_RX_BUF_SIZE, &rxLen, DeferCidx);
      if (r <= 0) break;
      if (DeferCidx && DirtyRings) {
        *DirtyRings |= (useEvt ? 0x02u : 0x01u);
      }

      if (rxLen >= 4u) {
        dw0 = ReadLe32(rx);
        /* MCU Event frame (0xE000xxxx on RX1): handle RX_ADDBA / RX_DELBA */
        if (((dw0 >> 16) & 0xFFFFu) == 0xE000u) {
          if (rxLen >= MTK_WIFI6631_RXD_EVT_HDR_SIZE + 8u) {
            const uint8_t *ev = rx + MTK_WIFI6631_RXD_EVT_HDR_SIZE;
            uint32_t evLen = rxLen - MTK_WIFI6631_RXD_EVT_HDR_SIZE;
            uint8_t evId = ev[0x04u];
            Dev->LastEvtId = evId;
            if (evId == MTK_WIFI6631_EVT_RX_ADDBA) {
              RxBaHandleAddBa(Dev, ev, evLen);
            } else if (evId == MTK_WIFI6631_EVT_RX_DELBA) {
              RxBaHandleDelBa(Dev, ev, evLen);
              if (RxBaPopReady(Dev, OutEth, OutCap, OutEthLen) > 0) {
                CountDeliveredEth(Dev, OutEth, *OutEthLen);
                return 1;
              }
            }
          }
          continue;
        }
      }

      if (MtkWifi6631ParseRxEthFrame(rx, rxLen, OutEth, OutCap, OutEthLen, &isDeauth)) {
        Dev->LastRxDataDw0 = dw0;
        if ((dw0 & (1u << 27)) != 0u && (OutEth[0] & 0x01u) == 0u &&
            (*OutEthLen >= 1000u || (Dev->LastRxG3Dw0 == 0u && *OutEthLen >= 100u))) {
          /* Capture CONNAC1 RXD Group 3 (RXV1_0/RXV1_1) on full-size TCP data frames */
          uint32_t g3Off = MTK_WIFI6631_RXD_EVT_HDR_SIZE;
          if (dw0 & (1u << 28)) g3Off += 16u; /* Group 4 */
          if (dw0 & (1u << 25)) g3Off += 16u; /* Group 1 */
          if (dw0 & (1u << 26)) g3Off += 8u;  /* Group 2 */
          if (g3Off + 8u <= rxLen) {
            Dev->LastRxG3Dw0 = ReadLe32(rx + g3Off + 0u);
            Dev->LastRxG3Dw1 = ReadLe32(rx + g3Off + 4u);
          }
        }
        if (Dev->RxBa && *OutEthLen >= 14u && (OutEth[0] & 0x01u) == 0u) {
          uint8_t wlanIdx = 0u, tid = 0u;
          uint16_t sn = 0u;
          bool hasSn = false;
          if (ExtractConnac1RxBaMeta(rx, rxLen, &wlanIdx, &tid, &sn, &hasSn) &&
              wlanIdx == Dev->StaWlanIdx && tid < MTK_WIFI6631_RX_BA_MAX_TIDS &&
              Dev->RxBa->Tid[tid].Valid) {
            if (hasSn) {
              if (RxBaProcessFrame(Dev, tid, sn, OutEth, OutCap, OutEthLen) > 0) {
                CountDeliveredEth(Dev, OutEth, *OutEthLen);
                return 1;
              }
              continue; /* Buffered out-of-order or dropped duplicate */
            }
            Dev->RxBaNoSnCount++;
          }
        }
        CountDeliveredEth(Dev, OutEth, *OutEthLen);
        return 1;
      }

      if (rxLen >= 4u) {
        uint8_t pt = (uint8_t)((dw0 >> 29) & 0x07u);
        /* halRxProcessMsduReport (wlan_drv_gen4m_6789.ko 0xf0bfc..0xf0cd8):
         * pktType == 6 is RX_PKT_TYPE_MSDU_REPORT (TX_FREE_DONE):
         *   ucVer = ReadLe16(rx+6) & 7
         *   count = ReadLe16(rx+2) & ((ucVer == 3) ? 0x3FF : 0x7F)
         *   ucVer==0: u16 token at rx+8+i*2
         *   ucVer==1 (MT6789/MT6631): u16 token at rx+8+i*4
         *   ucVer==2: u32 & 0x7FFF at rx+8+i*4
         *   ucVer==3: if !(dw & 0x80000000), token = dw >> 16 */
        if (pt == 6u || pt == 0u || pt == 3u || pt == 4u) {
          Dev->TxFreeDoneCount++;
          Dev->LastTxFreeDw0 = dw0;
          if (rxLen >= 8u)  Dev->LastTxFreeDw1 = ReadLe32(rx + 4u);
          if (rxLen >= 12u) Dev->LastTxFreeDw2 = ReadLe32(rx + 8u);
          if (pt == 6u && rxLen >= 10u) {
            uint16_t ucVer = (uint16_t)(ReadLe16(rx + 6u) & 0x0007u);
            uint32_t cnt   = (uint32_t)(ReadLe16(rx + 2u) & ((ucVer == 3u) ? 0x03FFu : 0x007Fu));
            uint32_t k;
            for (k = 0u; k < cnt; ++k) {
              uint16_t tok = 0xFFFFu;
              if (ucVer == 0u) {
                if (8u + (k + 1u) * 2u > rxLen) break;
                tok = ReadLe16(rx + 8u + k * 2u);
              } else if (ucVer == 1u) {
                if (8u + (k + 1u) * 4u > rxLen) break;
                tok = ReadLe16(rx + 8u + k * 4u);
              } else if (ucVer == 2u) {
                if (8u + (k + 1u) * 4u > rxLen) break;
                tok = (uint16_t)(ReadLe32(rx + 8u + k * 4u) & 0x7FFFu);
              } else if (ucVer == 3u) {
                uint32_t entry;
                if (8u + (k + 1u) * 4u > rxLen) break;
                entry = ReadLe32(rx + 8u + k * 4u);
                if ((entry & 0x80000000u) != 0u) continue;
                tok = (uint16_t)(entry >> 16);
              }
              if (tok < MTK_WIFI6631_MAX_RING_DESCS) {
                Dev->TxSlotBusy[tok] = 0u;
                Dev->TxTokenFreedCount++;
              }
            }
          }
          continue;
        }
      }

      /* Check for 802.11 Block Ack Request (BAR, fc0 == 0x84) when RX BA is active */
      if (Dev->RxBa) {
        uint32_t payOff = 0u, payLen = 0u;
        uint8_t hdrTrans = 0u, pktType = 0u;
        if (ParseConnac1RxdPayload(rx, rxLen, &payOff, &payLen, &hdrTrans, &pktType) &&
            (pktType == 2u || pktType == 7u) && hdrTrans == 0u && payLen >= 20u &&
            rx[payOff] == 0x84u) {
          RxBaHandleBar(Dev, rx + payOff, payLen);
          if (RxBaPopReady(Dev, OutEth, OutCap, OutEthLen) > 0) {
            CountDeliveredEth(Dev, OutEth, *OutEthLen);
            return 1;
          }
          continue;
        }
      }

      if (isDeauth) {
        uint16_t reason = 0u;
        if (MtkWifi6631MatchStaDeauth(rx, rxLen, Dev->StaBssid, Dev->StaOwnMac, &reason)) {
          Dev->RxDeauthCount++;
          Dev->LastDeauthReason = reason;
          if (OutIsDeauth) *OutIsDeauth = true;
          return -1;
        }
        Dev->RxDeauthIgnoredCount++;
      }
    }
  }
  return 0;
}

int MtkWifi6631PollRxEthFrame(MTK_WIFI6631_DEV *Dev, uint8_t *OutEth,
                               uint32_t OutCap, uint32_t *OutEthLen,
                               bool *OutIsDeauth) {
  return PollRxEthFrameInternal(Dev, OutEth, OutCap, OutEthLen, OutIsDeauth, false, NULL);
}

int MtkWifi6631PollRxEthFrameBatch(MTK_WIFI6631_DEV *Dev, uint8_t *OutEth,
                                    uint32_t OutCap, uint32_t *OutEthLen,
                                    bool *OutIsDeauth, uint32_t *DirtyRings) {
  return PollRxEthFrameInternal(Dev, OutEth, OutCap, OutEthLen, OutIsDeauth, true, DirtyRings);
}
