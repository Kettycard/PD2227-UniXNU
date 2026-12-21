// SPDX-License-Identifier: BSD-2-Clause-Patent
// vivo X90 Pro+ (PD2227, SM8550) Synaptics TCM over GENI SPI6 board facts and pure helpers.
// Hardware facts verified from stock dtbo_03.dts, vb_dtb_01.dts, Linux v6.12 gcc-sm8550.c & pinctrl-sm8550.c.
#ifndef PD2227_TOUCH_BOARD_H
#define PD2227_TOUCH_BOARD_H
#include <stdint.h>
#include <stddef.h>

// QUPv3 wrapper 1 & Serial Engine 6 (vb_dtb_01.dts: qcom,qupv3_1_geni_se@ac0000 / spi@a98000)
#define PD2227_TB_QUP_WRAPPER_BASE 0x00ac0000ULL
#define PD2227_TB_SE_BASE          0x00a98000ULL
#define PD2227_TB_SE_SIZE          0x4000ULL
// GIC SPI 0x16b (363) -> INTID 32 + 363 = 395
#define PD2227_TB_SPI_INTID        (32u + 0x16bu)

// Apps SMMU (vb_dtb_01.dts: qcom,qupv3_1_geni_se@ac0000 has iommus = <&apps_smmu 0xa3 0>)
#define PD2227_TB_QUP_SMMU_SID     0xa3u
#define PD2227_TB_APPS_SMMU_BASE   0x15000000ULL
#define PD2227_TB_APPS_SMMU_SIZE   0xd0000ULL

// GCC (Linux v6.12 drivers/clk/qcom/gcc-sm8550.c):
//   gcc_qupv3_wrap1_s6_clk:     enable_reg=0x52008, enable_mask=BIT(28), halt_reg=0x18754
//   gcc_qupv3_wrap1_s6_clk_src: cmd_rcgr=0x18760 (DFS-managed, 5-bit hid, 16-bit mnd)
#define PD2227_TB_GCC_BASE         0x00100000ULL
#define PD2227_TB_GCC_VOTE_ENABLE  0x52008u
#define PD2227_TB_GCC_GPLL0_ENABLE 0x52018u
#define PD2227_TB_GCC_GPLL0_MODE   0x0u

#define PD2227_TB_VOTE_WRAP1_CORE_2X (1u << 18) // halt 0x23294
#define PD2227_TB_VOTE_WRAP1_CORE    (1u << 19) // halt 0x23284
#define PD2227_TB_VOTE_WRAP1_M_AHB   (1u << 20) // halt 0x2327c
#define PD2227_TB_VOTE_WRAP1_S_AHB   (1u << 21) // halt 0x23280
#define PD2227_TB_VOTE_WRAP1_S6      (1u << 28) // halt 0x18754
#define PD2227_TB_VOTE_ALL (PD2227_TB_VOTE_WRAP1_CORE_2X | PD2227_TB_VOTE_WRAP1_CORE | \
                            PD2227_TB_VOTE_WRAP1_M_AHB | PD2227_TB_VOTE_WRAP1_S_AHB | \
                            PD2227_TB_VOTE_WRAP1_S6)

#define PD2227_TB_HALT_CORE_2X     0x23294u
#define PD2227_TB_HALT_CORE        0x23284u
#define PD2227_TB_HALT_M_AHB       0x2327cu
#define PD2227_TB_HALT_S_AHB       0x23280u
#define PD2227_TB_HALT_S6          0x18754u
#define PD2227_TB_CBCR_CLK_OFF     (1u << 31)

#define PD2227_TB_S6_RCG           0x18760u
#define PD2227_TB_RCG_CMD          0x0u
#define PD2227_TB_RCG_CFG          0x4u
#define PD2227_TB_RCG_DFSR_CMD     0x14u
#define PD2227_TB_RCG_PERF_CFG(l)  (0x1cu + 4u * (l))
#define PD2227_TB_RCG_PERF_M(l)    (0x5cu + 4u * (l))
#define PD2227_TB_RCG_PERF_N(l)    (0x9cu + 4u * (l))
#define PD2227_TB_DFS_LEVELS       8u

