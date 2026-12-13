// SPDX-FileCopyrightText: 2026 airplay-esp32 contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <string.h>

#include "hap.h"
#include "ap2_pairings.h"
#include "hap_internal.h"
#include "srp.h"
#include "tlv8.h"

#include "esp_log.h"
#include "sodium.h"

static const char *TAG = "hap_setup";

#define TLV_TYPE_METHOD 0x00
#define TLV_TYPE_SALT   0x02
#define TLV_TYPE_PROOF  0x04
#define TLV_TYPE_FLAGS  0x13

#define PAIR_SETUP_M1 1
#define PAIR_SETUP_M2 2
#define PAIR_SETUP_M3 3
#define PAIR_SETUP_M4 4
#define PAIR_SETUP_M5 5
#define PAIR_SETUP_M6 6

esp_err_t hap_pair_setup_m1(hap_session_t *session, const uint8_t *input,
                            size_t input_len, uint8_t *output,
                            size_t output_capacity, size_t *output_len) {
  size_t state_len = 0;
  size_t flags_len = 0;
  const uint8_t *state =
      tlv8_find(input, input_len, TLV_TYPE_STATE, &state_len);
  const uint8_t *flags =
      tlv8_find(input, input_len, TLV_TYPE_FLAGS, &flags_len);

  if (!state || state_len != 1 || state[0] != PAIR_SETUP_M1) {
    ESP_LOGE(TAG, "Invalid pair-setup M1 state");
    return ESP_ERR_INVALID_ARG;
  }

  bool transient = false;
  if (flags && flags_len == 1) {
    transient = (flags[0] & 0x10) != 0;
  }
  session->pair_setup_transient = transient;
  ESP_LOGI(TAG, "Pair-setup M1: %s", transient ? "transient" : "full");

  if (!transient && ap2_pairings_has_admin()) {
    tlv8_encoder_t refused;
    tlv8_encoder_init(&refused, output, output_capacity);
    if (!tlv8_encode_byte(&refused, TLV_TYPE_STATE, PAIR_SETUP_M2) ||
        !tlv8_encode_byte(&refused, TLV_TYPE_ERROR,
                          TLV_ERROR_UNAVAILABLE)) {
      return ESP_ERR_INVALID_SIZE;
    }
    *output_len = tlv8_encoder_size(&refused);
    return ESP_OK;
  }

  if (session->srp) {
    srp_session_free(session->srp);
  }
  session->srp = srp_session_create();
  if (!session->srp) {
    ESP_LOGE(TAG, "Failed to create SRP session");
    return ESP_ERR_NO_MEM;
  }

  const char *password = "3939";
  esp_err_t err = srp_start(session->srp, "Pair-Setup", password);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to start SRP: %d", err);
    return err;
  }

  size_t pk_len = 0;
  const uint8_t *salt = srp_get_salt(session->srp);
  const uint8_t *pk = srp_get_public_key(session->srp, &pk_len);

  tlv8_encoder_t enc;
  tlv8_encoder_init(&enc, output, output_capacity);
  tlv8_encode_byte(&enc, TLV_TYPE_STATE, PAIR_SETUP_M2);
  tlv8_encode(&enc, TLV_TYPE_SALT, salt, SRP_SALT_BYTES);
  tlv8_encode(&enc, TLV_TYPE_PUBLIC_KEY, pk, pk_len);

  *output_len = tlv8_encoder_size(&enc);
  session->pair_setup_state = PAIR_SETUP_M2;
  return ESP_OK;
}

