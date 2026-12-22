#include "MtkWmt.h"
#include "MtkConnSysRegs.h"

static size_t
CopyConst(const uint8_t *Src, size_t Len, uint8_t *Out, size_t Cap)
{
  size_t i;
  if (!Out || Cap < Len) {
    return 0;
  }
  for (i = 0; i < Len; ++i) {
    Out[i] = Src[i];
  }
  return Len;
}

size_t MtkWmtBuildResetCmd(uint8_t *Out, size_t Cap)
{
  static const uint8_t kCmd[5] = { 0x01u, 0x07u, 0x01u, 0x00u, 0x04u };
  return CopyConst(kCmd, sizeof(kCmd), Out, Cap);
}

size_t MtkWmtBuildQueryStpCmd(uint8_t *Out, size_t Cap)
{
  static const uint8_t kCmd[5] = { 0x01u, 0x04u, 0x01u, 0x00u, 0x04u };
  return CopyConst(kCmd, sizeof(kCmd), Out, Cap);
}

size_t MtkWmtBuildSetStpBtifCmd(uint8_t *Out, size_t Cap)
{
  /* WMT_SET_STP_CMD.2316 from stock wmt_drv.ko: 01 04 05 00 03 db 0e 68 01 */
  static const uint8_t kCmd[9] = { 0x01u, 0x04u, 0x05u, 0x00u, 0x03u, 0xDBu, 0x0Eu, 0x68u, 0x01u };
  return CopyConst(kCmd, sizeof(kCmd), Out, Cap);
}

size_t MtkWmtBuildCoClockCmd(uint8_t *Out, size_t Cap)
{
  /* WMT_CORE_CO_CLOCK_CMD from stock wmt_drv.ko: 01 0a 02 00 08 03 */
  static const uint8_t kCmd[6] = { 0x01u, 0x0Au, 0x02u, 0x00u, 0x08u, 0x03u };
  return CopyConst(kCmd, sizeof(kCmd), Out, Cap);
}

size_t MtkWmtBuildFuncCtrlCmd(MTK_WMT_DRV_TYPE Drv, bool Enable, uint8_t *Out, size_t Cap)
{
  /* wmt_core_func_ctrl_cmd: 01 06 02 00 <drv_type> <on/off> */
  if (!Out || Cap < 6u) {
    return 0;
  }
  Out[0] = MTK_WMT_PKT_CMD;
  Out[1] = MTK_WMT_OP_FUNC_CTRL;
  Out[2] = 0x02u;
  Out[3] = 0x00u;
  Out[4] = (uint8_t)Drv;
  Out[5] = Enable ? 0x01u : 0x00u;
  return 6u;
}

size_t MtkWmtBuildSleepCmd(uint8_t *Out, size_t Cap)
{
  static const uint8_t kCmd[5] = { 0x01u, 0x03u, 0x01u, 0x00u, 0x01u };
  return CopyConst(kCmd, sizeof(kCmd), Out, Cap);
}

size_t MtkWmtBuildHostAwakeCmd(uint8_t *Out, size_t Cap)
{
  static const uint8_t kCmd[5] = { 0x01u, 0x03u, 0x01u, 0x00u, 0x02u };
  return CopyConst(kCmd, sizeof(kCmd), Out, Cap);
}

size_t MtkWmtBuildRegWriteCmd(uint32_t Addr, uint32_t Value, uint32_t Mask, uint8_t *Out, size_t Cap)
{
  if (!Out || Cap < 20u) {
    return 0;
  }
  Out[0]  = MTK_WMT_PKT_CMD;
  Out[1]  = MTK_WMT_OP_REG_RW;
  Out[2]  = 0x10u;
  Out[3]  = 0x00u;
  Out[4]  = 0x00u; /* write */
  Out[5]  = 0x01u; /* count */
  Out[6]  = 0x00u;
  Out[7]  = 0x01u;
  Out[8]  = (uint8_t)(Addr & 0xFFu);
  Out[9]  = (uint8_t)((Addr >> 8) & 0xFFu);
  Out[10] = (uint8_t)((Addr >> 16) & 0xFFu);
  Out[11] = (uint8_t)((Addr >> 24) & 0xFFu);
  Out[12] = (uint8_t)(Value & 0xFFu);
  Out[13] = (uint8_t)((Value >> 8) & 0xFFu);
  Out[14] = (uint8_t)((Value >> 16) & 0xFFu);
  Out[15] = (uint8_t)((Value >> 24) & 0xFFu);
  Out[16] = (uint8_t)(Mask & 0xFFu);
  Out[17] = (uint8_t)((Mask >> 8) & 0xFFu);
  Out[18] = (uint8_t)((Mask >> 16) & 0xFFu);
  Out[19] = (uint8_t)((Mask >> 24) & 0xFFu);
  return 20u;
}

