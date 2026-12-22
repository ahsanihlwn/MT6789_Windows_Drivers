#include "MtkStp.h"

/*
 * CRC-16/ARC (reflected polynomial 0xA001, initial value 0x0000, no final XOR).
 * Bit-for-bit identical to osal_crc16() / crc16_table in stock MT6789 wmt_drv.ko:
 *   table[1]=0xC0C1, table[2]=0xC181, table[128]=0xA001.
 */
uint16_t
MtkStpCrc16Arc(
  const uint8_t *Data,
  size_t         Length
  )
{
  uint16_t crc = 0x0000u;
  size_t i;

  if (!Data || Length == 0) {
    return 0x0000u;
  }

  for (i = 0; i < Length; ++i) {
    uint8_t bit;
    crc ^= (uint16_t)Data[i];
    for (bit = 0; bit < 8u; ++bit) {
      if ((crc & 1u) != 0u) {
        crc = (uint16_t)((crc >> 1) ^ 0xA001u);
      } else {
        crc = (uint16_t)(crc >> 1);
      }
    }
  }
  return crc;
}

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
  )
{
  size_t total;
  uint8_t h0;
  uint8_t h1;
  uint8_t h2;
  uint8_t h3;
  uint16_t crc = 0;
  size_t i;

  if (!OutBuffer || PayloadLen > MTK_STP_MAX_PAYLOAD || (PayloadLen > 0 && !Payload)) {
    return 0;
  }
  total = (size_t)PayloadLen + MTK_STP_OVERHEAD;
  if (OutCapacity < total) {
    return 0;
  }

  if (Mode == MTK_STP_MODE_MAND_BTIF) {
    h0 = (uint8_t)(0x80u | ((TxSeq & 0x07u) << 3));
    h1 = (uint8_t)(((Channel & 0x0Fu) << 4) | ((PayloadLen >> 8) & 0x0Fu));
    h2 = (uint8_t)(PayloadLen & 0xFFu);
    h3 = 0x00u;
  } else {
    h0 = (uint8_t)(0x80u | ((TxSeq & 0x07u) << 3) | (Ack & 0x07u));
    h1 = (uint8_t)(((Channel & 0x0Fu) << 4) | ((PayloadLen >> 8) & 0x0Fu));
    h2 = (uint8_t)(PayloadLen & 0xFFu);
    h3 = (uint8_t)((h0 + h1 + h2) & 0xFFu);
  }

  OutBuffer[0] = h0;
  OutBuffer[1] = h1;
  OutBuffer[2] = h2;
  OutBuffer[3] = h3;

  for (i = 0; i < PayloadLen; ++i) {
    OutBuffer[4u + i] = Payload[i];
  }

  if (IncludeCrc) {
    crc = MtkStpCrc16Arc(Payload, PayloadLen);
  }
  OutBuffer[4u + PayloadLen]      = (uint8_t)(crc & 0xFFu);
  OutBuffer[4u + PayloadLen + 1u] = (uint8_t)((crc >> 8) & 0xFFu);
  return total;
}

enum {
  STP_ST_HDR0 = 0,
  STP_ST_HDR1 = 1,
  STP_ST_HDR2 = 2,
  STP_ST_HDR3 = 3,
  STP_ST_DATA = 4,
  STP_ST_CRC0 = 5,
  STP_ST_CRC1 = 6
};

void
MtkStpParserInit(
  MTK_STP_PARSER         *Parser,
  MTK_STP_MODE            Mode,
  bool                    VerifyCrc,
  MTK_STP_PACKET_CALLBACK Callback,
  void                   *CallbackContext
  )
{
  if (!Parser) {
    return;
  }
  Parser->State           = STP_ST_HDR0;
  Parser->Mode            = (uint8_t)Mode;
  Parser->VerifyCrc       = VerifyCrc;
  Parser->Channel         = 0;
  Parser->Seq             = 0;
  Parser->Ack             = 0;
  Parser->ExpectedLen     = 0;
  Parser->PayloadPos      = 0;
  Parser->FramesOk        = 0;
  Parser->HeaderErrors    = 0;
  Parser->CrcErrors       = 0;
  Parser->LengthErrors    = 0;
  Parser->SyncDrops       = 0;
  Parser->Callback        = Callback;
  Parser->CallbackContext = CallbackContext;
}