// TLMM (pinctrl-sm8550.c + dtbo_03.dts fragment@38/39):
//   [48] PINGROUP(48, usb_phy, qup1_se6, ...) -> func 2! (NOT func 1!)
//   [49] PINGROUP(49, qup1_se6, ...)          -> func 1
//   [50] PINGROUP(50, qup1_se6, ...)          -> func 1
//   [51] PINGROUP(51, qup1_se6, ...)          -> func 1
#define PD2227_TB_TLMM_BASE        0x0f100000ULL
#define PD2227_TB_GPIO_STRIDE      0x1000u
#define PD2227_TB_GPIO_SPI_MISO    48u
#define PD2227_TB_GPIO_SPI_MOSI    49u
#define PD2227_TB_GPIO_SPI_CLK     50u
#define PD2227_TB_GPIO_SPI_CS      51u
#define PD2227_TB_GPIO_RST         24u // synaptics,reset-gpio = 0x18, active low
#define PD2227_TB_GPIO_IRQ         25u // synaptics,irq-gpio   = 0x19, active low (0x2008)

#define PD2227_TB_FUNC_MISO_SE6    2u
#define PD2227_TB_FUNC_MOSI_SE6    1u
#define PD2227_TB_FUNC_CLK_SE6     1u
#define PD2227_TB_FUNC_CS_SE6      1u
#define PD2227_TB_DRIVE_6MA        2u  // (6/2) - 1
#define PD2227_TB_DRIVE_8MA        3u  // (8/2) - 1

// Reset timing from dtbo_03.dts: reset-active-ms=0x14 (20ms), reset-delay-ms=0x1e (30ms)
#define PD2227_TB_RESET_ACTIVE_MS  20u
#define PD2227_TB_RESET_DELAY_MS   30u

// SPI parameters from dtbo_03.dts: spi-max-frequency = <0x989680> (10 MHz), Mode 0
#define PD2227_TB_SPI_MODE         0u
#define PD2227_TB_SPI_DEFAULT_HZ   10000000u
#define PD2227_TB_SPI_MAX_HZ       10000000u

// Touch panel coordinate geometry from dtbo_03.dts fragment@35 (tp_module1):
//   vts-dimention-x = 0x3840 (14400), vts-dimention-y = 0x7d00 (32000)
//   vts-display-x   = 0x5a0  (1440),  vts-display-y   = 0xc80  (3200)
#define PD2227_TB_SENSOR_MAX_X     14400u
#define PD2227_TB_SENSOR_MAX_Y     32000u

// Upstream ShengHidInput NativeHidInput.cpp expects native_touch_xs in 0..30480 and native_touch_ys in 0..20320.
#define PD2227_TB_HID_MAX_X        30480u
#define PD2227_TB_HID_MAX_Y        20320u

// Orientation bitmask for touch-rot=<mask> boot-arg:
//   bit 0: swap X and Y
//   bit 1: invert X (after optional swap)
//   bit 2: invert Y (after optional swap)
#define PD2227_TB_ROT_SWAP_XY      (1u << 0)
#define PD2227_TB_ROT_FLIP_X       (1u << 1)
#define PD2227_TB_ROT_FLIP_Y       (1u << 2)

static inline uint32_t pd2227_tb_pin_cfg(unsigned func, unsigned drive_code, unsigned pull, unsigned oe) {
    return (pull & 3u) | ((func & 15u) << 2) | ((drive_code & 7u) << 6) | ((oe & 1u) << 9);
}
static inline uint32_t pd2227_tb_tlmm_ctl(unsigned gpio) { return gpio * PD2227_TB_GPIO_STRIDE; }
static inline uint32_t pd2227_tb_tlmm_io(unsigned gpio)  { return gpio * PD2227_TB_GPIO_STRIDE + 4u; }