bool
MtkWmtValidateEvent(
  const uint8_t *Evt,
  size_t         EvtLen,
  uint8_t        ExpectedOpcode,
  uint8_t       *OutStatus
  )
{
  uint16_t sduLen;

  if (!Evt || EvtLen < 5u) {
    return false;
  }
  if (Evt[0] != MTK_WMT_PKT_EVT || Evt[1] != ExpectedOpcode) {
    return false;
  }
  sduLen = (uint16_t)Evt[2] | ((uint16_t)Evt[3] << 8);
  if (sduLen < 1u || (size_t)sduLen + 4u != EvtLen) {
    return false;
  }
  if (OutStatus) {
    *OutStatus = Evt[4];
  }
  return (Evt[4] == 0x00u);
}

bool
MtkWmtParseRomPatchHeader(
  const uint8_t      *FileData,
  size_t              FileSize,
  MTK_BT6631_ROM_PATCH_INFO *Info
  )
{
  size_t i;
  uint16_t emiTag;
  uint32_t emiOff;

  if (!FileData || !Info || FileSize <= MTK_BT6631_ROM_PATCH_HDR_SIZE) {
    return false;
  }
  if (FileData[16] != 'A' || FileData[17] != 'L' ||
      FileData[18] != 'P' || FileData[19] != 'S') {
    return false;
  }

  for (i = 0; i < 16u; ++i) {
    Info->BuildDate[i] = (char)FileData[i];
  }
  Info->BuildDate[16] = '\0';
  for (i = 0; i < 4u; ++i) {
    Info->PlatformTag[i] = (char)FileData[16u + i];
  }
  Info->PlatformTag[4] = '\0';

  Info->HwVer = (uint16_t)(((uint16_t)FileData[20] << 8) | FileData[21]);
  Info->SwVer = (uint16_t)(((uint16_t)FileData[22] << 8) | FileData[23]);

  /*
   * Direct-EMI offset tag at bytes [26..27] (little-endian hi-word of 0xF0xx0000):
   *   MCU:  [26]=0x00, [27]=0xF0 -> 0xF0000000 -> EMI +0x000000
   *   BT:   [26]=0x17, [27]=0xF0 -> 0xF0170000 -> EMI +0x170000
   *   WIFI: [26]=0x2A, [27]=0xF0 -> 0xF02A0000 -> EMI +0x2A0000
   */
  emiTag = (uint16_t)FileData[26] | ((uint16_t)FileData[27] << 8);
  if ((emiTag & 0xFF00u) != 0xF000u) {
    return false;
  }
  emiOff = ((uint32_t)(emiTag & 0x00FFu)) << 16;

  Info->EmiOffsetTag   = emiTag;
  Info->EmiOffsetBytes = emiOff;
  Info->PayloadOffset  = MTK_BT6631_ROM_PATCH_HDR_SIZE;
  Info->PayloadSize    = (uint32_t)(FileSize - MTK_BT6631_ROM_PATCH_HDR_SIZE);

  if (Info->HwVer != MTK_BT6631_CONSYS_EXPECT_HWVER ||
      Info->EmiOffsetBytes + Info->PayloadSize > MTK_BT6631_CONSYS_EMI_SIZE) {
    return false;
  }
  return true;
}

const char *
MtkWmtPatchFlavorForAdie(
  uint16_t AdieChipId
  )
{
  if (AdieChipId == MTK_BT6631_ADIE_MT6631) {
    return "1d_1";
  }
  if (AdieChipId == MTK_BT6631_ADIE_MT6635) {
    return "1e_1";
  }
  return NULL;
}

