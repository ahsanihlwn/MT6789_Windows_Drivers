/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "MtkWifiWdiTlv.h"

static void PutU16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void PutU32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)((v >> 8) & 0xFFu);
  p[2] = (uint8_t)((v >> 16) & 0xFFu);
  p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void PutU64(uint8_t *p, uint64_t v) {
  PutU32(p, (uint32_t)(v & 0xFFFFFFFFULL));
  PutU32(p + 4u, (uint32_t)((v >> 32) & 0xFFFFFFFFULL));
}

static void CopyBytes(uint8_t *dst, const uint8_t *src, uint32_t len) {
  uint32_t i;
  for (i = 0; i < len; ++i) dst[i] = src[i];
}

static void ZeroBytes(uint8_t *dst, uint32_t len) {
  uint32_t i;
  for (i = 0; i < len; ++i) dst[i] = 0u;
}

static uint32_t WriteTlv(uint8_t *Out, uint32_t Cap, uint32_t Pos,
                         uint16_t Type, const uint8_t *Data, uint16_t Len) {
  /* WDI wire TLVs are unpadded (wificx.sys FindNextTlv advances by 4 + Length). */
  if (!Out || Pos + 4u + (uint32_t)Len > Cap) return 0u;
  PutU16(Out + Pos + 0u, Type);
  PutU16(Out + Pos + 2u, Len);
  if (Len > 0u && Data) CopyBytes(Out + Pos + 4u, Data, Len);
  return 4u + (uint32_t)Len;
}

uint32_t MtkWifi6631WdiRssiToLinkQuality(int8_t RssiDbm) {
  int32_t r = (int32_t)RssiDbm;
  if (r <= -100) return 0u;
  if (r >= -50)  return 100u;
  return (uint32_t)((r + 100) * 2);
}

uint32_t MtkWifi6631WdiBuildPortAttributesTlv(uint8_t *Out, uint32_t Cap,
                                      const uint8_t Mac[6], uint16_t PortNum) {
  uint8_t body[8];
  if (!Mac) return 0u;
  CopyBytes(body, Mac, 6u);
  PutU16(body + 6u, PortNum);
  return WriteTlv(Out, Cap, 0u, MTK_WIFI6631_WDI_TLV_PORT_ATTRIBUTES, body, sizeof(body));
}

uint32_t MtkWifi6631WdiBuildRadioStateTlv(uint8_t *Out, uint32_t Cap,
                                  bool HwOn, bool SwOn) {
  uint8_t body[2];
  body[0] = HwOn ? 1u : 0u;
  body[1] = SwOn ? 1u : 0u;
  return WriteTlv(Out, Cap, 0u, MTK_WIFI6631_WDI_TLV_RADIO_STATE, body, sizeof(body));
}

