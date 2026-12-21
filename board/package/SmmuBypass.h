// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pass-through stream mapping in the SM8550 firmware-managed apps SMMU (15000000).
#ifndef PD2227_SMMU_BYPASS_H
#define PD2227_SMMU_BYPASS_H
#include <stdint.h>

struct smmu_io {
    void *ctx;
    uint32_t (*rd)(void *ctx, unsigned offset);
    void (*wr)(void *ctx, unsigned offset, uint32_t value);
};

struct smmu_plan {
    unsigned slot, bank, pages;
    int reuse;
    int bank_ready;
    const char *error;
};

static inline unsigned smmu_bits(unsigned code) {
    switch (code) {
        case 0: return 32; case 1: return 36; case 2: return 40;
        case 3: return 42; case 4: return 44; case 5: return 48;
        default: return 0;
    }
}

static inline struct smmu_plan smmu_plan_bypass(const struct smmu_io *io, uint16_t stream, uint64_t dma, uint64_t bytes) {
    struct smmu_plan p = {0xffffffffu, 0, 0, 0, 0, 0};
    uint32_t idr0 = io->rd(io->ctx, 0x20), idr1 = io->rd(io->ctx, 0x24), idr2 = io->rd(io->ctx, 0x28);
    unsigned count = idr0 & 255u;
    if (!(idr0 & (1u << 30)) || !(idr2 & (1u << 12))) { p.error = "SMMU AArch64 stage 1 unsupported"; return p; }
    for (unsigned shift = 0; shift <= 8; shift += 4) {
        unsigned bits = smmu_bits((idr2 >> shift) & 15u);
        if (!bits || !bytes || dma >= (1ull << bits) || bytes > (1ull << bits) - dma) {
            p.error = "DMA exceeds SMMU address width"; return p;
        }
    }
    unsigned banks = idr1 & 255u;
    p.pages = 1u << (((idr1 >> 28) & 7u) + 1u);
    if ((idr1 >> 31) || !count || p.pages > 128u || banks < 2u || banks > 128u || (p.pages + banks) * 4096u > 0xd0000u) {
        p.error = "unsupported SMMU geometry"; return p;
    }
    if (count > 128u) count = 128u;
    p.bank = banks - 1u;
    unsigned matches = 0, sharing = 0;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t smr = io->rd(io->ctx, 0x800u + 4u * i);
        if (!(smr & 0x80000000u)) { if (p.slot == 0xffffffffu) p.slot = i; continue; }
        uint32_t s2cr = io->rd(io->ctx, 0xc00u + 4u * i);
        uint32_t mask = (smr >> 16) & 0x7fffu;
        int ourBank = ((s2cr >> 16) & 3u) == 0u && (s2cr & 255u) == p.bank;
        if (((smr ^ stream) & 0xffffu & ~mask) == 0u) {
            if (++matches > 1u || mask || !ourBank) { p.slot = i; p.error = "conflicting stream mapping"; return p; }
            p.reuse = 1; p.slot = i;
        } else if (ourBank) {
            ++sharing;
        }
    }
    uint32_t sctlr = io->rd(io->ctx, (p.pages + p.bank) * 4096u);
    uint32_t cbar = io->rd(io->ctx, 0x1000u + 4u * p.bank), cba2r = io->rd(io->ctx, 0x1800u + 4u * p.bank);
    p.bank_ready = (sctlr == 0u && cbar == 0x10000u && (cba2r & ~1u) == 0u && (cba2r & 1u));
    if ((sctlr & 1u) || ((sharing || p.reuse) && !p.bank_ready)) { p.error = "reserved context bank is not a bypass bank"; return p; }
    if (p.slot == 0xffffffffu) p.error = "no free stream-match group";
    return p;
}

static inline const char *smmu_configure_bypass(const struct smmu_io *io, const struct smmu_plan *p, uint16_t stream) {
    if (p->error) return p->error;
    unsigned cb = (p->pages + p->bank) * 4096u;
    if (!p->bank_ready) {
        io->wr(io->ctx, cb, 0u);
        io->wr(io->ctx, 0x1800u + 4u * p->bank, 1u);
        io->wr(io->ctx, 0x1000u + 4u * p->bank, 0x10000u);
    }
    if (io->rd(io->ctx, cb) != 0u || io->rd(io->ctx, 0x1800u + 4u * p->bank) != 1u || io->rd(io->ctx, 0x1000u + 4u * p->bank) != 0x10000u)
        return "SMMU bypass bank readback";
    if (!p->reuse) {
        io->wr(io->ctx, 0xc00u + 4u * p->slot, p->bank);
        if (io->rd(io->ctx, 0xc00u + 4u * p->slot) != p->bank) return "SMMU stream context readback";
        io->wr(io->ctx, 0x800u + 4u * p->slot, 0x80000000u | stream);
    }
    if (io->rd(io->ctx, 0x800u + 4u * p->slot) != (0x80000000u | stream) || io->rd(io->ctx, 0xc00u + 4u * p->slot) != p->bank)
        return "SMMU stream mapping readback";
    return 0;
}
#endif
