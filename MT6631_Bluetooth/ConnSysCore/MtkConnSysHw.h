#ifndef MTK_CONNSYS_HW_H_
#define MTK_CONNSYS_HW_H_

#include <stdbool.h>
#include <stdint.h>

typedef enum {
  MTK_CONNSYS_OK = 0,
  MTK_CONNSYS_ERR_INVALID_ARG = -1,
  MTK_CONNSYS_ERR_TIMEOUT = -2,
  MTK_CONNSYS_ERR_CHIPID_MISMATCH = -3,
  MTK_CONNSYS_ERR_ADIE_NOT_FOUND = -4,
  MTK_CONNSYS_ERR_IO = -5,
  MTK_CONNSYS_ERR_EMI_ALIGN = -6,
  MTK_CONNSYS_ERR_SMC = -7
} MTK_CONNSYS_STATUS;

typedef enum {
  MTK_CONNSYS_REG_INFRACFG_AO = 0,
  MTK_CONNSYS_REG_GPIO,
  MTK_CONNSYS_REG_SPM,
  MTK_CONNSYS_REG_TOPRGU,
  MTK_CONNSYS_REG_IOCFG_CONNSYS,
  MTK_CONNSYS_REG_CONSYS_MCU,
  MTK_CONNSYS_REG_MCU_TOP_MISC_OFF,
  MTK_CONNSYS_REG_CONSYS_CHIPID,
  MTK_CONNSYS_REG_CONSYS_MEM_PDN,
  MTK_CONNSYS_REG_MCU_TOP_MISC_ON,
  MTK_CONNSYS_REG_CONSYS_RF_SPI,
  MTK_CONNSYS_REG_BTIF,
  MTK_CONNSYS_REG_BANK_COUNT
} MTK_CONNSYS_REG_BANK;

typedef struct {
  void *Context;
  bool (*Read32)(void *Context, MTK_CONNSYS_REG_BANK Bank, uint32_t Offset, uint32_t *Value);
  bool (*Write32)(void *Context, MTK_CONNSYS_REG_BANK Bank, uint32_t Offset, uint32_t Value);
  bool (*PwrapRead16)(void *Context, uint32_t Addr, uint16_t *Value);
  bool (*PwrapWrite16)(void *Context, uint32_t Addr, uint16_t Value);
  int64_t (*SmcCall)(void *Context, uint64_t X0, uint64_t X1, uint64_t X2, uint64_t X3, uint64_t X4);
  void (*DelayUs)(void *Context, uint32_t Microseconds);
} MTK_CONNSYS_IO_OPS;

typedef struct {
  uint64_t X0;
  uint64_t X1;
  uint64_t X2;
  uint64_t X3;
  uint64_t X4;
} MTK_BT6631_EMIMPU_SMC_CALL;

typedef struct {
  MTK_BT6631_EMIMPU_SMC_CALL Group1;
  MTK_BT6631_EMIMPU_SMC_CALL Group0;
} MTK_BT6631_EMIMPU_PLAN;

typedef struct {
  uint32_t ChipId;
  uint32_t ConfigId;
  uint32_t HwVer;
  uint32_t FwVer;
  uint16_t AdieChipId;
  bool     PwrStatusOn;
  bool     BtifClockUngated;
} MTK_CONNSYS_PROBE_INFO;

MTK_CONNSYS_STATUS
MtkConnSysBuildEmiMpuPlan(
  uint64_t         EmiPhysAddr,
  uint32_t         EmiSize,
  MTK_BT6631_EMIMPU_PLAN *Plan
  );

MTK_CONNSYS_STATUS
MtkConnSysApplyEmiMpu(
  const MTK_CONNSYS_IO_OPS *Ops,
  uint64_t                  EmiPhysAddr,
  uint32_t                  EmiSize
  );

MTK_CONNSYS_STATUS
MtkConnSysEnablePmicRails(
  const MTK_CONNSYS_IO_OPS *Ops,
  bool                      EnableBt33,
  bool                      EnableWifi33
  );

MTK_CONNSYS_STATUS
MtkConnSysClockGateBtif(
  const MTK_CONNSYS_IO_OPS *Ops,
  bool                      Enable
  );

MTK_CONNSYS_STATUS
MtkConnSysSetIfPinmux(
  const MTK_CONNSYS_IO_OPS *Ops,
  bool                      Enable
  );

MTK_CONNSYS_STATUS
MtkConnSysPowerOnCore(
  const MTK_CONNSYS_IO_OPS *Ops,
  uint64_t                  EmiPhysAddr,
  uint32_t                  EmiSize,
  bool                      CoClockEnable
  );

MTK_CONNSYS_STATUS
MtkConnSysPollChipId(
  const MTK_CONNSYS_IO_OPS *Ops,
  uint32_t                  MaxPolls,
  MTK_CONNSYS_PROBE_INFO   *Info
  );

MTK_CONNSYS_STATUS
MtkConnSysReleaseResetAndPollChipId(
  const MTK_CONNSYS_IO_OPS *Ops,
  uint32_t                  MaxPolls,
  MTK_CONNSYS_PROBE_INFO   *Info
  );

MTK_CONNSYS_STATUS
MtkConnSysPollGotoIdle(
  const MTK_CONNSYS_IO_OPS *Ops,
  uint32_t                  MaxPolls,
  uint32_t                 *OutIdleReg,
  uint32_t                 *OutCpupcr
  );

MTK_CONNSYS_STATUS
MtkConnSysDetectAdie(
  const MTK_CONNSYS_IO_OPS *Ops,
  uint16_t                 *AdieChipId
  );

MTK_CONNSYS_STATUS
MtkConnSysDetectAdieRaw(
  const MTK_CONNSYS_IO_OPS *Ops,
  uint16_t                 *AdieChipId,
  uint32_t                 *Raw6631,
  uint32_t                 *Raw6635
  );

MTK_CONNSYS_STATUS
MtkConnSysSelectAdie(
  const MTK_CONNSYS_IO_OPS *Ops,
  uint16_t                  AdieChipId
  );

MTK_CONNSYS_STATUS
MtkConnSysPowerOffCore(
  const MTK_CONNSYS_IO_OPS *Ops
  );

MTK_CONNSYS_STATUS
MtkConnSysReadStatusSnapshot(
  const MTK_CONNSYS_IO_OPS *Ops,
  MTK_CONNSYS_PROBE_INFO   *Info
  );

#endif /* MTK_CONNSYS_HW_H_ */
