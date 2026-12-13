// Compatibility adapter for the Apache-2.0 HomeKit pairing store.
#pragma once

#include "tlv8.h"

#define AP2_TLV_STATE TLV_TYPE_STATE
#define AP2_TLV_IDENTIFIER TLV_TYPE_IDENTIFIER
#define AP2_TLV_PUBLIC_KEY TLV_TYPE_PUBLIC_KEY

typedef tlv8_encoder_t ap2_tlv8_writer_t;

static inline void ap2_tlv8_writer_init(ap2_tlv8_writer_t *writer,
                                         uint8_t *out, size_t capacity) {
  tlv8_encoder_init(writer, out, capacity);
}

static inline bool ap2_tlv8_put(ap2_tlv8_writer_t *writer, uint8_t type,
                                const uint8_t *value, size_t length) {
  return tlv8_encode(writer, type, value, length);
}

static inline bool ap2_tlv8_put_byte(ap2_tlv8_writer_t *writer, uint8_t type,
                                     uint8_t value) {
  return tlv8_encode_byte(writer, type, value);
}

static inline size_t ap2_tlv8_writer_size(const ap2_tlv8_writer_t *writer) {
  return tlv8_encoder_size(writer);
}
