#ifndef MTK_STP_H_
#define MTK_STP_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* MediaTek STP channels (verified from wmt_drv.ko) */
typedef enum {
  MTK_STP_CH_BT        = 0,
  MTK_STP_CH_FM        = 1,
  MTK_STP_CH_GPS       = 2,
  MTK_STP_CH_WIFI      = 3,
  MTK_STP_CH_WMT       = 4,
  MTK_STP_CH_STP_DEBUG = 5,
  MTK_STP_CH_INFO      = 8
} MTK_STP_CHANNEL;

typedef enum {
  MTK_STP_MODE_MAND_BTIF = 0, /* hdr[3]=0, CRC16=0x0000 or CRC16-ARC */
  MTK_STP_MODE_FULL      = 1  /* hdr[3]=(hdr0+hdr1+hdr2)&0xFF, CRC16-ARC */
} MTK_STP_MODE;

#define MTK_STP_HDR_SIZE       4u
#define MTK_STP_CRC_SIZE       2u
#define MTK_STP_OVERHEAD       (MTK_STP_HDR_SIZE + MTK_STP_CRC_SIZE)
#define MTK_STP_MAX_PAYLOAD    1999u /* 0x7CF limit checked in mtk_wcn_stp_parser_data */

typedef void (*MTK_STP_PACKET_CALLBACK)(
  void          *Context,
  uint8_t        Channel,
  const uint8_t *Payload,
  uint16_t       Length,
  uint8_t        Seq,
  uint8_t        Ack
  );

typedef struct {
  uint8_t                 State;
  uint8_t                 Mode;
  bool                    VerifyCrc;
  uint8_t                 Hdr[4];
  uint8_t                 Channel;
  uint8_t                 Seq;
  uint8_t                 Ack;
  uint16_t                ExpectedLen;
  uint16_t                PayloadPos;
  uint8_t                 CrcBytes[2];
  uint8_t                 Payload[MTK_STP_MAX_PAYLOAD];
  uint32_t                FramesOk;
  uint32_t                HeaderErrors;
  uint32_t                CrcErrors;
  uint32_t                LengthErrors;
  uint32_t                SyncDrops;
  MTK_STP_PACKET_CALLBACK Callback;
  void                   *CallbackContext;
} MTK_STP_PARSER;

uint16_t
MtkStpCrc16Arc(
  const uint8_t *Data,
  size_t         Length
  );

size_t
MtkStpEncodeFrame(
  MTK_STP_MODE   Mode,
  bool           IncludeCrc,
  uint8_t        Channel,
  uint8_t        TxSeq,
  uint8_t        Ack,
  const uint8_t *Payload,
  uint16_t       PayloadLen,
  uint8_t       *OutBuffer,
  size_t         OutCapacity
  );

void
MtkStpParserInit(
  MTK_STP_PARSER         *Parser,
  MTK_STP_MODE            Mode,
  bool                    VerifyCrc,
  MTK_STP_PACKET_CALLBACK Callback,
  void                   *CallbackContext
  );

void
MtkStpParserReset(
  MTK_STP_PARSER *Parser
  );

void
MtkStpParserFeed(
  MTK_STP_PARSER *Parser,
  const uint8_t  *Data,
  size_t          Length
  );

#endif /* MTK_STP_H_ */