esp_err_t hap_pair_setup_m3(hap_session_t *session, const uint8_t *input,
                            size_t input_len, uint8_t *output,
                            size_t output_capacity, size_t *output_len) {
  if (!session->srp) {
    ESP_LOGE(TAG, "No SRP session for M3");
    return ESP_ERR_INVALID_STATE;
  }

  size_t state_len = 0;
  size_t pk_len = 0;
  size_t proof_len = 0;
  const uint8_t *state =
      tlv8_find(input, input_len, TLV_TYPE_STATE, &state_len);

  if (!state || state_len != 1 || state[0] != PAIR_SETUP_M3) {
    ESP_LOGE(TAG, "Invalid pair-setup M3 state");
    return ESP_ERR_INVALID_ARG;
  }

  uint8_t client_pk[512];
  if (!tlv8_decode_concat(input, input_len, TLV_TYPE_PUBLIC_KEY, client_pk,
                          sizeof(client_pk), &pk_len)) {
    ESP_LOGE(TAG, "Missing client public key in M3");
    return ESP_ERR_INVALID_ARG;
  }

  uint8_t client_proof[64];
  if (!tlv8_decode_concat(input, input_len, TLV_TYPE_PROOF, client_proof,
                          sizeof(client_proof), &proof_len)) {
    ESP_LOGE(TAG, "Missing client proof in M3");
    return ESP_ERR_INVALID_ARG;
  }

  esp_err_t err = srp_verify_client(session->srp, client_pk, pk_len,
                                    client_proof, proof_len);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Client verification failed");
    tlv8_encoder_t enc;
    tlv8_encoder_init(&enc, output, output_capacity);
    tlv8_encode_byte(&enc, TLV_TYPE_STATE, PAIR_SETUP_M4);
    tlv8_encode_byte(&enc, TLV_TYPE_ERROR, 0x02);
    *output_len = tlv8_encoder_size(&enc);
    return ESP_OK;
  }

  if (session->pair_setup_transient) {
    size_t srp_key_len = 0;
    const uint8_t *srp_key = srp_get_session_key(session->srp, &srp_key_len);
    if (!srp_key || srp_key_len == 0) {
      ESP_LOGE(TAG, "Missing SRP session key for transient pairing");
      return ESP_ERR_INVALID_STATE;
    }

    memcpy(session->shared_secret, srp_key, 32);
    hap_hkdf_sha512((uint8_t *)"Control-Salt", 12, srp_key, srp_key_len,
                    (uint8_t *)"Control-Read-Encryption-Key", 27,
                    session->encrypt_key, 32);
    hap_hkdf_sha512((uint8_t *)"Control-Salt", 12, srp_key, srp_key_len,
                    (uint8_t *)"Control-Write-Encryption-Key", 28,
                    session->decrypt_key, 32);
    session->encrypt_nonce = 0;
    session->decrypt_nonce = 0;
    session->session_established = true;
  }
  ESP_LOGI(TAG, "Pair-setup M3 accepted: %s",
           session->pair_setup_transient ? "transient" : "full");

  const uint8_t *server_proof = srp_get_proof(session->srp);

  tlv8_encoder_t enc;
  tlv8_encoder_init(&enc, output, output_capacity);
  tlv8_encode_byte(&enc, TLV_TYPE_STATE, PAIR_SETUP_M4);
  tlv8_encode(&enc, TLV_TYPE_PROOF, server_proof, SRP_PROOF_BYTES);

  *output_len = tlv8_encoder_size(&enc);
  session->pair_setup_state = PAIR_SETUP_M4;

  return ESP_OK;
}

