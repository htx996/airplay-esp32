// SPDX-License-Identifier: MIT
// Adapted from CastFabric's documented SafetyData wire protocol.
// See licenses/CastFabric-MIT.txt.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "psa/crypto.h"

typedef struct {
  uint8_t key[32], tx_iv[16], rx_iv[16];
  bool rx_selected, negotiated, peer_verified, local_verified;
  unsigned auth_mode;
  char local_challenge[33], peer_challenge[33];
  uint16_t peer_seq;
} miplay_safety_t;

bool miplay_md_hex(psa_algorithm_t type, const uint8_t *data, size_t size, char *out);
bool miplay_hmac_hex(psa_algorithm_t type, const uint8_t *key, size_t key_len,
                     const uint8_t *data, size_t len, char *out);
bool miplay_secure_equal(const void *a, const void *b, size_t n);
bool miplay_safety_init(miplay_safety_t *s, const char *endpoint_text);
size_t miplay_safety_wrap(miplay_safety_t *s, const uint8_t *p, size_t n,
                         uint8_t *out, size_t capacity);
bool miplay_safety_unwrap(miplay_safety_t *s, const uint8_t *wire, size_t n,
                          uint8_t *out, size_t capacity, size_t *length,
                          const char *first_tag);
size_t miplay_envelope(const char *tag, const char *json, uint8_t *out, size_t cap);
bool miplay_envelope_payload(const uint8_t *data, size_t size, const char *tag,
                             const uint8_t **payload, size_t *length);
bool miplay_safety_digest(const miplay_safety_t *s, const char *challenge,
                          unsigned mode, char out[65]);

/* Known-answer startup test for the target's PSA implementation. */
bool miplay_safety_selftest(void);
