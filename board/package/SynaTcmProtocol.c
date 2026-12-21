// SPDX-License-Identifier: BSD-2-Clause-Patent
// Clean-room Synaptics TouchComm (TCM v1) over SPI protocol parser and transport helpers.
#include "SynaTcmProtocol.h"
#include <string.h>

static uint16_t rd_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t read_bits_le(const uint8_t *buf, size_t buf_len, size_t bit_offset, unsigned bits) {
    if (!bits || bits > 32u) return 0;
    size_t total_bits = buf_len * 8u;
    if (bit_offset + bits > total_bits) return 0;
    uint32_t val = 0;
    for (unsigned i = 0; i < bits; ++i) {
        size_t pos = bit_offset + i;
        uint32_t bit = (buf[pos >> 3] >> (pos & 7u)) & 1u;
        val |= (bit << i);
    }
    return val;
}

int syna_tcm_read_message(const struct syna_tcm_bus *bus, struct syna_tcm_message *msg,
                          uint8_t *scratch, size_t scratch_size) {
    if (!bus || !bus->xfer || !msg || !scratch || scratch_size < 16u) return SYNA_TCM_ERR_PARAM;

    // Step 1: Read 4-byte TCM header [marker=0xA5, code, len_lo, len_hi].
    // Some SPI controllers/firmware emit 1-4 idle padding bytes before 0xA5; scan up to 8 bytes.
    uint8_t hdr_buf[12];
    memset(hdr_buf, 0, sizeof(hdr_buf));
    int rc = bus->xfer(bus->ctx, NULL, hdr_buf, 4u);
    if (rc != 0) return rc;

    size_t marker_idx = 4u;
    for (size_t i = 0; i < 4u; ++i) {
        if (hdr_buf[i] == SYNA_TCM_MARKER) {
            marker_idx = i;
            break;
        }
    }
    if (marker_idx == 4u) {
        return SYNA_TCM_ERR_PROTO;
    }

    uint8_t hdr[4];
    size_t have = 4u - marker_idx;
    memcpy(hdr, hdr_buf + marker_idx, have);
    if (have < 4u) {
        rc = bus->xfer(bus->ctx, NULL, hdr + have, 4u - have);
        if (rc != 0) return rc;
    }

    uint8_t code = hdr[1];
    uint16_t length = rd_le16(hdr + 2);
    msg->code = code;
    msg->length = length;

    if (length == 0u) {
        return SYNA_TCM_OK;
    }
    if (length > SYNA_TCM_MAX_PAYLOAD) {
        return SYNA_TCM_ERR_OVERFLOW;
    }

    // Step 2: Continued read loop for payload bytes.
    // Standard TCM SPI continued read format:
    //   read chunk: [0xA5, 0x03 (CONTINUED_READ), payload_chunk..., 0x5A]
    size_t remaining = length;
    size_t copied = 0;
    size_t max_chunk = scratch_size - 3u;
    if (max_chunk == 0u) return SYNA_TCM_ERR_PARAM;

    while (remaining > 0u) {
        size_t chunk = remaining < max_chunk ? remaining : max_chunk;
        size_t xfer_len = 2u + chunk + 1u; // marker + STATUS_CONTINUED_READ + chunk + trailer
        rc = bus->xfer(bus->ctx, NULL, scratch, xfer_len);
        if (rc != 0) return rc;
        if (scratch[0] != SYNA_TCM_MARKER || scratch[1] != SYNA_TCM_STATUS_CONTINUED_READ) {
            return SYNA_TCM_ERR_PROTO;
        }
        memcpy(msg->payload + copied, scratch + 2u, chunk);
        copied += chunk;
        remaining -= chunk;
    }

    return SYNA_TCM_OK;
}

