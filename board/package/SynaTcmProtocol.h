// SPDX-License-Identifier: BSD-2-Clause-Patent
// Clean-room Synaptics TouchComm (TCM v1) over SPI protocol parser and transport helpers.
// Pure C11, no dynamic allocation, host-tested independently of XNU.
#ifndef SYNA_TCM_PROTOCOL_H
#define SYNA_TCM_PROTOCOL_H
#include <stdint.h>
#include <stddef.h>

#define SYNA_TCM_MARKER                 0xA5u
#define SYNA_TCM_TRAILER                0x5Au

// TCM status / report codes
#define SYNA_TCM_STATUS_IDLE            0x00u
#define SYNA_TCM_STATUS_OK              0x01u
#define SYNA_TCM_STATUS_CONTINUED_READ  0x03u
#define SYNA_TCM_STATUS_BAD_COMMAND     0x0Au
#define SYNA_TCM_STATUS_INVALID         0xFFu

#define SYNA_TCM_REPORT_IDENTIFY        0x10u
#define SYNA_TCM_REPORT_TOUCH           0x11u
#define SYNA_TCM_REPORT_DELTA           0x12u
#define SYNA_TCM_REPORT_RAW             0x13u

// TCM commands
#define SYNA_TCM_CMD_IDENTIFY           0x02u
#define SYNA_TCM_CMD_RESET              0x04u
#define SYNA_TCM_CMD_ENABLE_REPORT      0x05u
#define SYNA_TCM_CMD_DISABLE_REPORT     0x06u
#define SYNA_TCM_CMD_GET_APP_INFO       0x20u
#define SYNA_TCM_CMD_GET_TOUCH_CONFIG   0x23u

// TCM mode bytes (in REPORT_IDENTIFY)
#define SYNA_TCM_MODE_APPLICATION       0x01u
#define SYNA_TCM_MODE_BOOTLOADER        0x0Bu
#define SYNA_TCM_MODE_TDDI_BOOTLOADER   0x0Cu

// Touch report configuration entity codes (TCM Touch Report Descriptor)
#define SYNA_TOUCH_END                  0x00u
#define SYNA_TOUCH_FOREACH_ACTIVE_OBJ   0x01u
#define SYNA_TOUCH_FOREACH_OBJ          0x02u
#define SYNA_TOUCH_FOREACH_END          0x03u
#define SYNA_TOUCH_PAD_TO_NEXT_BYTE     0x04u
#define SYNA_TOUCH_TIMESTAMP            0x05u
#define SYNA_TOUCH_OBJ_INDEX            0x06u
#define SYNA_TOUCH_OBJ_CLASSIFICATION   0x07u
#define SYNA_TOUCH_OBJ_X_POSITION       0x08u
#define SYNA_TOUCH_OBJ_Y_POSITION       0x09u
#define SYNA_TOUCH_OBJ_Z                0x0Au
#define SYNA_TOUCH_OBJ_X_WIDTH          0x0Bu
#define SYNA_TOUCH_OBJ_Y_WIDTH          0x0Cu
#define SYNA_TOUCH_TX_POS_TIXELS        0x0Du
#define SYNA_TOUCH_RX_POS_TIXELS        0x0Eu
#define SYNA_TOUCH_NUM_ACTIVE_OBJECTS   0x17u
#define SYNA_TOUCH_N_BYTES_TO_SKIP      0xC0u // vendor extensions / custom skips

// Object classification values
#define SYNA_OBJ_LIFT                   0x00u
#define SYNA_OBJ_FINGER                 0x01u
#define SYNA_OBJ_GLOVED_FINGER          0x02u
#define SYNA_OBJ_STYLUS                 0x03u
#define SYNA_OBJ_ERASER                 0x04u
#define SYNA_OBJ_SMALL_OBJECT           0x05u
#define SYNA_OBJ_PALM                   0x06u

#define SYNA_TCM_MAX_CONTACTS           12u
#define SYNA_TCM_MAX_REPORT_CONFIG      128u
#define SYNA_TCM_MAX_PAYLOAD            512u

#define SYNA_TCM_OK                     0
#define SYNA_TCM_ERR_PARAM             (-22)
#define SYNA_TCM_ERR_IO                (-5)
#define SYNA_TCM_ERR_PROTO             (-71)
#define SYNA_TCM_ERR_TIMEOUT           (-110)
#define SYNA_TCM_ERR_OVERFLOW          (-75)

struct syna_tcm_bus {
    void *ctx;
    // Full-duplex or half-duplex SPI transfer keeping CS active for the whole call.
    // Either tx or rx may be NULL (tx==NULL sends 0x00/0xFF dummy bytes; rx==NULL discards).
    int (*xfer)(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len);
    void (*delay_us)(void *ctx, unsigned us);
};

struct syna_tcm_identify {
    uint8_t version;
    uint8_t mode;
    char part_number[17]; // NUL-terminated
    uint32_t build_id;
    uint16_t max_write_size;
};

struct syna_tcm_app_info {
    uint16_t version;
    uint16_t status;
    uint16_t app_config_version;
    uint16_t max_touch_report_config_size;
    uint16_t max_touch_report_payload_size;
    uint16_t max_x;
    uint16_t max_y;
    uint16_t max_objects;
    uint16_t num_of_buttons;
    uint16_t num_of_image_rows;
    uint16_t num_of_image_cols;
};

struct syna_tcm_contact {
    uint8_t id;
    uint8_t classification;
    uint16_t x;
    uint16_t y;
    uint16_t z;
    uint16_t wx;
    uint16_t wy;
};

struct syna_tcm_message {
    uint8_t code;
    uint16_t length;
    uint8_t payload[SYNA_TCM_MAX_PAYLOAD];
};

struct syna_tcm_report_config {
    uint8_t bytes[SYNA_TCM_MAX_REPORT_CONFIG];
    size_t length;
};

// Low-level SPI message operations
int syna_tcm_read_message(const struct syna_tcm_bus *bus, struct syna_tcm_message *msg,
                          uint8_t *scratch, size_t scratch_size);
int syna_tcm_send_command(const struct syna_tcm_bus *bus, uint8_t cmd,
                          const uint8_t *payload, uint16_t payload_len,
                          struct syna_tcm_message *resp,
                          uint8_t *scratch, size_t scratch_size,
                          unsigned max_polls);

// Pure parsers (no bus I/O)
int syna_tcm_parse_identify(const uint8_t *payload, size_t len, struct syna_tcm_identify *out);
int syna_tcm_parse_app_info(const uint8_t *payload, size_t len, struct syna_tcm_app_info *out);
int syna_tcm_decode_touch_report(const struct syna_tcm_report_config *cfg,
                                 const uint8_t *payload, size_t payload_len,
                                 unsigned max_objects,
                                 struct syna_tcm_contact *out_contacts,
                                 unsigned max_out,
                                 unsigned *out_count);

#endif
