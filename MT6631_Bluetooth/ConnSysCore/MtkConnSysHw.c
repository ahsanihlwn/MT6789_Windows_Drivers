#include <stddef.h>
#include "MtkConnSysHw.h"
#include "MtkConnSysRegs.h"

static bool
RegR(const MTK_CONNSYS_IO_OPS *Ops, MTK_CONNSYS_REG_BANK Bank, uint32_t Off, uint32_t *Val)
{
  if (!Ops || !Ops->Read32 || !Val) {
    return false;
  }
  return Ops->Read32(Ops->Context, Bank, Off, Val);
}

static bool
RegW(const MTK_CONNSYS_IO_OPS *Ops, MTK_CONNSYS_REG_BANK Bank, uint32_t Off, uint32_t Val)
{
  if (!Ops || !Ops->Write32) {
    return false;
  }
  return Ops->Write32(Ops->Context, Bank, Off, Val);
}

static bool
RegModify(
  const MTK_CONNSYS_IO_OPS *Ops,
  MTK_CONNSYS_REG_BANK      Bank,
  uint32_t                  Off,
  uint32_t                  ClearMask,
  uint32_t                  SetMask
  )
{
  uint32_t val = 0;
  if (!RegR(Ops, Bank, Off, &val)) {
    return false;
  }
  val = (val & ~ClearMask) | SetMask;
  return RegW(Ops, Bank, Off, val);
}

static void
DelayUs(const MTK_CONNSYS_IO_OPS *Ops, uint32_t Us)
{
  if (Ops && Ops->DelayUs) {
    Ops->DelayUs(Ops->Context, Us);
  }
}

static MTK_CONNSYS_STATUS
PollBits(
  const MTK_CONNSYS_IO_OPS *Ops,
  MTK_CONNSYS_REG_BANK      Bank,
  uint32_t                  Off,
  uint32_t                  Mask,
  uint32_t                  Expected,
  uint32_t                  MaxPolls,
  uint32_t                  StepUs
  )
{
  uint32_t i;
  uint32_t val = 0;
  for (i = 0; i < MaxPolls; ++i) {
    if (!RegR(Ops, Bank, Off, &val)) {
      return MTK_CONNSYS_ERR_IO;
    }
    if ((val & Mask) == Expected) {
      return MTK_CONNSYS_OK;
    }
    if (StepUs > 0) {
      DelayUs(Ops, StepUs);
    }
  }
  return MTK_CONNSYS_ERR_TIMEOUT;
}

MTK_CONNSYS_STATUS
MtkConnSysBuildEmiMpuPlan(
  uint64_t         EmiPhysAddr,
  uint32_t         EmiSize,
  MTK_BT6631_EMIMPU_PLAN *Plan
  )
{
  uint64_t startShift;
  uint64_t endShift;

  if (!Plan || EmiSize == 0) {
    return MTK_CONNSYS_ERR_INVALID_ARG;
  }
  if ((EmiPhysAddr & (MTK_BT6631_CONSYS_EMI_ALIGN - 1u)) != 0 ||
      EmiSize < MTK_BT6631_CONSYS_EMI_SIZE ||
      (EmiSize & 0xFFFFu) != 0 ||
      EmiPhysAddr >= MTK_BT6631_CONSYS_EMI_MAX_ADDR ||
      (EmiPhysAddr + (uint64_t)EmiSize) > MTK_BT6631_CONSYS_EMI_MAX_ADDR) {
    return MTK_CONNSYS_ERR_EMI_ALIGN;
  }

  /*
   * Verified in stock MT6789 tee.img BL31 0x482162f4 (MTK_SIP_BL_EMIMPU_CONTROL
   * 0xC2000415): SA[r] = (start>>16) - 0x4000, EA[r] = (end_excl>>16) - 0x4001.
   * Passing exclusive (EmiPhysAddr + EmiSize) >> 16 matches BL31 0x48207e94.
   */
  startShift = (EmiPhysAddr >> 16) & 0x00FFFFFFull;
  endShift   = ((EmiPhysAddr + (uint64_t)EmiSize) >> 16) & 0x00FFFFFFull;

  /* Group 1 (domains 8..15): all MTK_EMIMPU_FORBIDDEN (5) */
  Plan->Group1.X0 = MTK_BT6631_SIP_EMIMPU_CONTROL;
  Plan->Group1.X1 = MTK_BT6631_EMIMPU_OP_SET;
  Plan->Group1.X2 = startShift | ((uint64_t)MTK_BT6631_EMIMPU_REGION_CONN << 24);
  Plan->Group1.X3 = endShift   | (1ull << 24);
  Plan->Group1.X4 = MTK_BT6631_EMIMPU_APC_GROUP1;

  /* Group 0 (domains 0..7): AP(0)=0, CONNSYS(2)=0, others=5 */
  Plan->Group0.X0 = MTK_BT6631_SIP_EMIMPU_CONTROL;
  Plan->Group0.X1 = MTK_BT6631_EMIMPU_OP_SET;
  Plan->Group0.X2 = startShift | ((uint64_t)MTK_BT6631_EMIMPU_REGION_CONN << 24);
  Plan->Group0.X3 = endShift   | (0ull << 24);
  Plan->Group0.X4 = MTK_BT6631_EMIMPU_APC_GROUP0;

  return MTK_CONNSYS_OK;
}

