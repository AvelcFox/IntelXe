#pragma once

#include <stdint.h>

// Intel Tiger Lake (Gen12 / Xe-LP) MMIO register offsets.
// Register writes remain gated by IntelXeMMIO's explicit hardware-write allowlist.

namespace IntelXe::Regs {

// --- Pipe / Transcoder A (eDP on laptop, Gen12 Tiger Lake) ---
constexpr uint32_t kTransHTotalA            = 0x60000; // TRANS_HTOTAL_A
constexpr uint32_t kTransHBlankA            = 0x60004; // TRANS_HBLANK_A
constexpr uint32_t kTransHSyncA             = 0x60008; // TRANS_HSYNC_A
constexpr uint32_t kTransVTotalA            = 0x6000C; // TRANS_VTOTAL_A
constexpr uint32_t kTransVBlankA            = 0x60010; // TRANS_VBLANK_A
constexpr uint32_t kTransVSyncA             = 0x60014; // TRANS_VSYNC_A
constexpr uint32_t kPipeSrcSzA              = 0x6001C; // PIPE_SRCSZ_A: ((w-1)<<16)|(h-1)
constexpr uint32_t kPipeDslA                = 0x70000; // PIPE_DSL(PIPE_A): current scanline
constexpr uint32_t kPipeFrmCountA           = 0x70040; // PIPE_FRMCOUNT_G4X(PIPE_A)

// --- Gen12 Pipe Scaler 1 (Pipe A) ---
constexpr uint32_t kPsCtl1A                 = 0x68180; // SKL_PS_CTRL(PIPE_A, 0)
constexpr uint32_t kPsWinPos1A              = 0x68170; // SKL_PS_WIN_POS(PIPE_A, 0)
constexpr uint32_t kPsWinSz1A               = 0x68174; // SKL_PS_WIN_SZ(PIPE_A, 0)
constexpr uint32_t kPsCtlScalerEn           = (1U << 31);
constexpr uint32_t kPsCtlBindingPipe        = 0U;      // Bits [27:25] = 0 (Pipe A)
constexpr uint32_t kPsCtlFilterMedium       = 0U;      // Bits [24:23] = 0 (Medium multi-tap)

constexpr uint32_t kTransConfA              = 0x70008; // TRANS_CONF_A: bit 31 Enable, bit 30 State
constexpr uint32_t kTransConfEnable         = (1U << 31);
constexpr uint32_t kTransConfState          = (1U << 30);

constexpr uint32_t kTransDdiFuncCtlA        = 0x60400; // TRANS_DDI_FUNC_CTL_A
constexpr uint32_t kTransDdiFuncEnable      = (1U << 31);
constexpr uint32_t kTransDdiModeMask        = (0x7U << 24);
constexpr uint32_t kTransDdiModeShift       = 24U;
constexpr uint32_t kTransDdiModeDpSst       = (0x2U << 24);
constexpr uint32_t kTransDdiBpcMask         = (0x7U << 20);
constexpr uint32_t kTransDdiBpcShift        = 20U;

// --- Primary Plane A (Pipe A) ---
constexpr uint32_t kPlaneCtlA               = 0x70180; // PLANE_CTL_A
constexpr uint32_t kPlaneCtlEnable          = (1U << 31);
constexpr uint32_t kPlaneCtlFormatMask      = (0xFU << 24); // Bits [27:24] per i915_reg.h
constexpr uint32_t kPlaneCtlFormatShift     = 24U;
constexpr uint32_t kPlaneCtlFormatXrgb8888  = (0x4U << 24); // SKL/ICL/TGL XRGB_8888
constexpr uint32_t kPlaneCtlFormatXrgb2101010 = (0x2U << 24); // SKL/ICL/TGL XRGB_2101010
constexpr uint32_t kPlaneCtlOrderRgbx       = (1U << 20);
constexpr uint32_t kPlaneCtlGammaDisable    = (1U << 13);
constexpr uint32_t kPlaneCtlTiledMask       = (0x7U << 10); // Bits [12:10] (0 = Linear)
constexpr uint32_t kPlaneCtlTiledShift      = 10U;

// --- Display PLL (Tiger Lake Combo PHY DPLL0) ---
constexpr uint32_t kIclDpll0Enable          = 0x46010; // ICL_DPLL_ENABLE(0)
constexpr uint32_t kDpllEnableBit           = (1U << 31);
constexpr uint32_t kDpllLockBit             = (1U << 30);
constexpr uint32_t kTglDpll0Cfgcr0          = 0x164284; // TGL_DPLL0_CFGCR0

constexpr uint32_t kPlaneStrideA            = 0x70188; // PLANE_STRIDE_A: bits [10:0] (chunks)
constexpr uint32_t kPlaneStrideMask         = 0x7FFU;

constexpr uint32_t kPlaneSizeA              = 0x70190; // PLANE_SIZE_A: (height-1)<<16 | (width-1)
constexpr uint32_t kPlaneSurfA              = 0x7019C; // PLANE_SURF_A: GGTT base bits [31:12]
constexpr uint32_t kPlaneSurfLiveA          = 0x701AC; // PLANE_SURFLIVE_A: live scanning GGTT base
constexpr uint32_t kPlaneSurfAddrMask       = 0xFFFFF000U;

// --- DDI-A & DP AUX (eDP) ---
constexpr uint32_t kDdiBufCtlA              = 0x64000; // DDI_BUF_CTL_A: bit 31 = Enable
constexpr uint32_t kDdiBufCtlEnable         = (1U << 31);

constexpr uint32_t kDdiAuxCtlA              = 0x64010; // DDI_AUX_CTL_A (DP_AUX_CH_CTL)
constexpr uint32_t kDpAuxCtlSendBusy        = (1U << 31);
constexpr uint32_t kDpAuxCtlDone            = (1U << 30);
constexpr uint32_t kDpAuxCtlInterrupt       = (1U << 29);
constexpr uint32_t kDpAuxCtlTimeoutError    = (1U << 28);
constexpr uint32_t kDpAuxCtlTimeoutMask     = (0x3U << 26); // 0=400us, 1=600us, 2=800us, 3=4000us (Max)
constexpr uint32_t kDpAuxCtlTimeoutMax      = (0x3U << 26);
constexpr uint32_t kDpAuxCtlReceiveError    = (1U << 25);
constexpr uint32_t kDpAuxCtlMsgSizeMask     = (0x1FU << 20);
constexpr uint32_t kDpAuxCtlMsgSizeShift    = 20U;
constexpr uint32_t kDpAuxCtlFwSyncPulseMask = (0x1FU << 5);  // FW_SYNC_PULSE_SKL(x) = (x-1)<<5 (24 -> 23)
constexpr uint32_t kDpAuxCtlSyncPulseMask   = 0x1FU;         // SYNC_PULSE_SKL(x) = (x-1) (32 -> 31)

constexpr uint32_t kDdiAuxDataA0            = 0x64014; // DDI_AUX_DATA_A[0..4] (5 x 32-bit = 20 bytes)
constexpr uint32_t kDdiAuxDataA4            = 0x64024;

// --- Display Power Wells (Tiger Lake / ICL layout, i915_reg.h) ---
constexpr uint32_t kPwrWellCtlBios          = 0x45400; // PWR_WELL_CTL_BIOS
constexpr uint32_t kPwrWellCtlDriver        = 0x45404; // PWR_WELL_CTL_DRIVER
constexpr uint32_t kIclPwrWellCtlAux1       = 0x45440; // ICL_PWR_WELL_CTL_AUX1 (BIOS)
constexpr uint32_t kIclPwrWellCtlAux2       = 0x45444; // ICL_PWR_WELL_CTL_AUX2 (Driver)
constexpr uint32_t kIclPwrWellCtlDdi1       = 0x45450; // ICL_PWR_WELL_CTL_DDI1 (BIOS)
constexpr uint32_t kIclPwrWellCtlDdi2       = 0x45454; // ICL_PWR_WELL_CTL_DDI2 (Driver)
// Index 0 = AUX_A / DDI_A: bit 1 = Request, bit 0 = State
constexpr uint32_t kPwrWellIdx0Req          = (1U << 1);
constexpr uint32_t kPwrWellIdx0State        = (1U << 0);

// --- Panel Power Sequencer (PCH PPS 0 on Tiger Lake, intel_pps_regs.h) ---
constexpr uint32_t kPchPpStatus             = 0xC7200; // PP_STATUS
constexpr uint32_t kPpOn                    = (1U << 31);
constexpr uint32_t kPpReady                 = (1U << 30);
constexpr uint32_t kPpSequenceMask          = (0x3U << 28); // [29:28] PP_SEQUENCE
constexpr uint32_t kPpSequenceShift         = 28U;
constexpr uint32_t kPpCycleDelayActive      = (1U << 27);
constexpr uint32_t kPpSequenceStateMask     = 0x0FU;        // [3:0] PP_SEQUENCE_STATE

constexpr uint32_t kPchPpControl            = 0xC7204; // PP_CONTROL
constexpr uint32_t kPpControlUnlockKey      = 0xABCD0000U;
constexpr uint32_t kEdpForceVdd             = (1U << 3);
constexpr uint32_t kPpPanelPowerOn          = (1U << 0);

// --- CDCLK, PSR (Transcoder A), DC State ---
constexpr uint32_t kCdclkCtl                = 0x46000; // CDCLK_CTL
constexpr uint32_t kCdclkCd2xDivMask        = (0x3U << 22); // [23:22] 0=/1, 1=/1.5, 2=/2, 3=/4
constexpr uint32_t kCdclkCd2xDivShift       = 22U;
constexpr uint32_t kCdclkMdclkSrcSel        = (1U << 19);   // MDCLK_SOURCE_SEL_CDCLK_PLL
constexpr uint32_t kCdclkFreqDecimalMask    = 0x7FFU;       // [10:0] decimal = freq*2 - 1
constexpr uint32_t kDcStateEn               = 0x45504; // DC_STATE_EN
constexpr uint32_t kDcStateEnUpToDc5        = (1U << 0);
constexpr uint32_t kDcStateEnUpToDc6        = (1U << 1);
constexpr uint32_t kEdpPsrCtlA              = 0x60800; // EDP_PSR_CTL(TRANSCODER_A)
constexpr uint32_t kEdpPsr2CtlA             = 0x60900; // EDP_PSR2_CTL(TRANSCODER_A)
constexpr uint32_t kEdpPsrEnable            = (1U << 31);

// --- Display & GT Interrupts (Gen11 / Gen12) ---
constexpr uint32_t kGen11GfxMstrIrq         = 0x190010; // GEN11_GFX_MSTR_IRQ
constexpr uint32_t kGen11GfxMstrIrqEnable   = (1U << 31);
constexpr uint32_t kGen11GtIntrDw0          = 0x190018; // GEN11_GT_INTR_DW0
constexpr uint32_t kGen11RenderCopyIntrEn   = 0x190030; // GEN11_RENDER_COPY_INTR_ENABLE
constexpr uint32_t kGen11DisplayIntCtl      = 0x44200;  // GEN11_DISPLAY_INT_CTL
constexpr uint32_t kGen11DisplayIntEnable   = (1U << 31);
constexpr uint32_t kGen8DePipeIsrA          = 0x44400;  // GEN8_DE_PIPE_ISR(PIPE_A)
constexpr uint32_t kGen8DePipeImrA          = 0x44404;  // GEN8_DE_PIPE_IMR(PIPE_A)
constexpr uint32_t kGen8DePipeIirA          = 0x44408;  // GEN8_DE_PIPE_IIR(PIPE_A)
constexpr uint32_t kGen8DePipeIerA          = 0x4440C;  // GEN8_DE_PIPE_IER(PIPE_A)
constexpr uint32_t kGen8PipeVblank          = (1U << 0);

// --- Hardware Cursor Pipe A (Gen9..Gen12) ---
constexpr uint32_t kCurCtlA                 = 0x70080;  // CURCNTR(PIPE_A)
constexpr uint32_t kCurBaseA                = 0x70084;  // CURBASE(PIPE_A): GGTT addr [31:12]
constexpr uint32_t kCurPosA                 = 0x70088;  // CURPOS(PIPE_A): [31]=Ysign, [27:16]=Y, [15]=Xsign, [11:0]=X
constexpr uint32_t kCurCtlModeDisable       = 0x00U;
constexpr uint32_t kCurCtlMode128x128Argb   = 0x22U;    // MCURSOR_MODE_128_ARGB_AX
constexpr uint32_t kCurCtlMode256x256Argb   = 0x23U;    // MCURSOR_MODE_256_ARGB_AX
constexpr uint32_t kCurCtlMode64x64Argb     = 0x27U;    // MCURSOR_MODE_64_ARGB_AX
constexpr uint32_t kCurCtlNormalGamma       = (1U << 26); // MCURSOR_GAMMA_ENABLE (optional)
constexpr uint32_t kCurPosSignBit           = (1U << 15);

// --- GGTT TLB Flush (Gen6..Gen12) ---
constexpr uint32_t kGfxFlshCntlGen6         = 0x101008; // GFX_FLSH_CNTL_GEN6
constexpr uint32_t kGfxFlshCntlEn           = (1U << 0);

// --- Gen12 per-engine PPGTT TLB invalidation ---
constexpr uint32_t kGen12GfxTlbInvCr       = 0x0CED8U; // RCS0 TLB invalidate control
constexpr uint32_t kGen12BltTlbInvCr       = 0x0CEE4U; // BCS0 TLB invalidate control
constexpr uint32_t kGen12EngineTlbInvBit   = (1U << 0); // Engine instance 0 request/status

// --- Backlight PWM (BXT/Gen9+ style used on Tiger Lake) ---
constexpr uint32_t kBxtBlcPwmCtl1       = 0xC8250; // BXT_BLC_PWM_CTL(0): bit 31 = Enable
constexpr uint32_t kBxtBlcPwmFreq1      = 0xC8254; // BXT_BLC_PWM_FREQ(0)
constexpr uint32_t kBxtBlcPwmDuty1      = 0xC8258; // BXT_BLC_PWM_DUTY(0)

// --- Gen12 Tiger Lake MOCS cache policy ---
constexpr uint32_t kGen12GlobalMocs0       = 0x04000U; // GEN12_GLOBAL_MOCS(0)
constexpr uint32_t kGen12GlobalMocs1       = 0x04004U; // GEN12_GLOBAL_MOCS(1)
constexpr uint32_t kGen12GlobalMocs2       = 0x04008U; // GEN12_GLOBAL_MOCS(2)
constexpr uint32_t kGen12GlobalMocs3       = 0x0400CU; // GEN12_GLOBAL_MOCS(3)
constexpr uint32_t kGen9LncfcMocs0         = 0x0B020U; // GEN9_LNCFCMOCS(0), entries 0 and 1
constexpr uint32_t kGen9LncfcMocs1         = 0x0B024U; // GEN9_LNCFCMOCS(1), entries 2 and 3
constexpr uint32_t kGen12MocsPteControl    = 0x00000000U; // LE_0_PAGETABLE | LE_TC_0_PAGETABLE
constexpr uint32_t kGen12MocsPteL3cc       = 0x00000010U; // L3_1_UC
constexpr uint32_t kGen12MocsPteL3ccPair   =
    kGen12MocsPteL3cc | (kGen12MocsPteL3cc << 16U); // MOCS indices 0 and 1
constexpr uint32_t kGen12MocsWbLlcControl  = 0x00000037U; // LE_3_WB | LE_TC_1_LLC | LE_LRUM(3)
constexpr uint32_t kGen12MocsWbL3cc        = 0x00000030U; // L3_3_WB
constexpr uint32_t kGen12MocsWbL3ccPair    =
    kGen12MocsWbL3cc | (kGen12MocsWbL3cc << 16U);   // MOCS indices 2 and 3
constexpr uint32_t kGen12L3Alloc           = 0x0B134U; // TGL L3ALLOC (URB=32, ALL=88)
constexpr uint32_t kGen12FfMode2           = 0x06604U; // TGL FF_MODE2 (Wa_16011163337)
constexpr uint32_t kGen12CsDebugMode2      = 0x020D8U; // TGL CS_DEBUG_MODE2
constexpr uint32_t kGen6Gdrst              = 0x0941CU; // GEN6_GDRST (GRDOM_RENDER=bit1, GRDOM_BLT=bit2)
constexpr uint32_t kRcs0RingInstdone       = 0x0206CU; // RING_INSTDONE(RCS0)
constexpr uint32_t kRcs0RingResetCtl       = 0x020D0U; // RING_RESET_CTL(RCS0)
constexpr uint32_t kBcs0RingResetCtl       = 0x220D0U; // RING_RESET_CTL(BCS0)

// --- Stage G: Tiger Lake (Gen12) GT Forcewake & Engine Discovery ---
constexpr uint32_t kForcewakeRenderGen9     = 0x0A278; // FORCEWAKE_RENDER_GEN9
constexpr uint32_t kForcewakeAckRenderGen9  = 0x00D84; // FORCEWAKE_ACK_RENDER_GEN9
constexpr uint32_t kForcewakeGtGen9         = 0x0A188; // FORCEWAKE_GT_GEN9 (Blitter/GT)
constexpr uint32_t kForcewakeAckGtGen9      = 0x130044; // FORCEWAKE_ACK_GT_GEN9
constexpr uint32_t kForcewakeKernelBit      = (1U << 0);
constexpr uint32_t kForcewakeKernelSet      = 0x00010001U; // Mask bit 16 + Set bit 0
constexpr uint32_t kForcewakeKernelClear    = 0x00010000U; // Mask bit 16 + Clear bit 0

constexpr uint32_t kGen12MirrorFuse3        = 0x009118; // GEN12_MIRROR_FUSE3 (DSS/EU config)
constexpr uint32_t kGen6GtCoreStatus        = 0x138060; // GEN6_GT_CORE_STATUS

// RCS0 (Render Command Streamer, base 0x02000)
constexpr uint32_t kRcs0RingTail            = 0x02030;
constexpr uint32_t kRcs0RingHead            = 0x02034;
constexpr uint32_t kRcs0RingStart           = 0x02038;
constexpr uint32_t kRcs0RingCtl             = 0x0203C;
constexpr uint32_t kRcs0RingActhd           = 0x02074;
constexpr uint32_t kRcs0RingHwsPga          = 0x02080;
constexpr uint32_t kRcs0RingMiMode          = 0x0209C;
constexpr uint32_t kRcs0ExeclistStatusLo    = 0x02234;
constexpr uint32_t kRcs0ExeclistStatusHi    = 0x02238;
constexpr uint32_t kRcs0RingModeGen7        = 0x0229C;
constexpr uint32_t kRcs0RingTimestamp       = 0x02358;
constexpr uint32_t kRcs0ExeclistSq0Lo       = 0x02510;
constexpr uint32_t kRcs0ExeclistSq0Hi       = 0x02514;
constexpr uint32_t kRcs0ExeclistCtrl        = 0x02550;

// BCS0 (Blitter Command Streamer, base 0x22000)
constexpr uint32_t kBcs0RingTail            = 0x22030;
constexpr uint32_t kBcs0RingHead            = 0x22034;
constexpr uint32_t kBcs0RingStart           = 0x22038;
constexpr uint32_t kBcs0RingCtl             = 0x2203C;
constexpr uint32_t kBcs0RingActhd           = 0x22074;
constexpr uint32_t kBcs0RingHwsPga          = 0x22080;
constexpr uint32_t kBcs0RingMiMode          = 0x2209C; // bit 9 = IDLE (Gen8+: bit 9 is IDLE)
constexpr uint32_t kBcs0RingModeGen7        = 0x2229C; // bit 3 = GFX_RUN_LIST_ENABLE
constexpr uint32_t kBcs0RingTimestamp       = 0x22358;
constexpr uint32_t kBcs0ExeclistSq0Lo       = 0x22510; // GEN11_BCS0_ELSQ0_LO
constexpr uint32_t kBcs0ExeclistSq0Hi       = 0x22514; // GEN11_BCS0_ELSQ0_HI
constexpr uint32_t kBcs0ExeclistCtrl        = 0x22550; // GEN11_BCS0_EL_CR
constexpr uint32_t kBcs0ExeclistStatusLo    = 0x22234; // GEN8_BCS0_EXECLIST_STATUS_LO
constexpr uint32_t kBcs0ExeclistStatusHi    = 0x22238; // GEN8_BCS0_EXECLIST_STATUS_HI
constexpr uint32_t kRingMiModeIdleBit       = (1U << 9);
constexpr uint32_t kRingModeRunListEnable   = (1U << 3);
constexpr uint32_t kRingModeRunListSet      = 0x00080008U; // Masked bit 3 = 1

} // namespace IntelXe::Regs
