// SPDX-License-Identifier: BSD-2-Clause-Patent
// vivo X90 Pro+ (PD2227, SM8550) staged bring-up of Synaptics TCM over QUP1 SE6 SPI (0xa98000).
// Boot args:
//   touch=1 : read-only GCC / TLMM / DFS snapshot
//   touch=2 : vote QUP1+SE6 clocks, configure GPIO48..51 (SE6 SPI) + GPIO24 (RST) + GPIO25 (IRQ), read GENI engine ID
//   touch=3 : GENI SPI init + 10 MHz clock + hardware reset + Synaptics TCM CMD_IDENTIFY / GET_APP_INFO / GET_TOUCH_CONFIG
//   touch=4 : continuous IRQ-driven touch report polling + publish to ShengHidInput (native_touch_*)
//   touch-rot=<0..7> : optional orientation bitmask (bit0=swapXY, bit1=flipX, bit2=flipY)
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "AppsSmmuLock.h"

extern "C" {
#include "GeniSpi.h"
#include "Pd2227TouchBoard.h"
#include "SynaTcmProtocol.h"
#include "SmmuBypass.h"
extern volatile uint32_t native_legacy_panel_off __attribute__((weak_import));
}

extern "C" {
volatile uint32_t native_touch_stage_req, native_touch_stage_done, native_touch_step;
volatile uint32_t native_touch_frames, native_touch_valid, native_touch_contacts, native_touch_hid_reports;
volatile int native_touch_error;
volatile int native_touch_last_x = -1, native_touch_last_y = -1;

// Seqlock-protected finger snapshot consumed by ShengHidInput (NativeHidInput.cpp)
volatile uint32_t native_touch_seq;
volatile uint32_t native_touch_count;
volatile int native_touch_xs[SYNA_TCM_MAX_CONTACTS];
volatile int native_touch_ys[SYNA_TCM_MAX_CONTACTS];
volatile int native_touch_ids[SYNA_TCM_MAX_CONTACTS];
}