MTK_CONNSYS_STATUS
MtkConnSysApplyEmiMpu(
  const MTK_CONNSYS_IO_OPS *Ops,
  uint64_t                  EmiPhysAddr,
  uint32_t                  EmiSize
  )
{
  MTK_BT6631_EMIMPU_PLAN plan;
  MTK_CONNSYS_STATUS st;
  int64_t rc;

  if (!Ops || !Ops->SmcCall) {
    return MTK_CONNSYS_ERR_INVALID_ARG;
  }
  st = MtkConnSysBuildEmiMpuPlan(EmiPhysAddr, EmiSize, &plan);
  if (st != MTK_CONNSYS_OK) {
    return st;
  }

  rc = Ops->SmcCall(Ops->Context, plan.Group1.X0, plan.Group1.X1,
                    plan.Group1.X2, plan.Group1.X3, plan.Group1.X4);
  if (rc != 0) {
    return MTK_CONNSYS_ERR_SMC;
  }
  rc = Ops->SmcCall(Ops->Context, plan.Group0.X0, plan.Group0.X1,
                    plan.Group0.X2, plan.Group0.X3, plan.Group0.X4);
  if (rc != 0) {
    return MTK_CONNSYS_ERR_SMC;
  }
  return MTK_CONNSYS_OK;
}

MTK_CONNSYS_STATUS
MtkConnSysEnablePmicRails(
  const MTK_CONNSYS_IO_OPS *Ops,
  bool                      EnableBt33,
  bool                      EnableWifi33
  )
{
  uint16_t val = 0;

  if (!Ops || !Ops->PwrapRead16 || !Ops->PwrapWrite16) {
    return MTK_CONNSYS_ERR_INVALID_ARG;
  }

  /* VCN18 (1.8 V core) */
  if (!Ops->PwrapWrite16(Ops->Context, MTK_BT6631_PMIC_VCN18_CON0, 0x0001u) ||
      !Ops->PwrapWrite16(Ops->Context, MTK_BT6631_PMIC_VCN18_CON1, 0x0003u) ||
      !Ops->PwrapWrite16(Ops->Context, MTK_BT6631_PMIC_VCN18_OP_CFG, 0x0002u)) {
    return MTK_CONNSYS_ERR_IO;
  }

  /* VCN28 (2.8 V, also marked always-on in stock DTB) */
  if (!Ops->PwrapWrite16(Ops->Context, MTK_BT6631_PMIC_VCN28_CON0, 0x0001u) ||
      !Ops->PwrapWrite16(Ops->Context, MTK_BT6631_PMIC_VCN28_CON1, 0x0003u) ||
      !Ops->PwrapWrite16(Ops->Context, MTK_BT6631_PMIC_VCN28_OP_EN, 0x0001u) ||
      !Ops->PwrapWrite16(Ops->Context, MTK_BT6631_PMIC_VCN28_OP_EN2, 0x0001u) ||
      !Ops->PwrapWrite16(Ops->Context, MTK_BT6631_PMIC_VCN28_OP_CFG, 0x0000u)) {
    return MTK_CONNSYS_ERR_IO;
  }

  /* VCN33 voltage selection: 3.3 V (bits [9:8] = 1); match consys_hw_vcn18_ctrl (0x5194..0x51bc) */
  if (!Ops->PwrapRead16(Ops->Context, MTK_BT6631_PMIC_VCN33_ANA_CON0, &val)) {
    return MTK_CONNSYS_ERR_IO;
  }
  val = (uint16_t)((val & ~0x0300u) | 0x0100u);
  if (!Ops->PwrapWrite16(Ops->Context, MTK_BT6631_PMIC_VCN33_ANA_CON0, val)) {
    return MTK_CONNSYS_ERR_IO;
  }

  if (EnableBt33) {
    if (!Ops->PwrapWrite16(Ops->Context, MTK_BT6631_PMIC_VCN33_BT_CON0, 0x0001u) ||
        !Ops->PwrapWrite16(Ops->Context, MTK_BT6631_PMIC_VCN33_BT_CON1, 0x0003u) ||
        !Ops->PwrapWrite16(Ops->Context, MTK_BT6631_PMIC_VCN33_OP_CFG, 0x0002u)) {
      return MTK_CONNSYS_ERR_IO;
    }
  } else {
    if (!Ops->PwrapWrite16(Ops->Context, MTK_BT6631_PMIC_VCN33_OP_CFG, 0x0000u)) {
      return MTK_CONNSYS_ERR_IO;
    }
  }
  if (EnableWifi33) {
    if (!Ops->PwrapWrite16(Ops->Context, MTK_BT6631_PMIC_VCN33_WF_CON0, 0x0001u)) {
      return MTK_CONNSYS_ERR_IO;
    }
  }

  /* DCXO XO_WCN (EXTBUF2): force SW mode (bits [4:3] = 0) + SW_EN (bit 5 = 1) so 26 MHz XO is live */
  if (!Ops->PwrapRead16(Ops->Context, MTK_BT6631_PMIC_DCXO_CW00, &val)) {
    return MTK_CONNSYS_ERR_IO;
  }
  val = (uint16_t)((val & ~(3u << 3)) | (1u << 5));
  if (!Ops->PwrapWrite16(Ops->Context, MTK_BT6631_PMIC_DCXO_CW00, val)) {
    return MTK_CONNSYS_ERR_IO;
  }

  DelayUs(Ops, 1000u);
  return MTK_CONNSYS_OK;
}