void
MtkStpParserReset(
  MTK_STP_PARSER *Parser
  )
{
  if (!Parser) {
    return;
  }
  Parser->State       = STP_ST_HDR0;
  Parser->ExpectedLen = 0;
  Parser->PayloadPos  = 0;
}

void
MtkStpParserFeed(
  MTK_STP_PARSER *Parser,
  const uint8_t  *Data,
  size_t          Length
  )
{
  size_t i;

  if (!Parser || !Data || Length == 0) {
    return;
  }

  for (i = 0; i < Length; ++i) {
    uint8_t b = Data[i];

    switch (Parser->State) {
      case STP_ST_HDR0:
        if ((b & 0x80u) != 0x80u) {
          ++Parser->SyncDrops;
          break;
        }
        Parser->Hdr[0] = b;
        Parser->Seq    = (uint8_t)((b >> 3) & 0x07u);
        Parser->Ack    = (uint8_t)(b & 0x07u);
        Parser->State  = STP_ST_HDR1;
        break;

      case STP_ST_HDR1:
        Parser->Hdr[1]      = b;
        Parser->Channel     = (uint8_t)((b >> 4) & 0x0Fu);
        Parser->ExpectedLen = (uint16_t)(((uint16_t)(b & 0x0Fu)) << 8);
        Parser->State       = STP_ST_HDR2;
        break;

      case STP_ST_HDR2:
        Parser->Hdr[2]      = b;
        Parser->ExpectedLen = (uint16_t)(Parser->ExpectedLen | b);
        if (Parser->ExpectedLen > MTK_STP_MAX_PAYLOAD) {
          ++Parser->LengthErrors;
          Parser->State = STP_ST_HDR0;
          break;
        }
        Parser->State = STP_ST_HDR3;
        break;

      case STP_ST_HDR3:
        Parser->Hdr[3] = b;
        if (Parser->Mode == MTK_STP_MODE_FULL) {
          uint8_t expectedSum = (uint8_t)((Parser->Hdr[0] + Parser->Hdr[1] + Parser->Hdr[2]) & 0xFFu);
          if (b != expectedSum) {
            ++Parser->HeaderErrors;
            Parser->State = STP_ST_HDR0;
            break;
          }
        }
        Parser->PayloadPos = 0;
        Parser->State = (Parser->ExpectedLen == 0u) ? STP_ST_CRC0 : STP_ST_DATA;
        break;

      case STP_ST_DATA:
        Parser->Payload[Parser->PayloadPos++] = b;
        if (Parser->PayloadPos >= Parser->ExpectedLen) {
          Parser->State = STP_ST_CRC0;
        }
        break;

      case STP_ST_CRC0:
        Parser->CrcBytes[0] = b;
        Parser->State = STP_ST_CRC1;
        break;

      case STP_ST_CRC1:
      {
        uint16_t wireCrc;
        bool crcValid = true;

        Parser->CrcBytes[1] = b;
        wireCrc = (uint16_t)Parser->CrcBytes[0] | ((uint16_t)Parser->CrcBytes[1] << 8);

        if (Parser->VerifyCrc) {
          uint16_t calcCrc = MtkStpCrc16Arc(Parser->Payload, Parser->ExpectedLen);
          /* Allow 0x0000 bypass ONLY in MAND_BTIF mode when peer disables CRC */
          if (wireCrc != calcCrc &&
              !(Parser->Mode == MTK_STP_MODE_MAND_BTIF && wireCrc == 0x0000u)) {
            crcValid = false;
            ++Parser->CrcErrors;
          }
        }

        Parser->State = STP_ST_HDR0;
        if (crcValid) {
          ++Parser->FramesOk;
          if (Parser->Callback) {
            Parser->Callback(Parser->CallbackContext,
                             Parser->Channel,
                             Parser->Payload,
                             Parser->ExpectedLen,
                             Parser->Seq,
                             Parser->Ack);
          }
        }
        break;
      }

      default:
        Parser->State = STP_ST_HDR0;
        break;
    }
  }
}
