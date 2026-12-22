#ifndef MTK_WMT_H_
#define MTK_WMT_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MTK_WMT_PKT_CMD          0x01u
#define MTK_WMT_PKT_EVT          0x02u

/* Verified WMT opcodes from stock MT6789 wmt_drv.ko */
#define MTK_WMT_OP_PATCH         0x01u
#define MTK_WMT_OP_CFG           0x02u
#define MTK_WMT_OP_PWR_SV        0x03u
#define MTK_WMT_OP_STP_CON       0x04u
#define MTK_WMT_OP_STRAP_CONF    0x05u
#define MTK_WMT_OP_FUNC_CTRL     0x06u
#define MTK_WMT_OP_RESET         0x07u
#define MTK_WMT_OP_REG_RW        0x08u
#define MTK_WMT_OP_CO_CLOCK      0x0Au
#define MTK_WMT_OP_COEX          0x10u
#define MTK_WMT_OP_THERM         0x11u

typedef enum {
  MTK_WMT_DRV_BT   = 0,
  MTK_WMT_DRV_FM   = 1,
  MTK_WMT_DRV_GPS  = 2,
  MTK_WMT_DRV_WIFI = 3,
  MTK_WMT_DRV_WMT  = 4
} MTK_WMT_DRV_TYPE;

#define MTK_BT6631_ROM_PATCH_HDR_SIZE   48u

typedef struct {
  char     BuildDate[17];
  char     PlatformTag[5];
  uint16_t HwVer;
  uint16_t SwVer;
  uint16_t EmiOffsetTag;
  uint32_t EmiOffsetBytes;
  uint32_t PayloadOffset;
  uint32_t PayloadSize;
} MTK_BT6631_ROM_PATCH_INFO;

typedef struct {
  uint32_t CoexWmtAntMode;
  uint32_t WmtGpsLnaPin;
  uint32_t WmtGpsLnaEnable;
  uint32_t CoClockFlag;
  uint32_t BtTssiFromWifi;
  uint32_t BtTssiTarget;
  uint32_t WifiAntSwapMode;
  uint32_t WifiMainAntPolarity;
  uint32_t WifiAntSwapAntSelGpio;
} MTK_WMT_SOC_CFG;

size_t MtkWmtBuildResetCmd(uint8_t *Out, size_t Cap);
size_t MtkWmtBuildQueryStpCmd(uint8_t *Out, size_t Cap);
size_t MtkWmtBuildSetStpBtifCmd(uint8_t *Out, size_t Cap);
size_t MtkWmtBuildCoClockCmd(uint8_t *Out, size_t Cap);
size_t MtkWmtBuildFuncCtrlCmd(MTK_WMT_DRV_TYPE Drv, bool Enable, uint8_t *Out, size_t Cap);
size_t MtkWmtBuildSleepCmd(uint8_t *Out, size_t Cap);
size_t MtkWmtBuildHostAwakeCmd(uint8_t *Out, size_t Cap);
size_t MtkWmtBuildRegWriteCmd(uint32_t Addr, uint32_t Value, uint32_t Mask, uint8_t *Out, size_t Cap);

bool
MtkWmtValidateEvent(
  const uint8_t *Evt,
  size_t         EvtLen,
  uint8_t        ExpectedOpcode,
  uint8_t       *OutStatus
  );

bool
MtkWmtParseRomPatchHeader(
  const uint8_t      *FileData,
  size_t              FileSize,
  MTK_BT6631_ROM_PATCH_INFO *Info
  );

const char *
MtkWmtPatchFlavorForAdie(
  uint16_t AdieChipId
  );

bool
MtkWmtParseSocCfg(
  const char      *Text,
  size_t           TextLen,
  MTK_WMT_SOC_CFG *Cfg
  );

#endif /* MTK_WMT_H_ */
