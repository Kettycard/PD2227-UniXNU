// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for Pd2227TouchBoard.h and SynaTcmProtocol.{h,c}.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../Pd2227TouchBoard.h"
#include "../SynaTcmProtocol.h"

struct mock_spi {
    uint8_t rx_chunks[8][64];
    size_t rx_lens[8];
    unsigned rx_idx;
    unsigned tx_count;
    uint8_t last_tx[32];
    size_t last_tx_len;
};

static int mock_xfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len) {
    struct mock_spi *m = (struct mock_spi *)ctx;
    if (tx) {
        m->tx_count++;
        m->last_tx_len = len < sizeof(m->last_tx) ? len : sizeof(m->last_tx);
        memcpy(m->last_tx, tx, m->last_tx_len);
    }
    if (rx) {
        assert(m->rx_idx < 8u);
        assert(len <= m->rx_lens[m->rx_idx]);
        memcpy(rx, m->rx_chunks[m->rx_idx], len);
        m->rx_idx++;
    }
    return 0;
}

static void mock_delay(void *ctx, unsigned us) {
    (void)ctx;
    (void)us;
}

static void test_board_constants_and_clocks(void) {
    // Verify SM8550 QUP1 SE6 pin muxes: GPIO48 MISO uses func=2, GPIO49/50/51 use func=1!
    uint32_t miso_cfg = pd2227_tb_pin_cfg(PD2227_TB_FUNC_MISO_SE6, PD2227_TB_DRIVE_6MA, 0, 0);
    uint32_t mosi_cfg = pd2227_tb_pin_cfg(PD2227_TB_FUNC_MOSI_SE6, PD2227_TB_DRIVE_8MA, 0, 0);
    assert(((miso_cfg >> 2) & 15u) == 2u);
    assert(((mosi_cfg >> 2) & 15u) == 1u);
    assert(((mosi_cfg >> 6) & 7u) == 3u); // 8mA

    // Verify DFS clock selection for 10 MHz SPI target (oversampling=1)
    uint64_t levels[4] = {19200000ULL, 50000000ULL, 75000000ULL, 100000000ULL};
    struct pd2227_tb_clock_choice ch;
    assert(pd2227_tb_choose_clock(levels, 4u, 1u, PD2227_TB_SPI_DEFAULT_HZ, &ch) == 0);
    assert(ch.actual_hz == 10000000ULL);
    assert(ch.level == 1u); // prefers lowest sclk (50 MHz / 5) over 100 MHz / 10
    assert(ch.div == 5u);

    // Verify HID coordinate scaling (14400x32000 -> 30480x20320)
    int hx = -1, hy = -1;
    pd2227_tb_scale_to_hid(7200u, 16000u, 14400u, 32000u, 0u, &hx, &hy);
    assert(hx == 15240 && hy == 10160);

    pd2227_tb_scale_to_hid(0u, 32000u, 14400u, 32000u, PD2227_TB_ROT_FLIP_Y, &hx, &hy);
    assert(hx == 0 && hy == 0);

    pd2227_tb_scale_to_hid(14400u, 0u, 14400u, 32000u, PD2227_TB_ROT_SWAP_XY, &hx, &hy);
    assert(hx == 0 && hy == 20320);
}

