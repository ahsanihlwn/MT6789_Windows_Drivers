#include "MtkBtif.h"
#include "MtkConnSysRegs.h"

static bool
BtifR(const MTK_CONNSYS_IO_OPS *Ops, uint32_t Off, uint32_t *Val)
{
  if (!Ops || !Ops->Read32 || !Val) {
    return false;
  }
  return Ops->Read32(Ops->Context, MTK_CONNSYS_REG_BTIF, Off, Val);
}

static bool
BtifW(const MTK_CONNSYS_IO_OPS *Ops, uint32_t Off, uint32_t Val)
{
  if (!Ops || !Ops->Write32) {
    return false;
  }
  return Ops->Write32(Ops->Context, MTK_CONNSYS_REG_BTIF, Off, Val);
}

static bool
BtifPulseFifoReset(const MTK_CONNSYS_IO_OPS *Ops)
{
  /*
   * Register 0x08 is IIR on read and FIFOCTRL on write; do NOT RMW IIR!
   * FIFOCTRL CLR_RX (BIT1) and CLR_TX (BIT2) are level-sensitive, NOT
   * self-clearing: pulse 0x06 then explicitly write 0x00 to release FIFOs.
   * Verified natively on MediaTek MT6789 silicon (LSR=0x61, RBR=0x5A).
   */
  if (!BtifW(Ops, MTK_BTIF_FIFOCTRL, MTK_BTIF_FIFO_CLR_RX | MTK_BTIF_FIFO_CLR_TX) ||
      !BtifW(Ops, MTK_BTIF_FIFOCTRL, 0u)) {
    return false;
  }
  return true;
}

MTK_CONNSYS_STATUS
MtkBt6631ifInitPio(
  const MTK_CONNSYS_IO_OPS *Ops,
  bool                      EnableRxIrq
  )
{
  uint32_t tri = MTK_BTIF_TRI_TX_DEFAULT | MTK_BTIF_TRI_RX_DEFAULT;
  uint32_t ier = EnableRxIrq ? MTK_BTIF_IER_RXFEN : 0u;

  if (!Ops) {
    return MTK_CONNSYS_ERR_INVALID_ARG;
  }

  /* Match stock btif_drv.ko hal_btif_hw_init (0xe168..0xe3e8) exactly */
  if (!BtifW(Ops, MTK_BTIF_IER, 0u) ||
      !BtifW(Ops, MTK_BTIF_FAKELCR, 0u) ||
      !BtifW(Ops, MTK_BTIF_HANDSHAKE, MTK_BTIF_HANDSHAKE_EN) ||
      !BtifPulseFifoReset(Ops) ||
      !BtifW(Ops, MTK_BTIF_TRI_LVL, tri) ||
      !BtifW(Ops, MTK_BTIF_DMA_EN, MTK_BTIF_DMA_AUTORST_EN) ||
      !BtifW(Ops, MTK_BTIF_SLEEP_EN, 0u) ||
      !BtifW(Ops, MTK_BTIF_IER, ier)) {
    return MTK_CONNSYS_ERR_IO;
  }
  return MTK_CONNSYS_OK;
}

MTK_CONNSYS_STATUS
MtkBt6631ifWakeupConnSys(
  const MTK_CONNSYS_IO_OPS *Ops
  )
{
  if (!Ops) {
    return MTK_CONNSYS_ERR_INVALID_ARG;
  }
  if (!BtifW(Ops, MTK_BTIF_WAK, 0u)) {
    return MTK_CONNSYS_ERR_IO;
  }
  if (Ops->DelayUs) {
    Ops->DelayUs(Ops->Context, 200u);
  }
  if (!BtifW(Ops, MTK_BTIF_WAK, MTK_BTIF_WAK_BIT)) {
    return MTK_CONNSYS_ERR_IO;
  }
  return MTK_CONNSYS_OK;
}

MTK_CONNSYS_STATUS
MtkBt6631ifTxBytes(
  const MTK_CONNSYS_IO_OPS *Ops,
  const uint8_t            *Data,
  size_t                    Length,
  uint32_t                  MaxPollsPerByte,
  size_t                   *BytesSent
  )
{
  size_t i;

  if (BytesSent) {
    *BytesSent = 0;
  }
  if (!Ops || (!Data && Length > 0) || MaxPollsPerByte == 0) {
    return MTK_CONNSYS_ERR_INVALID_ARG;
  }

  for (i = 0; i < Length; ++i) {
    uint32_t poll;
    uint32_t lsr = 0;
    bool ready = false;

    for (poll = 0; poll < MaxPollsPerByte; ++poll) {
      if (!BtifR(Ops, MTK_BTIF_LSR, &lsr)) {
        return MTK_CONNSYS_ERR_IO;
      }
      if ((lsr & MTK_BTIF_LSR_THRE) != 0) {
        ready = true;
        break;
      }
      if (Ops->DelayUs) {
        Ops->DelayUs(Ops->Context, 10u);
      }
    }
    if (!ready) {
      if (BytesSent) {
        *BytesSent = i;
      }
      return MTK_CONNSYS_ERR_TIMEOUT;
    }
    if (!BtifW(Ops, MTK_BTIF_THR, (uint32_t)Data[i])) {
      if (BytesSent) {
        *BytesSent = i;
      }
      return MTK_CONNSYS_ERR_IO;
    }
  }

  if (BytesSent) {
    *BytesSent = Length;
  }
  return MTK_CONNSYS_OK;
}