uint32_t MtkWifi6631WdiBuildBssEntryListTlvs(uint8_t *Out, uint32_t Cap,
                                     const MTK_WIFI6631_SCAN_BSS *List,
                                     uint32_t Count) {
  uint32_t pos = 0u;
  uint32_t i;

  if (!Out || (!List && Count > 0u)) return 0u;

  for (i = 0; i < Count; ++i) {
    const MTK_WIFI6631_SCAN_BSS *b = &List[i];
    uint8_t sig[8];
    uint8_t ch[8];
    uint32_t band = (b->Channel > 14u) ? MTK_WIFI6631_WDI_BAND_5000 : MTK_WIFI6631_WDI_BAND_2400;
    uint32_t chan = (b->Channel == 0u) ? 1u : (uint32_t)b->Channel;
    uint32_t bodyLen = b->BodyLen;
    uint8_t synthBody[64];
    const uint8_t *frameBody = b->Body;
    uint16_t frameTlvType = b->IsProbeRsp ? MTK_WIFI6631_WDI_TLV_PROBE_RESPONSE_FRAME : MTK_WIFI6631_WDI_TLV_BEACON_FRAME;
    uint32_t innerLen;
    uint32_t p;

    /* If raw beacon body wasn't captured, synthesize a minimal compliant 802.11 body */
    if (bodyLen < 12u || bodyLen > MTK_WIFI6631_MAX_BEACON_BODY) {
      uint32_t sl = (b->SsidLen <= 32u) ? b->SsidLen : 32u;
      ZeroBytes(synthBody, sizeof(synthBody));
      PutU16(synthBody + 8u, 100u); /* Beacon interval 100 TU */
      PutU16(synthBody + 10u, (uint16_t)(0x0001u | (b->Privacy ? 0x0010u : 0u))); /* ESS | Privacy */
      synthBody[12u] = 0u; /* SSID IE */
      synthBody[13u] = (uint8_t)sl;
      if (sl > 0u) CopyBytes(synthBody + 14u, (const uint8_t *)b->Ssid, sl);
      synthBody[14u + sl] = 3u; /* DS Parameter Set */
      synthBody[15u + sl] = 1u;
      synthBody[16u + sl] = (uint8_t)chan;
      bodyLen = 17u + sl;
      frameBody = synthBody;
    }

    /* Inner TLVs (unpadded): BSSID(4+6) + Frame(4+bodyLen) + SignalInfo(4+8) + ChannelInfo(4+8) */
    innerLen = (4u + 6u) + (4u + bodyLen) + (4u + 8u) + (4u + 8u);
    if (pos + 4u + innerLen > Cap || innerLen > 0xFFFFu) {
      break;
    }

    PutU16(Out + pos + 0u, MTK_WIFI6631_WDI_TLV_BSS_ENTRY);
    PutU16(Out + pos + 2u, (uint16_t)innerLen);
    p = pos + 4u;

    p += WriteTlv(Out, Cap, p, MTK_WIFI6631_WDI_TLV_BSSID, b->Bssid, 6u);
    p += WriteTlv(Out, Cap, p, frameTlvType, frameBody, (uint16_t)bodyLen);

    PutU32(sig + 0u, (uint32_t)(int32_t)b->RssiDbm);
    PutU32(sig + 4u, MtkWifi6631WdiRssiToLinkQuality(b->RssiDbm));
    p += WriteTlv(Out, Cap, p, MTK_WIFI6631_WDI_TLV_BSS_ENTRY_SIGNAL_INFO, sig, sizeof(sig));

    PutU32(ch + 0u, chan);
    PutU32(ch + 4u, band);
    p += WriteTlv(Out, Cap, p, MTK_WIFI6631_WDI_TLV_BSS_ENTRY_CHANNEL_INFO, ch, sizeof(ch));

    pos = p;
  }

  return pos;
}

uint32_t MtkWifi6631WdiBuildStatisticsTlvs(uint8_t *Out, uint32_t Cap,
                                   const uint8_t Mac[6],
                                   uint64_t TxFrames, uint64_t RxFrames) {
  /* PeerMACStatisticsStruct: 6B MAC + 13 * 8B = 110B; PHYStatisticsStruct: 4B PhyType + 18 * 8B = 148B */
  uint8_t macBuf[110];
  uint8_t phyBuf[148];
  uint32_t pos = 0u, n;

  if (!Out || !Mac) return 0u;
  ZeroBytes(macBuf, sizeof(macBuf));
  CopyBytes(macBuf, Mac, 6u);
  PutU64(macBuf + 6u, TxFrames);
  PutU64(macBuf + 14u, RxFrames);

  ZeroBytes(phyBuf, sizeof(phyBuf));
  PutU32(phyBuf + 0u, 7u); /* WDI_PHY_TYPE_HT (11n) */
  PutU64(phyBuf + 4u, TxFrames);
  PutU64(phyBuf + 84u, RxFrames);

  n = WriteTlv(Out, Cap, pos, MTK_WIFI6631_WDI_TLV_MAC_STATISTICS, macBuf, sizeof(macBuf));
  if (n == 0u) return 0u;
  pos += n;
  n = WriteTlv(Out, Cap, pos, MTK_WIFI6631_WDI_TLV_PHY_STATISTICS, phyBuf, sizeof(phyBuf));
  if (n == 0u) return 0u;
  pos += n;
  return pos;
}