static inline uint64_t pd2227_tb_src_hz(unsigned sel) {
    return sel == 0 ? 19200000ULL : sel == 1 ? 600000000ULL : sel == 6 ? 300000000ULL : 0ULL;
}

static inline uint64_t pd2227_tb_calc_rate(uint64_t prate, uint32_t m, uint32_t n, unsigned mode, unsigned hid) {
    if (hid) { prate *= 2ULL; prate /= (uint64_t)(hid + 1u); }
    if (mode && n) { prate *= m; prate /= n; }
    return prate;
}

static inline uint64_t pd2227_tb_dfs_level_hz(uint32_t cfg, uint32_t mreg, uint32_t nreg) {
    unsigned src = (cfg >> 8) & 7u;
    unsigned mode = (cfg >> 12) & 3u;
    unsigned hid = cfg & 0x1fu;
    uint32_t m = 0, n = 0;
    if (mode) {
        m = mreg & 0xffffu;
        n = ((~nreg) & 0xffffu) + m;
    }
    return pd2227_tb_calc_rate(pd2227_tb_src_hz(src), m, n, mode, hid);
}

struct pd2227_tb_clock_choice {
    unsigned level;
    unsigned div;
    uint64_t sclk_hz;
    uint64_t actual_hz;
};

static inline int pd2227_tb_choose_clock(const uint64_t *level_hz, unsigned n, unsigned os,
                                         unsigned target_hz, struct pd2227_tb_clock_choice *out) {
    if (!level_hz || !n || !os || !target_hz || !out) return -1;
    int found = 0;
    struct pd2227_tb_clock_choice best = {0, 0, 0, 0};
    for (unsigned i = 0; i < n; ++i) {
        uint64_t sclk = level_hz[i];
        if (!sclk) continue;
        uint64_t denom = (uint64_t)os * (uint64_t)target_hz;
        uint64_t div = (sclk + denom - 1ULL) / denom;
        if (div < 1ULL) div = 1ULL;
        if (div > 0xfffULL) continue;
        uint64_t actual = sclk / ((uint64_t)os * div);
        if (!actual || actual > target_hz) continue;
        if (!found || actual > best.actual_hz || (actual == best.actual_hz && sclk < best.sclk_hz)) {
            best.level = i;
            best.div = (unsigned)div;
            best.sclk_hz = sclk;
            best.actual_hz = actual;
            found = 1;
        }
    }
    if (!found) return -1;
    *out = best;
    return 0;
}

static inline void pd2227_tb_scale_to_hid(uint32_t raw_x, uint32_t raw_y,
                                          uint32_t max_x, uint32_t max_y,
                                          unsigned rot_flags,
                                          int *hid_x, int *hid_y) {
    if (!max_x) max_x = PD2227_TB_SENSOR_MAX_X;
    if (!max_y) max_y = PD2227_TB_SENSOR_MAX_Y;
    if (raw_x > max_x) raw_x = max_x;
    if (raw_y > max_y) raw_y = max_y;

    uint32_t x = raw_x, y = raw_y;
    uint32_t mx = max_x, my = max_y;
    if (rot_flags & PD2227_TB_ROT_SWAP_XY) {
        uint32_t t = x; x = y; y = t;
        t = mx; mx = my; my = t;
    }
    if (rot_flags & PD2227_TB_ROT_FLIP_X) x = mx - x;
    if (rot_flags & PD2227_TB_ROT_FLIP_Y) y = my - y;

    uint64_t sx = ((uint64_t)x * (uint64_t)PD2227_TB_HID_MAX_X + (mx / 2u)) / mx;
    uint64_t sy = ((uint64_t)y * (uint64_t)PD2227_TB_HID_MAX_Y + (my / 2u)) / my;
    if (sx > PD2227_TB_HID_MAX_X) sx = PD2227_TB_HID_MAX_X;
    if (sy > PD2227_TB_HID_MAX_Y) sy = PD2227_TB_HID_MAX_Y;
    *hid_x = (int)sx;
    *hid_y = (int)sy;
}

#endif