namespace {

static void (*gTouchSink)(void *);
static void *gTouchSinkContext;

struct Region {
    OSSharedPtr<IOMemoryMap> keep;
    uintptr_t va = 0;
};

bool mapRegion(uint64_t phys, uint64_t length, Region &region) {
    IODeviceMemory *memory = IODeviceMemory::withRange(phys, length);
    if (!memory) return false;
    region.keep = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
    memory->release();
    region.va = region.keep ? static_cast<uintptr_t>(region.keep->getVirtualAddress()) : 0;
    return region.va != 0;
}

uint32_t rd32(uintptr_t base, uint32_t reg) {
    return *reinterpret_cast<volatile uint32_t *>(base + reg);
}

void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

void cacheRange(void *p, size_t len, int op) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    size_t line = 4u << ((ctr >> 16) & 15u);
    uintptr_t a = reinterpret_cast<uintptr_t>(p) & ~(line - 1u);
    uintptr_t end = reinterpret_cast<uintptr_t>(p) + len;
    for (; a < end; a += line) {
        if (op == 0) __asm__ volatile("dc cvac, %0" :: "r"(a) : "memory");
        else if (op == 1) __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
        else __asm__ volatile("dc ivac, %0" :: "r"(a) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

void dmaClean(void *, void *p, size_t len) { cacheRange(p, len, 0); }
void dmaCleanInval(void *, void *p, size_t len) { cacheRange(p, len, 1); }
void dmaInval(void *, void *p, size_t len) { cacheRange(p, len, 2); }

uint32_t ioRd(void *ctx, uint32_t reg) { return rd32(reinterpret_cast<uintptr_t>(ctx), reg); }
void ioWr(void *ctx, uint32_t reg, uint32_t value) { wr32(reinterpret_cast<uintptr_t>(ctx), reg, value); }
void ioDelayUs(void *, unsigned us) { IODelay(us); }

uint32_t smmuRd(void *ctx, unsigned o) { return rd32(reinterpret_cast<uintptr_t>(ctx), o); }
void smmuWr(void *ctx, unsigned o, uint32_t v) { wr32(reinterpret_cast<uintptr_t>(ctx), o, v); }

constexpr size_t kDmaBytes = 8 * 1024;

struct Session {
    Region gccLow, gccS6, gccHalt, gccVote;
    Region tlmmRst, tlmmIrq, tlmmSpi;
    Region wrapper, se, smmu;
    IOBufferMemoryDescriptor *dmaMem = nullptr;
    uint64_t dmaPhys = 0;
    struct geni_spi spi = {};
    struct syna_tcm_identify id = {};
    struct syna_tcm_app_info app = {};
    struct syna_tcm_report_config reportCfg = {};
    unsigned rotFlags = 0;
    uint32_t maxX = PD2227_TB_SENSOR_MAX_X;
    uint32_t maxY = PD2227_TB_SENSOR_MAX_Y;
    unsigned maxObjects = 10;
    uint8_t scratch[SYNA_TCM_MAX_PAYLOAD + 16];
};

int tcmBusXfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len) {
    Session *s = reinterpret_cast<Session *>(ctx);
    return geni_spi_transfer(&s->spi, tx, rx, len, 0);
}

void publishContacts(const Session &s, unsigned count, const struct syna_tcm_contact *contacts) {
    if (&native_legacy_panel_off && __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE)) {
        count = 0;
    }
    if (count > SYNA_TCM_MAX_CONTACTS) count = SYNA_TCM_MAX_CONTACTS;

    native_touch_seq = native_touch_seq + 1;
    __asm__ volatile("dmb ish" ::: "memory");
    native_touch_count = count;
    for (unsigned i = 0; i < count; ++i) {
        int hx = 0, hy = 0;
        pd2227_tb_scale_to_hid(contacts[i].x, contacts[i].y, s.maxX, s.maxY, s.rotFlags, &hx, &hy);
        native_touch_xs[i] = hx;
        native_touch_ys[i] = hy;
        native_touch_ids[i] = contacts[i].id;
    }
    __asm__ volatile("dmb ish" ::: "memory");
    native_touch_seq = native_touch_seq + 1;

    native_touch_contacts = count;
    if (count > 0) {
        native_touch_last_x = native_touch_xs[0];
        native_touch_last_y = native_touch_ys[0];
    }
    if (void (*sink)(void *) = __atomic_load_n(&gTouchSink, __ATOMIC_ACQUIRE)) {
        sink(gTouchSinkContext);
    }
}

bool setupStage1And2(Session &s, unsigned stageReq) {
    native_touch_step = 1;
    if (!mapRegion(PD2227_TB_GCC_BASE + 0x0000, 0x1000, s.gccLow) ||
        !mapRegion(PD2227_TB_GCC_BASE + 0x18000, 0x1000, s.gccS6) ||
        !mapRegion(PD2227_TB_GCC_BASE + 0x23000, 0x1000, s.gccHalt) ||
        !mapRegion(PD2227_TB_GCC_BASE + 0x52000, 0x1000, s.gccVote) ||
        !mapRegion(PD2227_TB_TLMM_BASE + pd2227_tb_tlmm_ctl(PD2227_TB_GPIO_RST), 0x1000, s.tlmmRst) ||
        !mapRegion(PD2227_TB_TLMM_BASE + pd2227_tb_tlmm_ctl(PD2227_TB_GPIO_IRQ), 0x1000, s.tlmmIrq) ||
        !mapRegion(PD2227_TB_TLMM_BASE + pd2227_tb_tlmm_ctl(PD2227_TB_GPIO_SPI_MISO), 4u * PD2227_TB_GPIO_STRIDE, s.tlmmSpi)) {
        native_touch_error = -12;
        return false;
    }

    uint32_t vote = rd32(s.gccVote.va, PD2227_TB_GCC_VOTE_ENABLE & 0xfffu);
    uint32_t haltS6 = rd32(s.gccS6.va, PD2227_TB_HALT_S6 & 0xfffu);
    uint32_t dfsr = rd32(s.gccS6.va, (PD2227_TB_S6_RCG + PD2227_TB_RCG_DFSR_CMD) & 0xfffu);
    uint32_t irqIo = rd32(s.tlmmIrq.va, 4u);
    uint32_t rstCtl = rd32(s.tlmmRst.va, 0u);
    IOLog("Pd2227Touch: s1 vote=%08x haltS6=%08x dfsr=%08x rstCtl=%08x irqIo=%08x\n",
          vote, haltS6, dfsr, rstCtl, irqIo);
    native_touch_stage_done = 1;
    if (stageReq < 2) return false;

    native_touch_step = 2;
    // Vote GPLL0 first (feeds QUP1 SE6 DFS levels) and wait for PLL lock (bit 31)
    uint32_t gpllVote = rd32(s.gccVote.va, PD2227_TB_GCC_GPLL0_ENABLE & 0xfffu);
    wr32(s.gccVote.va, PD2227_TB_GCC_GPLL0_ENABLE & 0xfffu, gpllVote | 1u);
    for (unsigned i = 0; i < 10000 && !(rd32(s.gccLow.va, PD2227_TB_GCC_GPLL0_MODE) & (1u << 31)); ++i) {
        IODelay(10);
    }
    uint32_t gpllMode = rd32(s.gccLow.va, PD2227_TB_GCC_GPLL0_MODE);

    // Vote QUP1 wrapper + SE6 clocks
    wr32(s.gccVote.va, PD2227_TB_GCC_VOTE_ENABLE & 0xfffu, vote | PD2227_TB_VOTE_ALL);
    // Branches with hardware clock gating (HW_CTL, bit 1) keep CLK_OFF set while idle and wake on access.
    auto branchReady = [](uint32_t cbcr) {
        return ((cbcr & PD2227_TB_CBCR_CLK_OFF) == 0u) || ((cbcr & 2u) != 0u);
    };
    bool clocksOk = false;
    uint32_t hMAhb = 0, hSAhb = 0, hCore = 0, hCore2x = 0, hS6 = 0;
    for (unsigned i = 0; i < 2000 && !clocksOk; ++i) {
        hMAhb = rd32(s.gccHalt.va, PD2227_TB_HALT_M_AHB & 0xfffu);
        hSAhb = rd32(s.gccHalt.va, PD2227_TB_HALT_S_AHB & 0xfffu);
        hCore = rd32(s.gccHalt.va, PD2227_TB_HALT_CORE & 0xfffu);
        hCore2x = rd32(s.gccHalt.va, PD2227_TB_HALT_CORE_2X & 0xfffu);
        hS6 = rd32(s.gccS6.va, PD2227_TB_HALT_S6 & 0xfffu);
        clocksOk = branchReady(hMAhb) && branchReady(hSAhb) &&
                   ((hCore & PD2227_TB_CBCR_CLK_OFF) == 0u) &&
                   ((hCore2x & PD2227_TB_CBCR_CLK_OFF) == 0u) &&
                   ((hS6 & PD2227_TB_CBCR_CLK_OFF) == 0u);
        if (!clocksOk) IODelay(10);
    }
    if (!clocksOk) {
        IOLog("Pd2227Touch: clock unhalt timeout gpll=%08x v=%08x m=%08x s=%08x c=%08x c2=%08x s6=%08x\n",
              gpllMode, rd32(s.gccVote.va, PD2227_TB_GCC_VOTE_ENABLE & 0xfffu),
              hMAhb, hSAhb, hCore, hCore2x, hS6);
        native_touch_error = -110;
        return false;
    }

    // Configure TLMM pins for QUP1 SE6 SPI:
    //   GPIO48 MISO = func 2, 6mA
    //   GPIO49 MOSI = func 1, 8mA
    //   GPIO50 CLK  = func 1, 8mA
    //   GPIO51 CS   = func 1, 6mA
    wr32(s.tlmmSpi.va, 0u * PD2227_TB_GPIO_STRIDE, pd2227_tb_pin_cfg(PD2227_TB_FUNC_MISO_SE6, PD2227_TB_DRIVE_6MA, 0, 0));
    wr32(s.tlmmSpi.va, 1u * PD2227_TB_GPIO_STRIDE, pd2227_tb_pin_cfg(PD2227_TB_FUNC_MOSI_SE6, PD2227_TB_DRIVE_8MA, 0, 0));
    wr32(s.tlmmSpi.va, 2u * PD2227_TB_GPIO_STRIDE, pd2227_tb_pin_cfg(PD2227_TB_FUNC_CLK_SE6,  PD2227_TB_DRIVE_8MA, 0, 0));
    wr32(s.tlmmSpi.va, 3u * PD2227_TB_GPIO_STRIDE, pd2227_tb_pin_cfg(PD2227_TB_FUNC_CS_SE6,   PD2227_TB_DRIVE_6MA, 0, 0));
    // GPIO25 IRQ: GPIO input, pull-up (active low)
    wr32(s.tlmmIrq.va, 0u, pd2227_tb_pin_cfg(0u, PD2227_TB_DRIVE_6MA, 3u, 0u));

    if (!mapRegion(PD2227_TB_QUP_WRAPPER_BASE, 0x2000, s.wrapper) ||
        !mapRegion(PD2227_TB_SE_BASE, PD2227_TB_SE_SIZE, s.se)) {
        native_touch_error = -12;
        return false;
    }

    s.spi.se = {reinterpret_cast<void *>(s.se.va), ioRd, ioWr, ioDelayUs};
    s.spi.wrapper = {reinterpret_cast<void *>(s.wrapper.va), ioRd, ioWr, ioDelayUs};
    s.spi.poll_only = 1;
    s.spi.poll_limit = 200000;
    s.spi.allow_fifo_disabled = 1;

    int rc = geni_spi_read_info(&s.spi);
    IOLog("Pd2227Touch: s2 geni_spi_read_info rc=%d proto=%u fw=%08x fifo_dis=%d qup=%08x\n",
          rc, s.spi.info.protocol, s.spi.info.fw_revision, s.spi.info.fifo_disabled, s.spi.info.qup_hw_version);
    if (rc != 0) {
        native_touch_error = rc;
        return false;
    }
    native_touch_stage_done = 2;
    return stageReq >= 3;
}

bool setupStage3(Session &s) {
    native_touch_step = 3;
    // If SE FIFO interface is disabled by QUP FW, set up SE DMA via apps SMMU bypass (SID 0xa3)
    if (s.spi.info.fifo_disabled) {
        if (!mapRegion(PD2227_TB_APPS_SMMU_BASE, PD2227_TB_APPS_SMMU_SIZE, s.smmu)) {
            native_touch_error = -12;
            return false;
        }
        s.dmaMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task,
            static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous),
            2 * kDmaBytes, 0xfffffff000ULL);
        if (!s.dmaMem || s.dmaMem->prepare() != kIOReturnSuccess) {
            native_touch_error = -12;
            return false;
        }
        s.dmaPhys = s.dmaMem->getPhysicalSegment(0, nullptr);
        uint8_t *virt = reinterpret_cast<uint8_t *>(s.dmaMem->getBytesNoCopy());
        {
            AppsSmmuLock lock;
            if (!lock.ready()) { native_touch_error = -16; return false; }
            struct smmu_io smmuIo = {reinterpret_cast<void *>(s.smmu.va), smmuRd, smmuWr};
            struct smmu_plan plan = smmu_plan_bypass(&smmuIo, PD2227_TB_QUP_SMMU_SID, s.dmaPhys, 2 * kDmaBytes);
            const char *err = smmu_configure_bypass(&smmuIo, &plan, PD2227_TB_QUP_SMMU_SID);
            if (err) {
                IOLog("Pd2227Touch: SMMU bypass failed: %s\n", err);
                native_touch_error = -5;
                return false;
            }
        }
        s.spi.use_dma = 1;
        s.spi.dma.ctx = nullptr;
        s.spi.dma.clean = dmaClean;
        s.spi.dma.clean_inval = dmaCleanInval;
        s.spi.dma.inval = dmaInval;
        s.spi.dma.tx_virt = virt;
        s.spi.dma.rx_virt = virt + kDmaBytes;
        s.spi.dma.tx_phys = s.dmaPhys;
        s.spi.dma.rx_phys = s.dmaPhys + kDmaBytes;
        s.spi.dma.size = kDmaBytes;
    }

    int rc = geni_spi_init(&s.spi);
    if (rc != 0) {
        IOLog("Pd2227Touch: geni_spi_init rc=%d\n", rc);
        native_touch_error = rc;
        return false;
    }
    rc = geni_spi_setup(&s.spi, PD2227_TB_SPI_MODE, 0u);
    if (rc != 0) {
        IOLog("Pd2227Touch: geni_spi_setup rc=%d\n", rc);
        native_touch_error = rc;
        return false;
    }

    // Read SE6 DFS levels and choose clock <= 10 MHz
    uint64_t levels[PD2227_TB_DFS_LEVELS];
    for (unsigned l = 0; l < PD2227_TB_DFS_LEVELS; ++l) {
        uint32_t cfg = rd32(s.gccS6.va, (PD2227_TB_S6_RCG + PD2227_TB_RCG_PERF_CFG(l)) & 0xfffu);
        uint32_t mreg = rd32(s.gccS6.va, (PD2227_TB_S6_RCG + PD2227_TB_RCG_PERF_M(l)) & 0xfffu);
        uint32_t nreg = rd32(s.gccS6.va, (PD2227_TB_S6_RCG + PD2227_TB_RCG_PERF_N(l)) & 0xfffu);
        levels[l] = pd2227_tb_dfs_level_hz(cfg, mreg, nreg);
    }
    struct pd2227_tb_clock_choice ch = {};
    if (pd2227_tb_choose_clock(levels, PD2227_TB_DFS_LEVELS, s.spi.oversampling ? s.spi.oversampling : 1u,
                               PD2227_TB_SPI_DEFAULT_HZ, &ch) == 0) {
        rc = geni_spi_set_clock(&s.spi, PD2227_TB_SPI_DEFAULT_HZ, static_cast<unsigned>(ch.sclk_hz), ch.level);
        IOLog("Pd2227Touch: SPI clock level=%u sclk=%u actual=%u rc=%d\n",
              ch.level, (unsigned)ch.sclk_hz, (unsigned)ch.actual_hz, rc);
    }

    // Hardware reset via GPIO24 (active low: 20ms low -> 30ms post-reset wait)
    wr32(s.tlmmRst.va, 0u, pd2227_tb_pin_cfg(0u, PD2227_TB_DRIVE_6MA, 0u, 1u));
    wr32(s.tlmmRst.va, 4u, 0u);
    IOSleep(PD2227_TB_RESET_ACTIVE_MS);
    wr32(s.tlmmRst.va, 4u, 2u); // bit 1 = GPIO_OUT HIGH
    IOSleep(PD2227_TB_RESET_DELAY_MS);

    struct syna_tcm_bus bus = {&s, tcmBusXfer, ioDelayUs};
    struct syna_tcm_message resp = {};

    // First try reading unsolicited REPORT_IDENTIFY after reset; fallback to CMD_IDENTIFY
    rc = syna_tcm_read_message(&bus, &resp, s.scratch, sizeof(s.scratch));
    if (rc != SYNA_TCM_OK || resp.code != SYNA_TCM_REPORT_IDENTIFY) {
        rc = syna_tcm_send_command(&bus, SYNA_TCM_CMD_IDENTIFY, nullptr, 0, &resp, s.scratch, sizeof(s.scratch), 25);
    }
    if (rc != SYNA_TCM_OK || syna_tcm_parse_identify(resp.payload, resp.length, &s.id) != SYNA_TCM_OK) {
        IOLog("Pd2227Touch: TCM IDENTIFY failed rc=%d code=%02x len=%u\n", rc, resp.code, resp.length);
        native_touch_error = rc ? rc : SYNA_TCM_ERR_PROTO;
        return false;
    }
    IOLog("Pd2227Touch: TCM IDENTIFY ver=%u mode=%02x part='%s' build=%u max_wr=%u\n",
          s.id.version, s.id.mode, s.id.part_number, s.id.build_id, s.id.max_write_size);

    // Query Application Info (max_x, max_y, max_objects)
    rc = syna_tcm_send_command(&bus, SYNA_TCM_CMD_GET_APP_INFO, nullptr, 0, &resp, s.scratch, sizeof(s.scratch), 25);
    if (rc == SYNA_TCM_OK && syna_tcm_parse_app_info(resp.payload, resp.length, &s.app) == SYNA_TCM_OK) {
        if (s.app.max_x) s.maxX = s.app.max_x;
        if (s.app.max_y) s.maxY = s.app.max_y;
        if (s.app.max_objects) s.maxObjects = s.app.max_objects;
        IOLog("Pd2227Touch: APP_INFO max=%ux%u objs=%u rows=%u cols=%u\n",
              s.maxX, s.maxY, s.maxObjects, s.app.num_of_image_rows, s.app.num_of_image_cols);
    }

    // Query dynamic Touch Report Config descriptor
    rc = syna_tcm_send_command(&bus, SYNA_TCM_CMD_GET_TOUCH_CONFIG, nullptr, 0, &resp, s.scratch, sizeof(s.scratch), 25);
    if (rc == SYNA_TCM_OK && resp.length > 0 && resp.length <= SYNA_TCM_MAX_REPORT_CONFIG) {
        memcpy(s.reportCfg.bytes, resp.payload, resp.length);
        s.reportCfg.length = resp.length;
        IOLog("Pd2227Touch: TOUCH_CONFIG loaded (%u bytes)\n", (unsigned)s.reportCfg.length);
    } else {
        // Fallback standard TCM active-object descriptor
        static const uint8_t kDefaultDesc[] = {
            SYNA_TOUCH_FOREACH_ACTIVE_OBJ,
            SYNA_TOUCH_OBJ_INDEX, 4,
            SYNA_TOUCH_OBJ_CLASSIFICATION, 4,
            SYNA_TOUCH_OBJ_X_POSITION, 16,
            SYNA_TOUCH_OBJ_Y_POSITION, 16,
            SYNA_TOUCH_OBJ_Z, 8,
            SYNA_TOUCH_FOREACH_END,
            SYNA_TOUCH_END
        };
        memcpy(s.reportCfg.bytes, kDefaultDesc, sizeof(kDefaultDesc));
        s.reportCfg.length = sizeof(kDefaultDesc);
        IOLog("Pd2227Touch: using fallback TOUCH_CONFIG (rc=%d len=%u)\n", rc, resp.length);
    }

    // Explicitly enable touch report (0x11)
    uint8_t reportCode = SYNA_TCM_REPORT_TOUCH;
    (void)syna_tcm_send_command(&bus, SYNA_TCM_CMD_ENABLE_REPORT, &reportCode, 1, &resp, s.scratch, sizeof(s.scratch), 15);

    native_touch_stage_done = 3;
    return true;
}

void touchThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "pd2227_touch");
    Session *s = static_cast<Session *>(IOMalloc(sizeof(Session)));
    if (!s) { native_touch_error = -12; return; }
    memset(s, 0, sizeof(*s));
    s->maxX = PD2227_TB_SENSOR_MAX_X;
    s->maxY = PD2227_TB_SENSOR_MAX_Y;
    s->maxObjects = 10;
    PE_parse_boot_argn("touch-rot", &s->rotFlags, sizeof(s->rotFlags));

    if (!setupStage1And2(*s, native_touch_stage_req)) return;
    if (!setupStage3(*s)) return;
    if (native_touch_stage_req < 4) return;

    native_touch_step = 4;
    native_touch_stage_done = 4;
    struct syna_tcm_bus bus = {s, tcmBusXfer, ioDelayUs};
    struct syna_tcm_message msg = {};
    struct syna_tcm_contact contacts[SYNA_TCM_MAX_CONTACTS];

    for (;;) {
        // GPIO25 IRQ is active low (bit 0 of TLMM GPIO_IN_OUT == 0 when asserted)
        if ((rd32(s->tlmmIrq.va, 4u) & 1u) != 0u) {
            IOSleep(4);
            continue;
        }
        int rc = syna_tcm_read_message(&bus, &msg, s->scratch, sizeof(s->scratch));
        native_touch_frames = native_touch_frames + 1;
        if (rc == SYNA_TCM_OK && msg.code == SYNA_TCM_REPORT_TOUCH) {
            unsigned count = 0;
            if (syna_tcm_decode_touch_report(&s->reportCfg, msg.payload, msg.length,
                                             s->maxObjects, contacts, SYNA_TCM_MAX_CONTACTS, &count) == SYNA_TCM_OK) {
                native_touch_valid = native_touch_valid + 1;
                publishContacts(*s, count, contacts);
            }
        } else {
            IOSleep(2);
        }
    }
}

} // namespace

extern "C" void native_touch_set_sink(void (*sink)(void *), void *context) {
    gTouchSinkContext = context;
    __atomic_store_n(&gTouchSink, sink, __ATOMIC_RELEASE);
}

extern "C" void native_touch_probe(void) {
    unsigned stage = 0;
    if (!PE_parse_boot_argn("touch", &stage, sizeof(stage)) || stage < 1 || native_touch_stage_req) return;
    if (stage > 4) stage = 4;
    native_touch_stage_req = stage;
    thread_t thread = nullptr;
    if (kernel_thread_start(touchThread, nullptr, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
    } else {
        native_touch_error = -12;
    }
}