MTK_CONNSYS_STATUS
MtkConnSysClockGateBtif(
  const MTK_CONNSYS_IO_OPS *Ops,
  bool                      Enable
  )
{
  uint32_t cg0Reg = Enable ? MTK_BT6631_INFRA_CG0_CLR : MTK_BT6631_INFRA_CG0_SET;
  uint32_t cg3Reg = Enable ? MTK_BT6631_INFRA_CG3_CLR : MTK_BT6631_INFRA_CG3_SET;

  if (!Ops) {
    return MTK_CONNSYS_ERR_INVALID_ARG;
  }
  if (!RegW(Ops, MTK_CONNSYS_REG_INFRACFG_AO, cg0Reg, MTK_BT6631_INFRA_CG0_BTIF | MTK_BT6631_INFRA_CG0_APDMA_PS) ||
      !RegW(Ops, MTK_CONNSYS_REG_INFRACFG_AO, cg3Reg, MTK_BT6631_INFRA_CG3_CCIF4_AP)) {
    return MTK_CONNSYS_ERR_IO;
  }
  return MTK_CONNSYS_OK;
}

MTK_CONNSYS_STATUS
MtkConnSysSetIfPinmux(
  const MTK_CONNSYS_IO_OPS *Ops,
  bool                      Enable
  )
{
  if (!Ops) {
    return MTK_CONNSYS_ERR_INVALID_ARG;
  }
  if (Enable) {
    if (!RegModify(Ops, MTK_CONNSYS_REG_GPIO, MTK_BT6631_GPIO_CONNSYS_MODE0, 0x77777770u, 0x11111110u) ||
        !RegModify(Ops, MTK_CONNSYS_REG_GPIO, MTK_BT6631_GPIO_CONNSYS_MODE1, 0x00000077u, 0x00000011u) ||
        !RegModify(Ops, MTK_CONNSYS_REG_IOCFG_CONNSYS, MTK_BT6631_IOCFG_CONNSYS_DRV, 0x3FFFFFF0u, 0x00009048u)) {
      return MTK_CONNSYS_ERR_IO;
    }
  } else {
    if (!RegModify(Ops, MTK_CONNSYS_REG_GPIO, MTK_BT6631_GPIO_CONNSYS_MODE0, 0x77777770u, 0x00000000u) ||
        !RegModify(Ops, MTK_CONNSYS_REG_GPIO, MTK_BT6631_GPIO_CONNSYS_MODE1, 0x00000077u, 0x00000000u)) {
      return MTK_CONNSYS_ERR_IO;
    }
  }
  return MTK_CONNSYS_OK;
}

