#ifndef MTK_BTIF_H_
#define MTK_BTIF_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "MtkConnSysHw.h"

MTK_CONNSYS_STATUS
MtkBt6631ifInitPio(
  const MTK_CONNSYS_IO_OPS *Ops,
  bool                      EnableRxIrq
  );

MTK_CONNSYS_STATUS
MtkBt6631ifWakeupConnSys(
  const MTK_CONNSYS_IO_OPS *Ops
  );

MTK_CONNSYS_STATUS
MtkBt6631ifTxBytes(
  const MTK_CONNSYS_IO_OPS *Ops,
  const uint8_t            *Data,
  size_t                    Length,
  uint32_t                  MaxPollsPerByte,
  size_t                   *BytesSent
  );

MTK_CONNSYS_STATUS
MtkBt6631ifRxBytes(
  const MTK_CONNSYS_IO_OPS *Ops,
  uint8_t                  *Buffer,
  size_t                    MaxLength,
  uint32_t                  MaxIdlePolls,
  size_t                   *BytesRead
  );

MTK_CONNSYS_STATUS
MtkBt6631ifRunLoopbackSelfTest(
  const MTK_CONNSYS_IO_OPS *Ops,
  const uint8_t            *Pattern,
  size_t                    Length,
  size_t                   *MatchedBytes
  );

#endif /* MTK_BTIF_H_ */