int syna_tcm_send_command(const struct syna_tcm_bus *bus, uint8_t cmd,
                          const uint8_t *payload, uint16_t payload_len,
                          struct syna_tcm_message *resp,
                          uint8_t *scratch, size_t scratch_size,
                          unsigned max_polls) {
    if (!bus || !bus->xfer || !resp || !scratch) return SYNA_TCM_ERR_PARAM;
    if (payload_len > 0u && !payload) return SYNA_TCM_ERR_PARAM;
    size_t tx_len = 3u + (size_t)payload_len;
    if (tx_len > scratch_size) return SYNA_TCM_ERR_OVERFLOW;

    scratch[0] = cmd;
    scratch[1] = (uint8_t)(payload_len & 0xffu);
    scratch[2] = (uint8_t)((payload_len >> 8) & 0xffu);
    if (payload_len > 0u) {
        memcpy(scratch + 3u, payload, payload_len);
    }

    int rc = bus->xfer(bus->ctx, scratch, NULL, tx_len);
    if (rc != 0) return rc;

    if (max_polls == 0u) max_polls = 20u;
    for (unsigned attempt = 0; attempt < max_polls; ++attempt) {
        if (bus->delay_us) bus->delay_us(bus->ctx, 2000u);
        rc = syna_tcm_read_message(bus, resp, scratch, scratch_size);
        if (rc != SYNA_TCM_OK) continue;
        // Skip asynchronous reports or IDLE status while waiting for command response
        if (resp->code == SYNA_TCM_STATUS_IDLE) continue;
        if (resp->code == SYNA_TCM_REPORT_TOUCH || resp->code == SYNA_TCM_REPORT_DELTA ||
            resp->code == SYNA_TCM_REPORT_RAW) {
            continue;
        }
        // For CMD_IDENTIFY, some firmware responds with STATUS_OK, others emit REPORT_IDENTIFY directly.
        if (resp->code == SYNA_TCM_STATUS_OK ||
            (cmd == SYNA_TCM_CMD_IDENTIFY && resp->code == SYNA_TCM_REPORT_IDENTIFY) ||
            (cmd == SYNA_TCM_CMD_RESET && resp->code == SYNA_TCM_REPORT_IDENTIFY)) {
            return SYNA_TCM_OK;
        }
        return SYNA_TCM_ERR_IO;
    }
    return SYNA_TCM_ERR_TIMEOUT;
}

int syna_tcm_parse_identify(const uint8_t *payload, size_t len, struct syna_tcm_identify *out) {
    if (!payload || !out || len < 24u) return SYNA_TCM_ERR_PARAM;
    memset(out, 0, sizeof(*out));
    out->version = payload[0];
    out->mode = payload[1];
    memcpy(out->part_number, payload + 2u, 16u);
    out->part_number[16] = '\0';
    for (size_t i = 0; i < 16u; ++i) {
        uint8_t c = (uint8_t)out->part_number[i];
        if (c == 0u) break;
        if (c < 0x20u || c > 0x7eu) out->part_number[i] = '?';
    }
    out->build_id = rd_le32(payload + 18u);
    out->max_write_size = rd_le16(payload + 22u);
    return SYNA_TCM_OK;
}

int syna_tcm_parse_app_info(const uint8_t *payload, size_t len, struct syna_tcm_app_info *out) {
    // Synaptics TCM v1 Application Info layout (tcm_app_info, >= 38 bytes)
    if (!payload || !out || len < 38u) return SYNA_TCM_ERR_PARAM;
    memset(out, 0, sizeof(*out));
    out->version = rd_le16(payload + 0u);
    out->status = rd_le16(payload + 2u);
    out->app_config_version = rd_le16(payload + 4u);
    // bytes 6..15: static_config_size(2), dynamic_config_size(2), app_config_start_write_block(2),
    //              app_config_size(2), max_touch_report_config_size(2), max_touch_report_payload_size(2)
    out->max_touch_report_config_size = rd_le16(payload + 14u);
    out->max_touch_report_payload_size = rd_le16(payload + 16u);
    // bytes 18..33: customer_config_id(16)
    // bytes 34..37: max_x(2), max_y(2)
    out->max_x = rd_le16(payload + 34u);
    out->max_y = rd_le16(payload + 36u);
    if (len >= 40u) out->max_objects = rd_le16(payload + 38u);
    if (len >= 42u) out->num_of_buttons = rd_le16(payload + 40u);
    if (len >= 44u) out->num_of_image_rows = rd_le16(payload + 42u);
    if (len >= 46u) out->num_of_image_cols = rd_le16(payload + 44u);
    return SYNA_TCM_OK;
}