MTK_CONNSYS_STATUS
MtkConnSysPowerOnCore(
  const MTK_CONNSYS_IO_OPS *Ops,
  uint64_t                  EmiPhysAddr,
  uint32_t                  EmiSize,
  bool                      CoClockEnable
  )
{
  uint32_t val = 0;
  MTK_CONNSYS_STATUS st;

  if (!Ops) {
    return MTK_CONNSYS_ERR_INVALID_ARG;
  }
  if (EmiPhysAddr != 0) {
    MTK_BT6631_EMIMPU_PLAN checkPlan;
    st = MtkConnSysBuildEmiMpuPlan(EmiPhysAddr, EmiSize, &checkPlan);
    if (st != MTK_CONNSYS_OK) {
      return st;
    }
  }

  /* 1. Enable SPM register writes (consys_hw_spm_clk_gating_enable_mt6789_gen) */
  if (!RegR(Ops, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_POWERON_CFG_EN, &val)) {
    return MTK_CONNSYS_ERR_IO;
  }
  val = (val & 0x0000FFFEu) | MTK_CONNSYS_SPM_PROJECT_CODE | 1u;
  if (!RegW(Ops, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_POWERON_CFG_EN, val)) {
    return MTK_CONNSYS_ERR_IO;
  }

  /* 2. Assert TOPRGU ConnSys reset before power-on */
  if (!RegR(Ops, MTK_CONNSYS_REG_TOPRGU, MTK_BT6631_TOPRGU_SWSYSRST, &val)) {
    return MTK_CONNSYS_ERR_IO;
  }
  val = (val | MTK_BT6631_TOPRGU_CONNSYS_RST | MTK_BT6631_TOPRGU_KEY);
  if (!RegW(Ops, MTK_CONNSYS_REG_TOPRGU, MTK_BT6631_TOPRGU_SWSYSRST, val)) {
    return MTK_CONNSYS_ERR_IO;
  }

  /* 3. SCPSYS MT6789_POWER_DOMAIN_CONN power-on sequence */
  if (!RegModify(Ops, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_CONN_PWR_CON, 0u, MTK_CONNSYS_SPM_PWR_ON)) {
    return MTK_CONNSYS_ERR_IO;
  }
  st = PollBits(Ops, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_PWR_STATUS,
                MTK_CONNSYS_SPM_CONN_STATUS_BIT, MTK_CONNSYS_SPM_CONN_STATUS_BIT, 200u, 50u);
  if (st != MTK_CONNSYS_OK) {
    return st;
  }

  if (!RegModify(Ops, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_CONN_PWR_CON, 0u, MTK_CONNSYS_SPM_PWR_ON_2ND)) {
    return MTK_CONNSYS_ERR_IO;
  }
  st = PollBits(Ops, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_PWR_STATUS_2ND,
                MTK_CONNSYS_SPM_CONN_STATUS_BIT, MTK_CONNSYS_SPM_CONN_STATUS_BIT, 200u, 50u);
  if (st != MTK_CONNSYS_OK) {
    return st;
  }

  /* Match consys_hw_power_ctrl_mt6789_gen (0x10d44..0x10d8c): CLK_DIS=0 -> 10us -> ISO=0, RST_B=1 -> 5ms */
  if (!RegModify(Ops, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_CONN_PWR_CON, MTK_CONNSYS_SPM_PWR_CLK_DIS, 0u)) {
    return MTK_CONNSYS_ERR_IO;
  }
  DelayUs(Ops, 10u);
  if (!RegModify(Ops, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_CONN_PWR_CON, MTK_CONNSYS_SPM_PWR_ISO, 0u) ||
      !RegModify(Ops, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_CONN_PWR_CON, 0u, MTK_CONNSYS_SPM_PWR_RST_B)) {
    return MTK_CONNSYS_ERR_IO;
  }
  DelayUs(Ops, 5100u);

  /* 4. Release INFRACFG_AO ConnSys bus protections in exact stock 1-by-1 order (0x10d90..0x10e00) */
  if (!RegW(Ops, MTK_CONNSYS_REG_INFRACFG_AO, MTK_BT6631_INFRA_TOPAXI_PROT1_CLR, MTK_BT6631_INFRA_CONN_PROT1_MASK)) {
    return MTK_CONNSYS_ERR_IO;
  }
  st = PollBits(Ops, MTK_CONNSYS_REG_INFRACFG_AO, MTK_BT6631_INFRA_TOPAXI_PROT1_STA1,
                MTK_BT6631_INFRA_CONN_PROT1_MASK, 0u, 200u, 50u);
  if (st != MTK_CONNSYS_OK) {
    return st;
  }

  if (!RegW(Ops, MTK_CONNSYS_REG_INFRACFG_AO, MTK_BT6631_INFRA_TOPAXI_PROT0_CLR, (1u << 14))) {
    return MTK_CONNSYS_ERR_IO;
  }
  st = PollBits(Ops, MTK_CONNSYS_REG_INFRACFG_AO, MTK_BT6631_INFRA_TOPAXI_PROT0_STA1,
                (1u << 14), 0u, 200u, 50u);
  if (st != MTK_CONNSYS_OK) {
    return st;
  }

  if (!RegW(Ops, MTK_CONNSYS_REG_INFRACFG_AO, MTK_BT6631_INFRA_TOPAXI_PROT0_CLR, (1u << 18))) {
    return MTK_CONNSYS_ERR_IO;
  }
  st = PollBits(Ops, MTK_CONNSYS_REG_INFRACFG_AO, MTK_BT6631_INFRA_TOPAXI_PROT0_STA1,
                (1u << 18), 0u, 200u, 50u);
  if (st != MTK_CONNSYS_OK) {
    return st;
  }

  if (!RegW(Ops, MTK_CONNSYS_REG_INFRACFG_AO, MTK_BT6631_INFRA_TOPAXI_PROT0_CLR, (1u << 13))) {
    return MTK_CONNSYS_ERR_IO;
  }
  st = PollBits(Ops, MTK_CONNSYS_REG_INFRACFG_AO, MTK_BT6631_INFRA_TOPAXI_PROT0_STA1,
                (1u << 13), 0u, 200u, 50u);
  if (st != MTK_CONNSYS_OK) {
    return st;
  }

  /* 5. Ungate BTIF & CCIF4 clocks */
  st = MtkConnSysClockGateBtif(Ops, true);
  if (st != MTK_CONNSYS_OK) {
    return st;
  }

  /* 6. Clear misc_off reset bit while MCU held in reset */
  if (!RegModify(Ops, MTK_CONNSYS_REG_MCU_TOP_MISC_OFF, MTK_BT6631_MISC_OFF_RST_CTRL, MTK_BT6631_MISC_OFF_RST_BIT, 0u)) {
    return MTK_CONNSYS_ERR_IO;
  }

  /* 7. Interface pinmux, XO osc ctrl, MCU mem PDN delay, EMI HW mode */
  st = MtkConnSysSetIfPinmux(Ops, true);
  if (st != MTK_CONNSYS_OK) {
    return st;
  }

  if (CoClockEnable) {
    /* Verified in consys_set_xo_osc_ctrl_mt6789_gen (0x114fc..0x11580): RMW low 16 bits of 0x200! */
    if (!RegModify(Ops, MTK_CONNSYS_REG_MCU_TOP_MISC_ON, MTK_BT6631_MISC_ON_XO_CTRL2, (1u << 7), 0u) ||
        !RegModify(Ops, MTK_CONNSYS_REG_MCU_TOP_MISC_ON, MTK_BT6631_MISC_ON_XO_CTRL1, 0x0000FF00u, 0x00000600u) ||
        !RegModify(Ops, MTK_CONNSYS_REG_MCU_TOP_MISC_ON, MTK_BT6631_MISC_ON_XO_CTRL0, 0x0000FFFFu, 0x00000708u) ||
        !RegModify(Ops, MTK_CONNSYS_REG_MCU_TOP_MISC_ON, MTK_BT6631_MISC_ON_XO_CTRL1, 0x00000001u, 0u)) {
      return MTK_CONNSYS_ERR_IO;
    }
  }

  /* Verified in consys_bus_timeout_config_mt6789_gen (0x11770): 0x18002440 = 0x90000002 */
  if (!RegW(Ops, MTK_CONNSYS_REG_CONSYS_MCU, MTK_BT6631_CONSYS_BUS_TIMEOUT, MTK_BT6631_CONSYS_BUS_TIMEOUT_VAL) ||
      !RegModify(Ops, MTK_CONNSYS_REG_CONSYS_MEM_PDN, MTK_BT6631_CONSYS_MCU_MEM_PDN,
                 MTK_BT6631_CONSYS_MEM_PDN_MASK, MTK_BT6631_CONSYS_MEM_PDN_VAL) ||
      !RegModify(Ops, MTK_CONNSYS_REG_MCU_TOP_MISC_ON, MTK_BT6631_MISC_ON_EMI_HW_MODE, 0u, 1u)) {
    return MTK_CONNSYS_ERR_IO;
  }

  /* 8. EMI remap & entry points */
  if (EmiPhysAddr != 0) {
    uint32_t remap0 = (uint32_t)((EmiPhysAddr >> 16) & MTK_BT6631_INFRA_EMI_REMAP_MASK);
    uint32_t mcifCur = 0u;
    if (!RegModify(Ops, MTK_CONNSYS_REG_INFRACFG_AO, MTK_BT6631_INFRA_CONSYS_EMI_REMAP0,
                   MTK_BT6631_INFRA_EMI_REMAP_MASK, remap0) ||
        !RegModify(Ops, MTK_CONNSYS_REG_INFRACFG_AO, MTK_BT6631_INFRA_CONSYS_EMI_REMAP1,
                   MTK_BT6631_INFRA_EMI_REMAP_MASK, MTK_BT6631_INFRA_EMI_REMAP1_VAL) ||
        !RegW(Ops, MTK_CONNSYS_REG_CONSYS_MCU, MTK_BT6631_CONSYS_BT_EMI_ENTRY, MTK_BT6631_CONSYS_BT_ENTRY_VAL) ||
        !RegW(Ops, MTK_CONNSYS_REG_CONSYS_MCU, MTK_BT6631_CONSYS_WF_EMI_ENTRY, MTK_BT6631_CONSYS_WF_ENTRY_VAL)) {
      return MTK_CONNSYS_ERR_IO;
    }
    /* Stock wmt_drv.ko:consys_emi_set_remapping_reg (0x5c64..0x5ca4):
     * Initialize MCIF remap (INFRACFG_AO+0x39C) to SMEM 22 (0x8D600000 >> 16) if still 0,
     * preserving any value already programmed by the Gen97 modem driver. */
    if (RegR(Ops, MTK_CONNSYS_REG_INFRACFG_AO, MTK_BT6631_INFRA_CONSYS_MCIF_REMAP, &mcifCur) &&
        (mcifCur & MTK_BT6631_INFRA_EMI_REMAP_MASK) == 0u) {
      (void)RegModify(Ops, MTK_CONNSYS_REG_INFRACFG_AO, MTK_BT6631_INFRA_CONSYS_MCIF_REMAP,
                      MTK_BT6631_INFRA_EMI_REMAP_MASK, MTK_BT6631_INFRA_MCIF_REMAP_DEFAULT);
    }
  }

  return MTK_CONNSYS_OK;
}

