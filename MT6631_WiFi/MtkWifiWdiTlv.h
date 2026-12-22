/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Portable freestanding WiFiCx / WDI wire TLV encoder for MtkWifi6631.sys.
 * Matches WDK 10.0.26100.0 WiFiCxModel.xml and dot11wificxtypes.hpp exactly.
 */
#ifndef MTK_WIFI6631_WDI_TLV_H_
#define MTK_WIFI6631_WDI_TLV_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "MtkWifiGen4m.h"

#ifdef __cplusplus
extern "C" {
#endif

/* WDI TLV IDs verified from dot11wificxtypes.hpp & WiFiCxModel.xml */
#define MTK_WIFI6631_WDI_TLV_BSSID                          0x0002u
#define MTK_WIFI6631_WDI_TLV_BSS_ENTRY                      0x0008u
#define MTK_WIFI6631_WDI_TLV_PROBE_RESPONSE_FRAME           0x0009u
#define MTK_WIFI6631_WDI_TLV_BEACON_FRAME                   0x000Au
#define MTK_WIFI6631_WDI_TLV_BSS_ENTRY_SIGNAL_INFO          0x000Bu
#define MTK_WIFI6631_WDI_TLV_PORT_ATTRIBUTES                0x0029u
#define MTK_WIFI6631_WDI_TLV_ASSOCIATION_RESULT_PARAMETERS  0x002Du
#define MTK_WIFI6631_WDI_TLV_ASSOCIATION_REQUEST_FRAME      0x002Eu
#define MTK_WIFI6631_WDI_TLV_ASSOCIATION_RESPONSE_FRAME     0x002Fu
#define MTK_WIFI6631_WDI_TLV_BEACON_PROBE_RESPONSE          0x0030u
#define MTK_WIFI6631_WDI_TLV_CONNECT_PARAMETERS             0x0033u
#define MTK_WIFI6631_WDI_TLV_CONNECT_BSS_ENTRY              0x0034u
#define MTK_WIFI6631_WDI_TLV_ASSOCIATION_RESULT             0x0035u
#define MTK_WIFI6631_WDI_TLV_BSS_ENTRY_CHANNEL_INFO         0x003Au
#define MTK_WIFI6631_WDI_TLV_SSID                           0x003Bu
#define MTK_WIFI6631_WDI_TLV_AUTH_ALGO_LIST                 0x003Cu
#define MTK_WIFI6631_WDI_TLV_MULTICAST_CIPHER_ALGO_LIST     0x003Du
#define MTK_WIFI6631_WDI_TLV_UNICAST_CIPHER_ALGO_LIST       0x003Eu
#define MTK_WIFI6631_WDI_TLV_CONNECTION_SETTINGS            0x003Fu
#define MTK_WIFI6631_WDI_TLV_EXTRA_ASSOC_REQUEST_IES        0x0040u
#define MTK_WIFI6631_WDI_TLV_SET_AUTO_POWER_SAVE            0x0045u
#define MTK_WIFI6631_WDI_TLV_PRIVACY_EXEMPTION_ENTRY        0x0048u
#define MTK_WIFI6631_WDI_TLV_CIPHER_KEY_TKIP_KEY            0x0049u
#define MTK_WIFI6631_WDI_TLV_CIPHER_KEY_TKIP_MIC            0x004Au
#define MTK_WIFI6631_WDI_TLV_CIPHER_KEY_TKIP_INFO           0x004Bu
#define MTK_WIFI6631_WDI_TLV_PEER_MAC_ADDRESS               0x004Cu
#define MTK_WIFI6631_WDI_TLV_CIPHER_KEY_ID                  0x004Du
#define MTK_WIFI6631_WDI_TLV_CIPHER_KEY_TYPE_INFO           0x004Eu
#define MTK_WIFI6631_WDI_TLV_CIPHER_KEY_CCMP_KEY            0x0050u
#define MTK_WIFI6631_WDI_TLV_SET_CIPHER_KEY_INFO            0x0052u
#define MTK_WIFI6631_WDI_TLV_DELETE_CIPHER_KEY_INFO         0x0053u
#define MTK_WIFI6631_WDI_TLV_LINK_STATE_CHANGE_PARAMETERS   0x0056u
#define MTK_WIFI6631_WDI_TLV_CIPHER_KEY_WEP_KEY             0x0058u
#define MTK_WIFI6631_WDI_TLV_PHY_TYPE_LIST                  0x0019u
#define MTK_WIFI6631_WDI_TLV_RADIO_STATE                    0x00A1u
#define MTK_WIFI6631_WDI_TLV_MAC_STATISTICS                 0x00A6u
#define MTK_WIFI6631_WDI_TLV_PHY_STATISTICS                 0x00A7u
#define MTK_WIFI6631_WDI_TLV_GET_AUTO_POWER_SAVE            0x00B3u
#define MTK_WIFI6631_WDI_TLV_DISASSOC_INDICATION_PARAMS     0x00BCu
#define MTK_WIFI6631_WDI_TLV_AUTH_RESPONSE_FRAME            0x0124u

#define MTK_WIFI6631_WDI_BAND_2400                  1u
#define MTK_WIFI6631_WDI_BAND_5000                  2u

#define MTK_WIFI6631_WDI_PHY_TYPE_OFDM              6u
#define MTK_WIFI6631_WDI_PHY_TYPE_HT                7u
#define MTK_WIFI6631_WDI_PHY_TYPE_VHT               8u

/* WDI auth/cipher/key constants verified from dot11wdi.h / dot11wificxtypes.hpp */
#define MTK_WIFI6631_WDI_AUTH_ALGO_OPEN             1u
#define MTK_WIFI6631_WDI_AUTH_ALGO_WPA              3u
#define MTK_WIFI6631_WDI_AUTH_ALGO_WPA_PSK          4u
#define MTK_WIFI6631_WDI_AUTH_ALGO_RSNA             6u
#define MTK_WIFI6631_WDI_AUTH_ALGO_RSNA_PSK         7u

#define MTK_WIFI6631_WDI_CIPHER_ALGO_NONE           0u
#define MTK_WIFI6631_WDI_CIPHER_ALGO_WEP40          1u
#define MTK_WIFI6631_WDI_CIPHER_ALGO_TKIP           2u
#define MTK_WIFI6631_WDI_CIPHER_ALGO_CCMP           4u
#define MTK_WIFI6631_WDI_CIPHER_ALGO_WEP104         5u

#define MTK_WIFI6631_WDI_KEY_TYPE_PAIRWISE          1u
#define MTK_WIFI6631_WDI_KEY_TYPE_GROUP             2u
#define MTK_WIFI6631_WDI_KEY_TYPE_IGTK              3u

#define MTK_WIFI6631_WDI_KEY_DIR_INBOUND            1u
#define MTK_WIFI6631_WDI_KEY_DIR_OUTBOUND           2u
#define MTK_WIFI6631_WDI_KEY_DIR_BOTH               3u

#define MTK_WIFI6631_WDI_MAX_CONNECT_CANDIDATES     8u

typedef struct {
  uint8_t  HasBssid;
  uint8_t  Bssid[6];
  uint8_t  Channel;
  uint32_t BandId;
  uint16_t BeaconBodyLen;
  uint8_t  BeaconBody[MTK_WIFI6631_MAX_BEACON_BODY];
} MTK_WIFI6631_WDI_CONNECT_CANDIDATE;

typedef struct {
  uint8_t  HasBssid;
  uint8_t  Bssid[6];
  uint8_t  Channel;
  uint32_t BandId;
  uint8_t  Ssid[32];
  uint8_t  SsidLen;
  uint32_t AuthAlgo;
  uint32_t UnicastCipher;
  uint32_t MulticastCipher;
  uint8_t  UnicastCipherCount;
  uint32_t UnicastCiphers[8];
  uint8_t  MulticastCipherCount;
  uint32_t MulticastCiphers[8];
  uint16_t ExtraAssocIesLen;
  uint8_t  ExtraAssocIes[256];
  uint16_t BeaconBodyLen;
  uint8_t  BeaconBody[MTK_WIFI6631_MAX_BEACON_BODY];
  uint8_t  CandidateCount;
  MTK_WIFI6631_WDI_CONNECT_CANDIDATE Candidates[MTK_WIFI6631_WDI_MAX_CONNECT_CANDIDATES];
} MTK_WIFI6631_WDI_PARSED_CONNECT;

typedef struct {
  uint8_t  HasPeerMac;
  uint8_t  PeerMac[6];
  uint32_t KeyId;
  uint32_t CipherAlgo;
  uint32_t Direction;
  uint32_t KeyType;
  uint8_t  StaticKey;
  uint8_t  KeyLen;
  uint8_t  KeyMaterial[32];
} MTK_WIFI6631_WDI_PARSED_KEY;

typedef struct {
  uint8_t        Bssid[6];
  uint32_t       AssocStatus;     /* 0 = WDI_ASSOC_STATUS_SUCCESS */
  uint32_t       StatusCode;      /* 802.11 Status Code */
  uint32_t       AuthAlgo;
  uint32_t       UnicastCipher;
  uint32_t       MulticastCipher;
  bool           PortAuthorized;
  uint32_t       BandId;
  uint32_t       PhyType;         /* 0 -> default WDI_PHY_TYPE_HT (7); 8 = VHT (11ac) */
  const uint8_t *AssocReqBody;
  uint16_t       AssocReqBodyLen;
  const uint8_t *AssocRspBody;
  uint16_t       AssocRspBodyLen;
  const uint8_t *AuthRspBody;
  uint16_t       AuthRspBodyLen;
  const uint8_t *BeaconBody;
  uint16_t       BeaconBodyLen;
} MTK_WIFI6631_WDI_ASSOC_RESULT_INFO;

uint32_t MtkWifi6631WdiRssiToLinkQuality(int8_t RssiDbm);
uint32_t MtkWifi6631WdiBuildPortAttributesTlv(uint8_t *Out, uint32_t Cap,
                                      const uint8_t Mac[6], uint16_t PortNum);
uint32_t MtkWifi6631WdiBuildRadioStateTlv(uint8_t *Out, uint32_t Cap,
                                  bool HwOn, bool SwOn);
uint32_t MtkWifi6631WdiBuildBssEntryListTlvs(uint8_t *Out, uint32_t Cap,
                                     const MTK_WIFI6631_SCAN_BSS *List,
                                     uint32_t Count);
uint32_t MtkWifi6631WdiBuildStatisticsTlvs(uint8_t *Out, uint32_t Cap,
                                   const uint8_t Mac[6],
                                   uint64_t TxFrames, uint64_t RxFrames);
bool     MtkWifi6631WdiParseConnectTask(const uint8_t *TlvBuf, uint32_t TlvLen,
                                MTK_WIFI6631_WDI_PARSED_CONNECT *Out);
uint32_t MtkWifi6631WdiParseCipherKeys(const uint8_t *TlvBuf, uint32_t TlvLen,
                               bool IsDelete, MTK_WIFI6631_WDI_PARSED_KEY *OutKeys,
                               uint32_t MaxKeys);
uint32_t MtkWifi6631WdiBuildAssociationResultTlv(uint8_t *Out, uint32_t Cap,
                                         const MTK_WIFI6631_WDI_ASSOC_RESULT_INFO *Info);
uint32_t MtkWifi6631WdiBuildLinkStateChangeTlv(uint8_t *Out, uint32_t Cap,
                                       const uint8_t PeerMac[6],
                                       uint32_t TxKbps, uint32_t RxKbps,
                                       uint8_t LinkQuality);
uint32_t MtkWifi6631WdiBuildDisassociationTlv(uint8_t *Out, uint32_t Cap,
                                      const uint8_t PeerMac[6],
                                      uint32_t Reason);

#ifdef __cplusplus
}
#endif

#endif /* MTK_WIFI6631_WDI_TLV_H_ */