esp_err_t hap_pair_setup_m5(hap_session_t *session, const uint8_t *input,
                            size_t input_len, uint8_t *output,
                            size_t output_capacity, size_t *output_len) {
  if (!session || !session->srp || session->pair_setup_state != PAIR_SETUP_M4 ||
      session->pair_setup_transient || ap2_pairings_count() != 0) {
    return ESP_ERR_INVALID_STATE;
  }
  size_t state_len = 0, srp_key_len = 0, encrypted_len = 0;
  const uint8_t *state = tlv8_find(input, input_len, TLV_TYPE_STATE, &state_len);
  const uint8_t *srp_key = srp_get_session_key(session->srp, &srp_key_len);
  uint8_t encrypted[512];
  if (!state || state_len != 1 || state[0] != PAIR_SETUP_M5 || !srp_key ||
      !tlv8_decode_concat(input, input_len, TLV_TYPE_ENCRYPTED_DATA, encrypted,
                          sizeof(encrypted), &encrypted_len) ||
      encrypted_len < crypto_aead_chacha20poly1305_ietf_ABYTES) {
    return ESP_ERR_INVALID_ARG;
  }

  uint8_t setup_key[32], plain[512], controller_id[64], controller_pk[32];
  uint8_t controller_sig[crypto_sign_BYTES], sign_key[32];
  size_t id_len = 0, pk_len = 0, sig_len = 0;
  unsigned long long plain_len = 0;
  hap_hkdf_sha512((const uint8_t *)"Pair-Setup-Encrypt-Salt", 23, srp_key,
                  srp_key_len, (const uint8_t *)"Pair-Setup-Encrypt-Info", 23,
                  setup_key, sizeof(setup_key));
  const uint8_t nonce_m5[12] = {0, 0, 0, 0, 'P', 'S', '-', 'M', 's', 'g', '0', '5'};
  if (crypto_aead_chacha20poly1305_ietf_decrypt(
          plain, &plain_len, NULL, encrypted, encrypted_len, NULL, 0,
          nonce_m5, setup_key) != 0 ||
      !tlv8_decode_concat(plain, (size_t)plain_len, TLV_TYPE_IDENTIFIER,
                          controller_id, sizeof(controller_id), &id_len) ||
      id_len == 0 ||
      !tlv8_decode_concat(plain, (size_t)plain_len, TLV_TYPE_PUBLIC_KEY,
                          controller_pk, sizeof(controller_pk), &pk_len) ||
      pk_len != sizeof(controller_pk) ||
      !tlv8_decode_concat(plain, (size_t)plain_len, TLV_TYPE_SIGNATURE,
                          controller_sig, sizeof(controller_sig), &sig_len) ||
      sig_len != sizeof(controller_sig)) {
    sodium_memzero(setup_key, sizeof(setup_key));
    return ESP_ERR_INVALID_STATE;
  }

  uint8_t signed_data[32 + 64 + 32];
  hap_hkdf_sha512((const uint8_t *)"Pair-Setup-Controller-Sign-Salt", 31,
                  srp_key, srp_key_len,
                  (const uint8_t *)"Pair-Setup-Controller-Sign-Info", 31,
                  sign_key, sizeof(sign_key));
  memcpy(signed_data, sign_key, 32);
  memcpy(signed_data + 32, controller_id, id_len);
  memcpy(signed_data + 32 + id_len, controller_pk, 32);
  if (crypto_sign_verify_detached(controller_sig, signed_data,
                                  32 + id_len + 32, controller_pk) != 0) {
    sodium_memzero(setup_key, sizeof(setup_key));
    return ESP_ERR_INVALID_STATE;
  }

  const char *own_id = hap_get_pairing_id();
  const size_t own_len = strlen(own_id);
  uint8_t own_sig[crypto_sign_BYTES];
  hap_hkdf_sha512((const uint8_t *)"Pair-Setup-Accessory-Sign-Salt", 30,
                  srp_key, srp_key_len,
                  (const uint8_t *)"Pair-Setup-Accessory-Sign-Info", 30,
                  sign_key, sizeof(sign_key));
  memcpy(signed_data, sign_key, 32);
  memcpy(signed_data + 32, own_id, own_len);
  memcpy(signed_data + 32 + own_len, session->device_public_key, 32);
  crypto_sign_detached(own_sig, NULL, signed_data, 32 + own_len + 32,
                       session->device_secret_key);

  tlv8_encoder_t inner;
  tlv8_encoder_init(&inner, plain, sizeof(plain));
  if (!tlv8_encode(&inner, TLV_TYPE_IDENTIFIER, (const uint8_t *)own_id,
                   own_len) ||
      !tlv8_encode(&inner, TLV_TYPE_PUBLIC_KEY,
                   session->device_public_key, 32) ||
      !tlv8_encode(&inner, TLV_TYPE_SIGNATURE, own_sig, sizeof(own_sig))) {
    sodium_memzero(setup_key, sizeof(setup_key));
    return ESP_ERR_INVALID_SIZE;
  }
  uint8_t reply[512];
  unsigned long long reply_len = 0;
  const uint8_t nonce_m6[12] = {0, 0, 0, 0, 'P', 'S', '-', 'M', 's', 'g', '0', '6'};
  if (crypto_aead_chacha20poly1305_ietf_encrypt(
          reply, &reply_len, plain, tlv8_encoder_size(&inner), NULL, 0, NULL,
          nonce_m6, setup_key) != 0) {
    sodium_memzero(setup_key, sizeof(setup_key));
    return ESP_FAIL;
  }
  sodium_memzero(setup_key, sizeof(setup_key));

  tlv8_encoder_t outer;
  tlv8_encoder_init(&outer, output, output_capacity);
  if (!tlv8_encode_byte(&outer, TLV_TYPE_STATE, PAIR_SETUP_M6) ||
      !tlv8_encode(&outer, TLV_TYPE_ENCRYPTED_DATA, reply,
                   (size_t)reply_len)) {
    return ESP_ERR_INVALID_SIZE;
  }
  esp_err_t err = ap2_pairings_add(controller_id, id_len, controller_pk,
                                    AP2_PERM_ADMIN);
  if (err != ESP_OK) return err;
  memcpy(session->controller_id, controller_id, id_len);
  session->controller_id_len = id_len;
  memcpy(session->controller_key, controller_pk, sizeof(controller_pk));
  session->controller_verified = true;
  session->pair_setup_state = PAIR_SETUP_M6;
  *output_len = tlv8_encoder_size(&outer);
  ESP_LOGI(TAG, "Pair-setup M5 accepted: first Home administrator stored");
  return ESP_OK;
}