MTK_CONNSYS_STATUS
MtkConnSysPollChipId(
  const MTK_CONNSYS_IO_OPS *Ops,
  uint32_t                  MaxPolls,
  MTK_CONNSYS_PROBE_INFO   *Info
  )
{
  uint32_t i;
  uint32_t chipId = 0;
  uint32_t cfgId = 0;
  uint32_t hwVer = 0;
  uint32_t fwVer = 0;

  if (!Ops || MaxPolls == 0) {
    return MTK_CONNSYS_ERR_INVALID_ARG;
  }

  for (i = 0; i < MaxPolls; ++i) {
    if (!RegR(Ops, MTK_CONNSYS_REG_CONSYS_CHIPID, MTK_BT6631_CONSYS_CHIP_ID_REG, &chipId) ||
        !RegR(Ops, MTK_CONNSYS_REG_CONSYS_CHIPID, MTK_BT6631_CONSYS_CFG_ID_REG, &cfgId) ||
        !RegR(Ops, MTK_CONNSYS_REG_CONSYS_MCU, MTK_BT6631_CONSYS_HWVER, &hwVer) ||
        !RegR(Ops, MTK_CONNSYS_REG_CONSYS_MCU, MTK_BT6631_CONSYS_FWVER, &fwVer)) {
      return MTK_CONNSYS_ERR_IO;
    }
    if (chipId == MTK_BT6631_CONSYS_EXPECT_CHIPID && (cfgId & 0xFu) == MTK_BT6631_CONSYS_EXPECT_CFGID) {
      if (Info) {
        Info->ChipId = chipId;
        Info->ConfigId = cfgId & 0xFu;
        Info->HwVer = hwVer;
        Info->FwVer = fwVer;
        Info->PwrStatusOn = true;
        Info->BtifClockUngated = true;
      }
      return MTK_CONNSYS_OK;
    }
    DelayUs(Ops, 1000u);
  }

  if (Info) {
    Info->ChipId = chipId;
    Info->ConfigId = cfgId & 0xFu;
    Info->HwVer = hwVer;
    Info->FwVer = fwVer;
  }
  return MTK_CONNSYS_ERR_CHIPID_MISMATCH;
}