static void test_tcm_identify_and_continued_read(void) {
    struct mock_spi m;
    memset(&m, 0, sizeof(m));

    // Chunk 0: 4-byte header with 1 leading 0xFF dummy byte, then 0xA5, code=REPORT_IDENTIFY(0x10), len_lo=24
    m.rx_chunks[0][0] = 0xFFu;
    m.rx_chunks[0][1] = SYNA_TCM_MARKER;
    m.rx_chunks[0][2] = SYNA_TCM_REPORT_IDENTIFY;
    m.rx_chunks[0][3] = 24u;
    m.rx_lens[0] = 4u;

    // Chunk 1: remaining 1 byte of header (len_hi=0)
    m.rx_chunks[1][0] = 0u;
    m.rx_lens[1] = 1u;

    // Chunk 2: continued read payload (2 + 24 + 1 = 27 bytes)
    uint8_t *p = m.rx_chunks[2];
    p[0] = SYNA_TCM_MARKER;
    p[1] = SYNA_TCM_STATUS_CONTINUED_READ;
    p[2] = 0x01u; // version 1
    p[3] = SYNA_TCM_MODE_APPLICATION;
    memcpy(p + 4, "S3910_PD2227\0\0\0\0", 16);
    p[20] = 0x78; p[21] = 0x56; p[22] = 0x34; p[23] = 0x12; // build_id 0x12345678
    p[24] = 0x00; p[25] = 0x01; // max_write_size 256
    p[26] = SYNA_TCM_TRAILER;
    m.rx_lens[2] = 27u;

    struct syna_tcm_bus bus = {&m, mock_xfer, mock_delay};
    struct syna_tcm_message resp;
    uint8_t scratch[64];
    assert(syna_tcm_send_command(&bus, SYNA_TCM_CMD_IDENTIFY, NULL, 0, &resp, scratch, sizeof(scratch), 4) == SYNA_TCM_OK);
    assert(m.tx_count == 1u && m.last_tx[0] == SYNA_TCM_CMD_IDENTIFY && m.last_tx[1] == 0 && m.last_tx[2] == 0);
    assert(resp.code == SYNA_TCM_REPORT_IDENTIFY && resp.length == 24u);

    struct syna_tcm_identify id;
    assert(syna_tcm_parse_identify(resp.payload, resp.length, &id) == SYNA_TCM_OK);
    assert(id.version == 1u);
    assert(id.mode == SYNA_TCM_MODE_APPLICATION);
    assert(strcmp(id.part_number, "S3910_PD2227") == 0);
    assert(id.build_id == 0x12345678u);
    assert(id.max_write_size == 256u);
}

static void test_tcm_touch_report_decoder(void) {
    // Standard Synaptics TCM touch report descriptor:
    //   FOREACH_ACTIVE_OBJ
    //     OBJ_INDEX (4 bits)
    //     OBJ_CLASSIFICATION (4 bits)
    //     OBJ_X_POSITION (16 bits)
    //     OBJ_Y_POSITION (16 bits)
    //     OBJ_Z (8 bits)
    //   FOREACH_END
    //   END
    static const uint8_t desc[] = {
        SYNA_TOUCH_FOREACH_ACTIVE_OBJ,
        SYNA_TOUCH_OBJ_INDEX, 4,
        SYNA_TOUCH_OBJ_CLASSIFICATION, 4,
        SYNA_TOUCH_OBJ_X_POSITION, 16,
        SYNA_TOUCH_OBJ_Y_POSITION, 16,
        SYNA_TOUCH_OBJ_Z, 8,
        SYNA_TOUCH_FOREACH_END,
        SYNA_TOUCH_END
    };
    struct syna_tcm_report_config cfg;
    memcpy(cfg.bytes, desc, sizeof(desc));
    cfg.length = sizeof(desc);

    // Encode 3 objects in payload (6 bytes each):
    //   obj 0: id=2, class=FINGER(1), x=7200 (0x1c20), y=16000 (0x3e80), z=80
    //   obj 1: id=4, class=PALM(6),   x=100, y=200, z=255  -> filtered out!
    //   obj 2: id=5, class=FINGER(1), x=14400 (0x3840), y=32000 (0x7d00), z=90
    uint8_t payload[18] = {
        (uint8_t)(2u | (SYNA_OBJ_FINGER << 4)), 0x20, 0x1c, 0x80, 0x3e, 80,
        (uint8_t)(4u | (SYNA_OBJ_PALM << 4)),   0x64, 0x00, 0xc8, 0x00, 255,
        (uint8_t)(5u | (SYNA_OBJ_FINGER << 4)), 0x40, 0x38, 0x00, 0x7d, 90,
    };

    struct syna_tcm_contact contacts[SYNA_TCM_MAX_CONTACTS];
    unsigned count = 0;
    assert(syna_tcm_decode_touch_report(&cfg, payload, sizeof(payload), 10u, contacts, SYNA_TCM_MAX_CONTACTS, &count) == SYNA_TCM_OK);
    assert(count == 2u);
    assert(contacts[0].id == 2u && contacts[0].x == 7200u && contacts[0].y == 16000u && contacts[0].z == 80u);
    assert(contacts[1].id == 5u && contacts[1].x == 14400u && contacts[1].y == 32000u && contacts[1].z == 90u);

    // Empty payload (all fingers lifted) -> count == 0
    assert(syna_tcm_decode_touch_report(&cfg, payload, 0u, 10u, contacts, SYNA_TCM_MAX_CONTACTS, &count) == SYNA_TCM_OK);
    assert(count == 0u);
}

int main(void) {
    test_board_constants_and_clocks();
    test_tcm_identify_and_continued_read();
    test_tcm_touch_report_decoder();
    puts("PASS: Pd2227TouchBoard + SynaTcmProtocol host unit tests");
    return 0;
}