static uint16_t GetU16(const uint8_t *p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t GetU32(const uint8_t *p) {
  return (uint32_t)p[0] |
         ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static void AppendExtraIes(MTK_WIFI6631_WDI_PARSED_CONNECT *Out, const uint8_t *Data, uint16_t Len) {
  uint16_t room;
  if (!Out || !Data || Len == 0u) return;
  if (Out->ExtraAssocIesLen >= sizeof(Out->ExtraAssocIes)) return;
  room = (uint16_t)(sizeof(Out->ExtraAssocIes) - Out->ExtraAssocIesLen);
  if (Len > room) Len = room;
  CopyBytes(Out->ExtraAssocIes + Out->ExtraAssocIesLen, Data, Len);
  Out->ExtraAssocIesLen = (uint16_t)(Out->ExtraAssocIesLen + Len);
}

static void ParseConnectParamsContainer(const uint8_t *Buf, uint32_t Len,
                                        MTK_WIFI6631_WDI_PARSED_CONNECT *Out) {
  uint32_t pos = 0u;
  while (pos + 4u <= Len) {
    uint16_t t = GetU16(Buf + pos);
    uint16_t l = GetU16(Buf + pos + 2u);
    const uint8_t *v = Buf + pos + 4u;
    if (pos + 4u + (uint32_t)l > Len) break;

    if (t == MTK_WIFI6631_WDI_TLV_SSID && Out->SsidLen == 0u && l > 0u) {
      uint8_t sl = (l <= 32u) ? (uint8_t)l : 32u;
      CopyBytes(Out->Ssid, v, sl);
      Out->SsidLen = sl;
    } else if (t == MTK_WIFI6631_WDI_TLV_AUTH_ALGO_LIST && l >= 4u && Out->AuthAlgo == 0u) {
      Out->AuthAlgo = GetU32(v);
    } else if (t == MTK_WIFI6631_WDI_TLV_UNICAST_CIPHER_ALGO_LIST && l >= 4u) {
      uint32_t off;
      for (off = 0u; off + 4u <= l && Out->UnicastCipherCount < 8u; off += 4u) {
        Out->UnicastCiphers[Out->UnicastCipherCount++] = GetU32(v + off);
      }
      if (Out->UnicastCipher == 0u && Out->UnicastCipherCount > 0u) {
        Out->UnicastCipher = Out->UnicastCiphers[0];
      }
    } else if (t == MTK_WIFI6631_WDI_TLV_MULTICAST_CIPHER_ALGO_LIST && l >= 4u) {
      uint32_t off;
      for (off = 0u; off + 4u <= l && Out->MulticastCipherCount < 8u; off += 4u) {
        Out->MulticastCiphers[Out->MulticastCipherCount++] = GetU32(v + off);
      }
      if (Out->MulticastCipher == 0u && Out->MulticastCipherCount > 0u) {
        Out->MulticastCipher = Out->MulticastCiphers[0];
      }
    } else if (t == MTK_WIFI6631_WDI_TLV_EXTRA_ASSOC_REQUEST_IES && l > 0u) {
      AppendExtraIes(Out, v, l);
    }
    pos += 4u + (uint32_t)l;
  }
}

static void ParseConnectBssEntry(const uint8_t *Buf, uint32_t Len,
                                 MTK_WIFI6631_WDI_PARSED_CONNECT *Out) {
  MTK_WIFI6631_WDI_CONNECT_CANDIDATE cand;
  uint32_t pos = 0u;
  ZeroBytes((uint8_t *)&cand, (uint32_t)sizeof(cand));

  while (pos + 4u <= Len) {
    uint16_t t = GetU16(Buf + pos);
    uint16_t l = GetU16(Buf + pos + 2u);
    const uint8_t *v = Buf + pos + 4u;
    if (pos + 4u + (uint32_t)l > Len) break;

    if (t == MTK_WIFI6631_WDI_TLV_BSSID && l >= 6u) {
      CopyBytes(cand.Bssid, v, 6u);
      cand.HasBssid = 1u;
    } else if (t == MTK_WIFI6631_WDI_TLV_BSS_ENTRY_CHANNEL_INFO && l >= 8u) {
      cand.Channel = (uint8_t)(GetU32(v) & 0xFFu);
      cand.BandId  = GetU32(v + 4u);
    } else if ((t == MTK_WIFI6631_WDI_TLV_BEACON_FRAME || t == MTK_WIFI6631_WDI_TLV_PROBE_RESPONSE_FRAME) &&
               l > 0u && cand.BeaconBodyLen == 0u) {
      uint16_t cl = (l <= MTK_WIFI6631_MAX_BEACON_BODY) ? l : MTK_WIFI6631_MAX_BEACON_BODY;
      CopyBytes(cand.BeaconBody, v, cl);
      cand.BeaconBodyLen = cl;
    } else if (t == MTK_WIFI6631_WDI_TLV_EXTRA_ASSOC_REQUEST_IES && l > 0u) {
      AppendExtraIes(Out, v, l);
    }
    pos += 4u + (uint32_t)l;
  }

  if (cand.HasBssid) {
    if (Out->CandidateCount < MTK_WIFI6631_WDI_MAX_CONNECT_CANDIDATES) {
      CopyBytes((uint8_t *)&Out->Candidates[Out->CandidateCount],
                (const uint8_t *)&cand, (uint32_t)sizeof(cand));
      Out->CandidateCount++;
    }
    if (!Out->HasBssid) {
      CopyBytes(Out->Bssid, cand.Bssid, 6u);
      Out->HasBssid = 1u;
      Out->Channel  = cand.Channel;
      Out->BandId   = cand.BandId;
      if (cand.BeaconBodyLen > 0u) {
        CopyBytes(Out->BeaconBody, cand.BeaconBody, cand.BeaconBodyLen);
        Out->BeaconBodyLen = cand.BeaconBodyLen;
      }
    }
  }
}

bool MtkWifi6631WdiParseConnectTask(const uint8_t *TlvBuf, uint32_t TlvLen,
                            MTK_WIFI6631_WDI_PARSED_CONNECT *Out) {
  uint32_t pos = 0u;
  if (!TlvBuf || !Out) return false;
  ZeroBytes((uint8_t *)Out, (uint32_t)sizeof(*Out));

  while (pos + 4u <= TlvLen) {
    uint16_t t = GetU16(TlvBuf + pos);
    uint16_t l = GetU16(TlvBuf + pos + 2u);
    const uint8_t *v = TlvBuf + pos + 4u;
    if (pos + 4u + (uint32_t)l > TlvLen) break;

    if (t == MTK_WIFI6631_WDI_TLV_CONNECT_PARAMETERS) {
      ParseConnectParamsContainer(v, l, Out);
    } else if (t == MTK_WIFI6631_WDI_TLV_CONNECT_BSS_ENTRY) {
      ParseConnectBssEntry(v, l, Out);
    }
    pos += 4u + (uint32_t)l;
  }
  return Out->HasBssid != 0u || Out->SsidLen > 0u;
}

static void ParseOneCipherKeyContainer(const uint8_t *Buf, uint32_t Len,
                                       MTK_WIFI6631_WDI_PARSED_KEY *Key) {
  uint32_t pos = 0u;
  ZeroBytes((uint8_t *)Key, (uint32_t)sizeof(*Key));

  while (pos + 4u <= Len) {
    uint16_t t = GetU16(Buf + pos);
    uint16_t l = GetU16(Buf + pos + 2u);
    const uint8_t *v = Buf + pos + 4u;
    if (pos + 4u + (uint32_t)l > Len) break;

    if (t == MTK_WIFI6631_WDI_TLV_PEER_MAC_ADDRESS && l >= 6u) {
      CopyBytes(Key->PeerMac, v, 6u);
      Key->HasPeerMac = 1u;
    } else if (t == MTK_WIFI6631_WDI_TLV_CIPHER_KEY_ID) {
      if (l >= 4u) Key->KeyId = GetU32(v);
      else if (l >= 1u) Key->KeyId = v[0];
    } else if (t == MTK_WIFI6631_WDI_TLV_CIPHER_KEY_TYPE_INFO && l >= 13u) {
      Key->CipherAlgo = GetU32(v + 0u);
      Key->Direction  = GetU32(v + 4u);
      Key->StaticKey  = v[8u];
      Key->KeyType    = GetU32(v + 9u);
    } else if ((t == MTK_WIFI6631_WDI_TLV_CIPHER_KEY_CCMP_KEY || t == MTK_WIFI6631_WDI_TLV_CIPHER_KEY_WEP_KEY) &&
               l > 0u) {
      uint8_t kl = (l <= 32u) ? (uint8_t)l : 32u;
      CopyBytes(Key->KeyMaterial, v, kl);
      Key->KeyLen = kl;
    } else if (t == MTK_WIFI6631_WDI_TLV_CIPHER_KEY_TKIP_INFO && l >= 4u) {
      uint32_t sp = 0u;
      uint8_t tkipKeyLen = 0u;
      while (sp + 4u <= l) {
        uint16_t st = GetU16(v + sp);
        uint16_t sl = GetU16(v + sp + 2u);
        const uint8_t *sv = v + sp + 4u;
        if (sp + 4u + (uint32_t)sl > l) break;
        if (st == MTK_WIFI6631_WDI_TLV_CIPHER_KEY_TKIP_KEY && sl == 16u) {
          CopyBytes(Key->KeyMaterial, sv, 16u);
          tkipKeyLen = 16u;
        } else if (st == MTK_WIFI6631_WDI_TLV_CIPHER_KEY_TKIP_MIC && sl == 16u) {
          CopyBytes(Key->KeyMaterial + 16u, sv, 16u);
          if (tkipKeyLen == 16u) Key->KeyLen = 32u;
        }
        sp += 4u + (uint32_t)sl;
      }
      if (Key->KeyLen == 0u && tkipKeyLen > 0u) Key->KeyLen = tkipKeyLen;
    }
    pos += 4u + (uint32_t)l;
  }
}

uint32_t MtkWifi6631WdiParseCipherKeys(const uint8_t *TlvBuf, uint32_t TlvLen,
                               bool IsDelete, MTK_WIFI6631_WDI_PARSED_KEY *OutKeys,
                               uint32_t MaxKeys) {
  uint32_t pos = 0u, count = 0u;
  uint16_t wantTag = IsDelete ? MTK_WIFI6631_WDI_TLV_DELETE_CIPHER_KEY_INFO : MTK_WIFI6631_WDI_TLV_SET_CIPHER_KEY_INFO;

  if (!TlvBuf || !OutKeys || MaxKeys == 0u) return 0u;
  while (pos + 4u <= TlvLen && count < MaxKeys) {
    uint16_t t = GetU16(TlvBuf + pos);
    uint16_t l = GetU16(TlvBuf + pos + 2u);
    const uint8_t *v = TlvBuf + pos + 4u;
    if (pos + 4u + (uint32_t)l > TlvLen) break;
    if (t == wantTag) {
      ParseOneCipherKeyContainer(v, l, &OutKeys[count]);
      count++;
    }
    pos += 4u + (uint32_t)l;
  }
  return count;
}

uint32_t MtkWifi6631WdiBuildAssociationResultTlv(uint8_t *Out, uint32_t Cap,
                                         const MTK_WIFI6631_WDI_ASSOC_RESULT_INFO *Info) {
  /* WDI_VERSION_1_0 AssociationResultParametersStructV1_1_10 = 44 bytes (unpadded) */
  uint8_t params[44];
  uint8_t phy[4];
  uint32_t innerLen;
  uint32_t p;

  if (!Out || !Info) return 0u;

  ZeroBytes(params, sizeof(params));
  PutU32(params + 0u, Info->AssocStatus);
  PutU32(params + 4u, Info->StatusCode);
  params[8u] = 0u; /* ReAssociation = FALSE */
  PutU32(params + 9u,  Info->AuthAlgo);
  PutU32(params + 13u, Info->UnicastCipher);
  PutU32(params + 17u, Info->MulticastCipher);
  PutU32(params + 21u, MTK_WIFI6631_WDI_CIPHER_ALGO_NONE); /* MulticastMgmtCipher */
  params[25u] = 0u; /* FourAddressSupported = FALSE */
  params[26u] = Info->PortAuthorized ? 1u : 0u;
  params[27u] = 1u; /* WMMQoSEnabled = TRUE */
  PutU32(params + 28u, 1u); /* WDI_DS_CHANGED */
  PutU32(params + 32u, 0u); /* AssociationComebackTime */
  PutU32(params + 36u, (Info->BandId != 0u) ? Info->BandId : MTK_WIFI6631_WDI_BAND_2400);
  PutU32(params + 40u, 0u); /* IHVAssociationStatus */

  PutU32(phy, (Info->PhyType != 0u) ? Info->PhyType : MTK_WIFI6631_WDI_PHY_TYPE_HT);

  innerLen = (4u + 6u) + (4u + (uint32_t)sizeof(params)) + (4u + 4u);
  if (Info->AssocReqBody && Info->AssocReqBodyLen > 0u) innerLen += 4u + Info->AssocReqBodyLen;
  if (Info->AssocRspBody && Info->AssocRspBodyLen > 0u) innerLen += 4u + Info->AssocRspBodyLen;
  if (Info->AuthRspBody  && Info->AuthRspBodyLen  > 0u) innerLen += 4u + Info->AuthRspBodyLen;
  if (Info->BeaconBody   && Info->BeaconBodyLen   > 0u) innerLen += 4u + Info->BeaconBodyLen;

  if (4u + innerLen > Cap || innerLen > 0xFFFFu) return 0u;

  PutU16(Out + 0u, MTK_WIFI6631_WDI_TLV_ASSOCIATION_RESULT);
  PutU16(Out + 2u, (uint16_t)innerLen);
  p = 4u;

  p += WriteTlv(Out, Cap, p, MTK_WIFI6631_WDI_TLV_BSSID, Info->Bssid, 6u);
  p += WriteTlv(Out, Cap, p, MTK_WIFI6631_WDI_TLV_ASSOCIATION_RESULT_PARAMETERS, params, sizeof(params));
  if (Info->AssocReqBody && Info->AssocReqBodyLen > 0u) {
    p += WriteTlv(Out, Cap, p, MTK_WIFI6631_WDI_TLV_ASSOCIATION_REQUEST_FRAME, Info->AssocReqBody, Info->AssocReqBodyLen);
  }
  if (Info->AssocRspBody && Info->AssocRspBodyLen > 0u) {
    p += WriteTlv(Out, Cap, p, MTK_WIFI6631_WDI_TLV_ASSOCIATION_RESPONSE_FRAME, Info->AssocRspBody, Info->AssocRspBodyLen);
  }
  if (Info->AuthRspBody && Info->AuthRspBodyLen > 0u) {
    p += WriteTlv(Out, Cap, p, MTK_WIFI6631_WDI_TLV_AUTH_RESPONSE_FRAME, Info->AuthRspBody, Info->AuthRspBodyLen);
  }
  if (Info->BeaconBody && Info->BeaconBodyLen > 0u) {
    p += WriteTlv(Out, Cap, p, MTK_WIFI6631_WDI_TLV_BEACON_PROBE_RESPONSE, Info->BeaconBody, Info->BeaconBodyLen);
  }
  p += WriteTlv(Out, Cap, p, MTK_WIFI6631_WDI_TLV_PHY_TYPE_LIST, phy, sizeof(phy));
  return p;
}

uint32_t MtkWifi6631WdiBuildLinkStateChangeTlv(uint8_t *Out, uint32_t Cap,
                                       const uint8_t PeerMac[6],
                                       uint32_t TxKbps, uint32_t RxKbps,
                                       uint8_t LinkQuality) {
  /* WDI_LINK_STATE_CHANGE_PARAMETERS_STRUCT: 6B MAC + 4B Tx + 4B Rx + 1B Quality = 15 bytes */
  uint8_t body[15];
  if (!Out || !PeerMac) return 0u;
  CopyBytes(body, PeerMac, 6u);
  PutU32(body + 6u, TxKbps);
  PutU32(body + 10u, RxKbps);
  body[14u] = LinkQuality;
  return WriteTlv(Out, Cap, 0u, MTK_WIFI6631_WDI_TLV_LINK_STATE_CHANGE_PARAMETERS, body, sizeof(body));
}

uint32_t MtkWifi6631WdiBuildDisassociationTlv(uint8_t *Out, uint32_t Cap,
                                      const uint8_t PeerMac[6],
                                      uint32_t Reason) {
  /* WDI_DISCONNECT_INDICATION_PARAMETERS: 6B MAC + 4B Reason = 10 bytes */
  uint8_t body[10];
  if (!Out || !PeerMac) return 0u;
  CopyBytes(body, PeerMac, 6u);
  PutU32(body + 6u, Reason);
  return WriteTlv(Out, Cap, 0u, MTK_WIFI6631_WDI_TLV_DISASSOC_INDICATION_PARAMS, body, sizeof(body));
}