MTK_CONNSYS_STATUS
MtkConnSysReleaseResetAndPollChipId(
  const MTK_CONNSYS_IO_OPS *Ops,
  uint32_t                  MaxPolls,
  MTK_CONNSYS_PROBE_INFO   *Info
  )
{
  uint32_t val = 0;

  if (!Ops || MaxPolls == 0) {
    return MTK_CONNSYS_ERR_INVALID_ARG;
  }

  /* Deassert TOPRGU bit 12 + set misc_off bit 7 */
  if (!RegR(Ops, MTK_CONNSYS_REG_TOPRGU, MTK_BT6631_TOPRGU_SWSYSRST, &val)) {
    return MTK_CONNSYS_ERR_IO;
  }
  val = (val & ~MTK_BT6631_TOPRGU_CONNSYS_RST) | MTK_BT6631_TOPRGU_KEY;
  if (!RegW(Ops, MTK_CONNSYS_REG_TOPRGU, MTK_BT6631_TOPRGU_SWSYSRST, val) ||
      !RegModify(Ops, MTK_CONNSYS_REG_MCU_TOP_MISC_OFF, MTK_BT6631_MISC_OFF_RST_CTRL, 0u, MTK_BT6631_MISC_OFF_RST_BIT)) {
    return MTK_CONNSYS_ERR_IO;
  }

  DelayUs(Ops, 1000u);
  return MtkConnSysPollChipId(Ops, MaxPolls, Info);
}

MTK_CONNSYS_STATUS
MtkConnSysPollGotoIdle(
  const MTK_CONNSYS_IO_OPS *Ops,
  uint32_t                  MaxPolls,
  uint32_t                 *OutIdleReg,
  uint32_t                 *OutCpupcr
  )
{
  uint32_t i;
  uint32_t idle = 0;
  uint32_t pc = 0;

  if (!Ops || MaxPolls == 0) {
    return MTK_CONNSYS_ERR_INVALID_ARG;
  }

  for (i = 0; i < MaxPolls; ++i) {
    if (!RegR(Ops, MTK_CONNSYS_REG_CONSYS_MCU, MTK_BT6631_CONSYS_IDLE_STATUS, &idle)) {
      return MTK_CONNSYS_ERR_IO;
    }
    if (idle == MTK_BT6631_CONSYS_IDLE_MAGIC) {
      (void)RegR(Ops, MTK_CONNSYS_REG_MCU_TOP_MISC_OFF, MTK_BT6631_MISC_OFF_CPUPCR, &pc);
      if (OutIdleReg) *OutIdleReg = idle;
      if (OutCpupcr)  *OutCpupcr  = pc;
      return MTK_CONNSYS_OK;
    }
    DelayUs(Ops, 5000u);
  }

  (void)RegR(Ops, MTK_CONNSYS_REG_MCU_TOP_MISC_OFF, MTK_BT6631_MISC_OFF_CPUPCR, &pc);
  if (OutIdleReg) *OutIdleReg = idle;
  if (OutCpupcr)  *OutCpupcr  = pc;
  return MTK_CONNSYS_ERR_TIMEOUT;
}

static MTK_CONNSYS_STATUS
ProbeAdieCmd(const MTK_CONNSYS_IO_OPS *Ops, uint32_t Cmd, uint32_t *OutRaw)
{
  MTK_CONNSYS_STATUS st;
  uint32_t rdata = 0;

  if (OutRaw) {
    *OutRaw = 0;
  }

  /* Wait until RF SPI controller is not busy (bit 0 == 0) */
  st = PollBits(Ops, MTK_CONNSYS_REG_CONSYS_RF_SPI, MTK_BT6631_RFSPI_STATUS,
                MTK_BT6631_RFSPI_BUSY_BIT, 0u, 100u, 20u);
  if (st != MTK_CONNSYS_OK) {
    return st;
  }

  if (!RegW(Ops, MTK_CONNSYS_REG_CONSYS_RF_SPI, MTK_BT6631_RFSPI_CMD, Cmd) ||
      !RegW(Ops, MTK_CONNSYS_REG_CONSYS_RF_SPI, MTK_BT6631_RFSPI_WDATA, 0u)) {
    return MTK_CONNSYS_ERR_IO;
  }

  /*
   * Verified in consys_adie_chipid_checking_flow (0x8d74..0x8e3c):
   * poll SPI_STA bit 5 until ZERO (tbz w8, #0x5 -> read 0x180C6058).
   */
  st = PollBits(Ops, MTK_CONNSYS_REG_CONSYS_RF_SPI, MTK_BT6631_RFSPI_STATUS,
                MTK_BT6631_RFSPI_TOP_BUSY_BIT, 0u, 100u, 20u);
  if (st != MTK_CONNSYS_OK) {
    return st;
  }

  if (!RegR(Ops, MTK_CONNSYS_REG_CONSYS_RF_SPI, MTK_BT6631_RFSPI_RDATA, &rdata)) {
    return MTK_CONNSYS_ERR_IO;
  }

  if (OutRaw) {
    *OutRaw = rdata;
  }
  return MTK_CONNSYS_OK;
}