MTK_CONNSYS_STATUS
MtkBt6631ifRxBytes(
  const MTK_CONNSYS_IO_OPS *Ops,
  uint8_t                  *Buffer,
  size_t                    MaxLength,
  uint32_t                  MaxIdlePolls,
  size_t                   *BytesRead
  )
{
  size_t count = 0;
  uint32_t idle = 0;

  if (BytesRead) {
    *BytesRead = 0;
  }
  if (!Ops || (!Buffer && MaxLength > 0)) {
    return MTK_CONNSYS_ERR_INVALID_ARG;
  }

  while (count < MaxLength) {
    uint32_t lsr = 0;
    uint32_t rbr = 0;

    if (!BtifR(Ops, MTK_BTIF_LSR, &lsr)) {
      if (BytesRead) {
        *BytesRead = count;
      }
      return MTK_CONNSYS_ERR_IO;
    }
    if ((lsr & MTK_BTIF_LSR_DR) != 0) {
      if (!BtifR(Ops, MTK_BTIF_RBR, &rbr)) {
        if (BytesRead) {
          *BytesRead = count;
        }
        return MTK_CONNSYS_ERR_IO;
      }
      Buffer[count++] = (uint8_t)(rbr & 0xFFu);
      idle = 0;
    } else {
      if (idle >= MaxIdlePolls) {
        break;
      }
      ++idle;
      if (Ops->DelayUs) {
        Ops->DelayUs(Ops->Context, 10u);
      }
    }
  }

  if (BytesRead) {
    *BytesRead = count;
  }
  return MTK_CONNSYS_OK;
}

MTK_CONNSYS_STATUS
MtkBt6631ifRunLoopbackSelfTest(
  const MTK_CONNSYS_IO_OPS *Ops,
  const uint8_t            *Pattern,
  size_t                    Length,
  size_t                   *MatchedBytes
  )
{
  uint32_t savedTri = 0;
  uint32_t savedIer = 0;
  size_t sent = 0;
  size_t rxTotal = 0;
  size_t matched = 0;
  size_t idx = 0;
  MTK_CONNSYS_STATUS st;

  if (MatchedBytes) {
    *MatchedBytes = 0;
  }
  if (!Ops || !Pattern || Length == 0) {
    return MTK_CONNSYS_ERR_INVALID_ARG;
  }

  if (!BtifR(Ops, MTK_BTIF_TRI_LVL, &savedTri) ||
      !BtifR(Ops, MTK_BTIF_IER, &savedIer)) {
    return MTK_CONNSYS_ERR_IO;
  }

  st = MtkBt6631ifInitPio(Ops, false);
  if (st != MTK_CONNSYS_OK) {
    goto restore;
  }

  /* Disable ConnSys flow handshake during internal loopback (ConnSys may be OFF) */
  if (!BtifW(Ops, MTK_BTIF_HANDSHAKE, 0u) ||
      !BtifW(Ops, MTK_BTIF_DMA_EN, 0u)) {
    st = MTK_CONNSYS_ERR_IO;
    goto restore;
  }

  /* Enable internal hardware loopback (TRI_LVL BIT7) */
  if (!BtifW(Ops, MTK_BTIF_TRI_LVL,
             MTK_BTIF_TRI_TX_DEFAULT | MTK_BTIF_TRI_RX_DEFAULT | MTK_BTIF_TRI_LOOP_EN)) {
    st = MTK_CONNSYS_ERR_IO;
    goto restore;
  }

  /*
   * Stream in 4-byte chunks: on physical MediaTek MT6789 silicon, BTIF TX FIFO
   * holds ~12-13 bytes before THRE deasserts if RX is not drained concurrently.
   */
  while (idx < Length) {
    uint8_t rxBuf[4];
    size_t chunk = Length - idx;
    size_t rxGot = 0;
    size_t j;

    if (chunk > sizeof(rxBuf)) {
      chunk = sizeof(rxBuf);
    }

    st = MtkBt6631ifTxBytes(Ops, Pattern + idx, chunk, 500u, &sent);
    if (st != MTK_CONNSYS_OK || sent != chunk) {
      st = (st == MTK_CONNSYS_OK) ? MTK_CONNSYS_ERR_TIMEOUT : st;
      goto restore;
    }

    st = MtkBt6631ifRxBytes(Ops, rxBuf, chunk, 500u, &rxGot);
    if (st != MTK_CONNSYS_OK) {
      goto restore;
    }
    rxTotal += rxGot;
    for (j = 0; j < rxGot; ++j) {
      if (rxBuf[j] == Pattern[idx + j]) {
        ++matched;
      }
    }
    if (rxGot != chunk) {
      st = MTK_CONNSYS_ERR_TIMEOUT;
      goto restore;
    }
    idx += chunk;
  }

  st = (matched == Length && rxTotal == Length) ? MTK_CONNSYS_OK : MTK_CONNSYS_ERR_IO;

restore:
  (void)BtifW(Ops, MTK_BTIF_TRI_LVL, savedTri & ~MTK_BTIF_TRI_LOOP_EN);
  (void)BtifW(Ops, MTK_BTIF_HANDSHAKE, MTK_BTIF_HANDSHAKE_EN);
  (void)BtifPulseFifoReset(Ops);
  (void)BtifW(Ops, MTK_BTIF_IER, savedIer);
  if (MatchedBytes) {
    *MatchedBytes = matched;
  }
  return st;
}