static bool
KeyEq(const char *Start, size_t Len, const char *Target)
{
  size_t i = 0;
  while (i < Len && Target[i] != '\0') {
    if (Start[i] != Target[i]) {
      return false;
    }
    ++i;
  }
  return (i == Len && Target[i] == '\0');
}

static bool
ParseU32(const char *Start, size_t Len, uint32_t *Out)
{
  uint32_t acc = 0;
  size_t i = 0;
  if (Len == 0) {
    return false;
  }
  while (i < Len && (Start[i] == ' ' || Start[i] == '\t')) {
    ++i;
  }
  if (i >= Len || Start[i] < '0' || Start[i] > '9') {
    return false;
  }
  while (i < Len && Start[i] >= '0' && Start[i] <= '9') {
    acc = acc * 10u + (uint32_t)(Start[i] - '0');
    ++i;
  }
  *Out = acc;
  return true;
}

bool
MtkWmtParseSocCfg(
  const char      *Text,
  size_t           TextLen,
  MTK_WMT_SOC_CFG *Cfg
  )
{
  size_t pos = 0;
  bool any = false;

  if (!Text || !Cfg) {
    return false;
  }
  Cfg->CoexWmtAntMode        = 0;
  Cfg->WmtGpsLnaPin          = 0;
  Cfg->WmtGpsLnaEnable       = 0;
  Cfg->CoClockFlag           = 0;
  Cfg->BtTssiFromWifi        = 0;
  Cfg->BtTssiTarget          = 0;
  Cfg->WifiAntSwapMode       = 0;
  Cfg->WifiMainAntPolarity   = 0;
  Cfg->WifiAntSwapAntSelGpio = 0;

  while (pos < TextLen) {
    size_t lineStart = pos;
    size_t lineEnd;
    size_t eq = TextLen;
    size_t kEnd;
    uint32_t val = 0;

    while (pos < TextLen && Text[pos] != '\n' && Text[pos] != '\r') {
      if (Text[pos] == '=' && eq == TextLen) {
        eq = pos;
      }
      ++pos;
    }
    lineEnd = pos;
    while (pos < TextLen && (Text[pos] == '\n' || Text[pos] == '\r')) {
      ++pos;
    }

    if (eq == TextLen || eq == lineStart || Text[lineStart] == '#') {
      continue;
    }
    kEnd = eq;
    while (kEnd > lineStart && (Text[kEnd - 1] == ' ' || Text[kEnd - 1] == '\t')) {
      --kEnd;
    }
    if (!ParseU32(Text + eq + 1, lineEnd - (eq + 1), &val)) {
      continue;
    }

    if (KeyEq(Text + lineStart, kEnd - lineStart, "coex_wmt_ant_mode")) {
      Cfg->CoexWmtAntMode = val; any = true;
    } else if (KeyEq(Text + lineStart, kEnd - lineStart, "wmt_gps_lna_pin")) {
      Cfg->WmtGpsLnaPin = val; any = true;
    } else if (KeyEq(Text + lineStart, kEnd - lineStart, "wmt_gps_lna_enable")) {
      Cfg->WmtGpsLnaEnable = val; any = true;
    } else if (KeyEq(Text + lineStart, kEnd - lineStart, "co_clock_flag")) {
      Cfg->CoClockFlag = val; any = true;
    } else if (KeyEq(Text + lineStart, kEnd - lineStart, "bt_tssi_from_wifi")) {
      Cfg->BtTssiFromWifi = val; any = true;
    } else if (KeyEq(Text + lineStart, kEnd - lineStart, "bt_tssi_target")) {
      Cfg->BtTssiTarget = val; any = true;
    } else if (KeyEq(Text + lineStart, kEnd - lineStart, "wifi_ant_swap_mode")) {
      Cfg->WifiAntSwapMode = val; any = true;
    } else if (KeyEq(Text + lineStart, kEnd - lineStart, "wifi_main_ant_polarity")) {
      Cfg->WifiMainAntPolarity = val; any = true;
    } else if (KeyEq(Text + lineStart, kEnd - lineStart, "wifi_ant_swap_ant_sel_gpio")) {
      Cfg->WifiAntSwapAntSelGpio = val; any = true;
    }
  }
  return any;
}