MTK_CONNSYS_STATUS
MtkConnSysSelectAdie(
  const MTK_CONNSYS_IO_OPS *Ops,
  uint16_t                  AdieChipId
  )
{
  if (!Ops) {
    return MTK_CONNSYS_ERR_INVALID_ARG;
  }
  /*
   * Verified in consys_identify_adie (0x7760..0x777c):
   * 0x180C1130 bit 8 = 0 for MT6635 (0x6635), bit 8 = 1 for MT6631 (0x6631).
   */
  if (AdieChipId == MTK_BT6631_ADIE_MT6635) {
    return RegModify(Ops, MTK_CONNSYS_REG_MCU_TOP_MISC_ON, MTK_BT6631_MISC_ON_ADIE_SEL, (1u << 8), 0u)
               ? MTK_CONNSYS_OK
               : MTK_CONNSYS_ERR_IO;
  }
  return RegModify(Ops, MTK_CONNSYS_REG_MCU_TOP_MISC_ON, MTK_BT6631_MISC_ON_ADIE_SEL, 0u, (1u << 8))
             ? MTK_CONNSYS_OK
             : MTK_CONNSYS_ERR_IO;
}

MTK_CONNSYS_STATUS
MtkConnSysDetectAdieRaw(
  const MTK_CONNSYS_IO_OPS *Ops,
  uint16_t                 *AdieChipId,
  uint32_t                 *Raw6631,
  uint32_t                 *Raw6635
  )
{
  uint32_t raw6631 = 0;
  uint32_t raw6635 = 0;
  uint16_t id6631 = 0;
  uint16_t id6635 = 0;
  MTK_CONNSYS_STATUS st1;
  MTK_CONNSYS_STATUS st2;

  if (!Ops || !AdieChipId) {
    return MTK_CONNSYS_ERR_INVALID_ARG;
  }
  *AdieChipId = 0;
  if (Raw6631) {
    *Raw6631 = 0;
  }
  if (Raw6635) {
    *Raw6635 = 0;
  }

  /* Enable A-die SPI bridge (0x180C1500 |= 1) */
  if (!RegModify(Ops, MTK_CONNSYS_REG_MCU_TOP_MISC_ON, MTK_BT6631_MISC_ON_RF_SPI_EN, 0u, 1u)) {
    return MTK_CONNSYS_ERR_IO;
  }

  /* Try MT6631 (0xB024) */
  st1 = ProbeAdieCmd(Ops, MTK_BT6631_RFSPI_CMD_READ_6631, &raw6631);
  if (Raw6631) {
    *Raw6631 = raw6631;
  }
  if (st1 == MTK_CONNSYS_OK) {
    id6631 = (uint16_t)(raw6631 >> 16);
  }

  /* Try MT6635 (0xB02C) */
  st2 = ProbeAdieCmd(Ops, MTK_BT6631_RFSPI_CMD_READ_6635, &raw6635);
  if (Raw6635) {
    *Raw6635 = raw6635;
  }
  if (st2 == MTK_CONNSYS_OK) {
    id6635 = (uint16_t)(raw6635 >> 16);
  }

  /* Clear A-die SPI bridge enable (0x180C1500 &= ~1) per stock flow (0x8e50) */
  (void)RegModify(Ops, MTK_CONNSYS_REG_MCU_TOP_MISC_ON, MTK_BT6631_MISC_ON_RF_SPI_EN, 1u, 0u);

  if (id6631 == MTK_BT6631_ADIE_MT6631) {
    *AdieChipId = MTK_BT6631_ADIE_MT6631;
    (void)MtkConnSysSelectAdie(Ops, MTK_BT6631_ADIE_MT6631);
    return MTK_CONNSYS_OK;
  }
  if (id6635 == MTK_BT6631_ADIE_MT6635) {
    *AdieChipId = MTK_BT6631_ADIE_MT6635;
    (void)MtkConnSysSelectAdie(Ops, MTK_BT6631_ADIE_MT6635);
    return MTK_CONNSYS_OK;
  }

  return MTK_CONNSYS_ERR_ADIE_NOT_FOUND;
}

MTK_CONNSYS_STATUS
MtkConnSysDetectAdie(
  const MTK_CONNSYS_IO_OPS *Ops,
  uint16_t                 *AdieChipId
  )
{
  return MtkConnSysDetectAdieRaw(Ops, AdieChipId, NULL, NULL);
}