int syna_tcm_decode_touch_report(const struct syna_tcm_report_config *cfg,
                                 const uint8_t *payload, size_t payload_len,
                                 unsigned max_objects,
                                 struct syna_tcm_contact *out_contacts,
                                 unsigned max_out,
                                 unsigned *out_count) {
    if (!cfg || !payload || !out_contacts || !out_count || cfg->length == 0u) {
        return SYNA_TCM_ERR_PARAM;
    }
    if (max_objects == 0u || max_objects > 32u) max_objects = 10u;

    size_t bit_off = 0;
    size_t total_bits = payload_len * 8u;
    unsigned count = 0;

    int in_loop = 0;
    int active_only = 0;
    size_t loop_start_idx = 0;
    unsigned loop_obj_idx = 0;
    struct syna_tcm_contact cur;
    memset(&cur, 0, sizeof(cur));
    int cur_has_class = 0;
    int cur_has_id = 0;

    size_t i = 0;
    unsigned guard = 0;
    while (i < cfg->length && guard++ < 2048u) {
        uint8_t code = cfg->bytes[i++];
        switch (code) {
            case SYNA_TOUCH_END:
                *out_count = count;
                return SYNA_TCM_OK;

            case SYNA_TOUCH_FOREACH_ACTIVE_OBJ:
            case SYNA_TOUCH_FOREACH_OBJ:
                in_loop = 1;
                active_only = (code == SYNA_TOUCH_FOREACH_ACTIVE_OBJ);
                loop_start_idx = i;
                loop_obj_idx = 0;
                memset(&cur, 0, sizeof(cur));
                cur_has_class = 0;
                cur_has_id = 0;
                if (active_only && bit_off >= total_bits) {
                    // No active objects remain in the report payload; jump past FOREACH_END.
                    while (i < cfg->length && cfg->bytes[i] != SYNA_TOUCH_FOREACH_END) {
                        uint8_t skip_c = cfg->bytes[i++];
                        if (skip_c != SYNA_TOUCH_PAD_TO_NEXT_BYTE && skip_c != SYNA_TOUCH_FOREACH_END && i < cfg->length) {
                            i++; // skip bit-width operand
                        }
                    }
                    if (i < cfg->length) i++; // consume FOREACH_END
                    in_loop = 0;
                }
                break;

            case SYNA_TOUCH_FOREACH_END:
                if (in_loop) {
                    if (!cur_has_id) cur.id = (uint8_t)loop_obj_idx;
                    int is_finger = (!cur_has_class) ||
                                    (cur.classification == SYNA_OBJ_FINGER) ||
                                    (cur.classification == SYNA_OBJ_GLOVED_FINGER) ||
                                    (cur.classification == SYNA_OBJ_STYLUS);
                    if (is_finger && count < max_out) {
                        out_contacts[count++] = cur;
                    }
                    loop_obj_idx++;
                    memset(&cur, 0, sizeof(cur));
                    cur_has_class = 0;
                    cur_has_id = 0;

                    int more = active_only ? (bit_off < total_bits && loop_obj_idx < max_objects)
                                           : (loop_obj_idx < max_objects && bit_off < total_bits);
                    if (more) {
                        i = loop_start_idx;
                    } else {
                        in_loop = 0;
                    }
                }
                break;

            case SYNA_TOUCH_PAD_TO_NEXT_BYTE:
                bit_off = (bit_off + 7u) & ~7u;
                break;

            default: {
                if (i >= cfg->length) return SYNA_TCM_ERR_PROTO;
                unsigned bits = cfg->bytes[i++];
                if (bits > 32u) {
                    bit_off += bits;
                    break;
                }
                if (bit_off + bits > total_bits) {
                    if (in_loop && active_only) {
                        // Trailing padding bits at the end of payload: end active object loop cleanly.
                        *out_count = count;
                        return SYNA_TCM_OK;
                    }
                    return SYNA_TCM_ERR_PROTO;
                }
                uint32_t val = read_bits_le(payload, payload_len, bit_off, bits);
                bit_off += bits;
                if (in_loop) {
                    switch (code) {
                        case SYNA_TOUCH_OBJ_INDEX:
                            cur.id = (uint8_t)val;
                            cur_has_id = 1;
                            break;
                        case SYNA_TOUCH_OBJ_CLASSIFICATION:
                            cur.classification = (uint8_t)val;
                            cur_has_class = 1;
                            break;
                        case SYNA_TOUCH_OBJ_X_POSITION:
                            cur.x = (uint16_t)val;
                            break;
                        case SYNA_TOUCH_OBJ_Y_POSITION:
                            cur.y = (uint16_t)val;
                            break;
                        case SYNA_TOUCH_OBJ_Z:
                            cur.z = (uint16_t)val;
                            break;
                        case SYNA_TOUCH_OBJ_X_WIDTH:
                            cur.wx = (uint16_t)val;
                            break;
                        case SYNA_TOUCH_OBJ_Y_WIDTH:
                            cur.wy = (uint16_t)val;
                            break;
                        default:
                            break;
                    }
                }
                break;
            }
        }
    }

    *out_count = count;
    return SYNA_TCM_OK;
}