MTK_CONNSYS_STATUS
MtkConnSysPowerOffCore(
  const MTK_CONNSYS_IO_OPS *Ops
  )
{
  uint32_t val = 0;
  MTK_CONNSYS_STATUS st;

  if (!Ops) {
    return MTK_CONNSYS_ERR_INVALID_ARG;
  }

  /* 1. Clear misc_off bit 7 & assert TOPRGU ConnSys reset */
  (void)RegModify(Ops, MTK_CONNSYS_REG_MCU_TOP_MISC_OFF, MTK_BT6631_MISC_OFF_RST_CTRL, MTK_BT6631_MISC_OFF_RST_BIT, 0u);
  if (RegR(Ops, MTK_CONNSYS_REG_TOPRGU, MTK_BT6631_TOPRGU_SWSYSRST, &val)) {
    (void)RegW(Ops, MTK_CONNSYS_REG_TOPRGU, MTK_BT6631_TOPRGU_SWSYSRST,
               val | MTK_BT6631_TOPRGU_CONNSYS_RST | MTK_BT6631_TOPRGU_KEY);
  }

  /* 2. Set INFRACFG_AO bus protections */
  if (!RegW(Ops, MTK_CONNSYS_REG_INFRACFG_AO, MTK_BT6631_INFRA_TOPAXI_PROT1_SET, MTK_BT6631_INFRA_CONN_PROT1_MASK)) {
    return MTK_CONNSYS_ERR_IO;
  }
  st = PollBits(Ops, MTK_CONNSYS_REG_INFRACFG_AO, MTK_BT6631_INFRA_TOPAXI_PROT1_STA1,
                MTK_BT6631_INFRA_CONN_PROT1_MASK, MTK_BT6631_INFRA_CONN_PROT1_MASK, 200u, 50u);
  if (st != MTK_CONNSYS_OK) {
    return st;
  }

  if (!RegW(Ops, MTK_CONNSYS_REG_INFRACFG_AO, MTK_BT6631_INFRA_TOPAXI_PROT0_SET, MTK_BT6631_INFRA_CONN_PROT0_MASK)) {
    return MTK_CONNSYS_ERR_IO;
  }
  st = PollBits(Ops, MTK_CONNSYS_REG_INFRACFG_AO, MTK_BT6631_INFRA_TOPAXI_PROT0_STA1,
                MTK_BT6631_INFRA_CONN_PROT0_MASK, MTK_BT6631_INFRA_CONN_PROT0_MASK, 200u, 50u);
  if (st != MTK_CONNSYS_OK) {
    return st;
  }

  /* 3. Power off SCPSYS CONN domain */
  if (!RegModify(Ops, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_CONN_PWR_CON, 0u, MTK_CONNSYS_SPM_PWR_ISO) ||
      !RegModify(Ops, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_CONN_PWR_CON, 0u, MTK_CONNSYS_SPM_PWR_CLK_DIS) ||
      !RegModify(Ops, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_CONN_PWR_CON, MTK_CONNSYS_SPM_PWR_RST_B, 0u) ||
      !RegModify(Ops, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_CONN_PWR_CON, MTK_CONNSYS_SPM_PWR_ON | MTK_CONNSYS_SPM_PWR_ON_2ND, 0u)) {
    return MTK_CONNSYS_ERR_IO;
  }

  st = PollBits(Ops, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_PWR_STATUS,
                MTK_CONNSYS_SPM_CONN_STATUS_BIT, 0u, 200u, 50u);
  if (st != MTK_CONNSYS_OK) {
    return st;
  }

  (void)MtkConnSysSetIfPinmux(Ops, false);
  return MTK_CONNSYS_OK;
}

MTK_CONNSYS_STATUS
MtkConnSysReadStatusSnapshot(
  const MTK_CONNSYS_IO_OPS *Ops,
  MTK_CONNSYS_PROBE_INFO   *Info
  )
{
  uint32_t pwrSta = 0;
  uint32_t cg0Sta = 0;

  if (!Ops || !Info) {
    return MTK_CONNSYS_ERR_INVALID_ARG;
  }

  Info->ChipId = 0;
  Info->ConfigId = 0;
  Info->HwVer = 0;
  Info->FwVer = 0;
  Info->AdieChipId = 0;
  Info->PwrStatusOn = false;
  Info->BtifClockUngated = false;

  if (!RegR(Ops, MTK_CONNSYS_REG_SPM, MTK_CONNSYS_SPM_PWR_STATUS, &pwrSta) ||
      !RegR(Ops, MTK_CONNSYS_REG_INFRACFG_AO, MTK_BT6631_INFRA_CG0_STA, &cg0Sta)) {
    return MTK_CONNSYS_ERR_IO;
  }

  Info->PwrStatusOn = ((pwrSta & MTK_CONNSYS_SPM_CONN_STATUS_BIT) != 0);
  Info->BtifClockUngated = ((cg0Sta & MTK_BT6631_INFRA_CG0_BTIF) == 0);

  if (Info->PwrStatusOn) {
    (void)RegR(Ops, MTK_CONNSYS_REG_CONSYS_CHIPID, MTK_BT6631_CONSYS_CHIP_ID_REG, &Info->ChipId);
    (void)RegR(Ops, MTK_CONNSYS_REG_CONSYS_CHIPID, MTK_BT6631_CONSYS_CFG_ID_REG, &Info->ConfigId);
    Info->ConfigId &= 0xFu;
    (void)RegR(Ops, MTK_CONNSYS_REG_CONSYS_MCU, MTK_BT6631_CONSYS_HWVER, &Info->HwVer);
    (void)RegR(Ops, MTK_CONNSYS_REG_CONSYS_MCU, MTK_BT6631_CONSYS_FWVER, &Info->FwVer);
  }
  return MTK_CONNSYS_OK;
}
