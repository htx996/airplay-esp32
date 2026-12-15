// SPDX-License-Identifier: MIT
// See licenses/CastFabric-MIT.txt.
#include "miplay_safety.h"
#include "miplay_wire.h"
#include "psa/crypto.h"
#include <stdlib.h>
#include <string.h>

static void hex(const uint8_t *p, size_t n, char *out) {
  static const char chars[]="0123456789abcdef";
  for(size_t i=0;i<n;i++) {out[2*i]=chars[p[i]>>4];out[2*i+1]=chars[p[i]&15];}
  out[2*n]=0;
}
bool miplay_md_hex(psa_algorithm_t type, const uint8_t *data, size_t n, char *out) {
  uint8_t digest[64];
  size_t len = 0;
  if (psa_crypto_init() != PSA_SUCCESS ||
      psa_hash_compute(type, data, n, digest, sizeof(digest), &len) != PSA_SUCCESS) {
    return false;
  }
  hex(digest, len, out);
  return true;
}
bool miplay_hmac_hex(psa_algorithm_t type, const uint8_t *key, size_t key_len,
                     const uint8_t *data, size_t n, char *out) {
  uint8_t digest[64];
  size_t len = 0;
  if (psa_crypto_init() != PSA_SUCCESS) return false;
  psa_algorithm_t alg = PSA_ALG_HMAC(type);
  psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
  psa_set_key_type(&attr, PSA_KEY_TYPE_HMAC);
  psa_set_key_bits(&attr, key_len * 8);
  psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_MESSAGE);
  psa_set_key_algorithm(&attr, alg);
  mbedtls_svc_key_id_t id;
  psa_status_t status = psa_import_key(&attr, key, key_len, &id);
  psa_reset_key_attributes(&attr);
  if (status != PSA_SUCCESS) return false;
  status = psa_mac_compute(id, alg, data, n, digest, sizeof(digest), &len);
  psa_destroy_key(id);
  if (status != PSA_SUCCESS) return false;
  hex(digest, len, out);
  return true;
}

/* PSA's multipart CBC interface accepts an explicit IV and no padding.
 * SafetyData supplies its own zero padding and carries the final ciphertext
 * block forward independently in each direction. */
static bool cbc(bool encrypt, const uint8_t key[16], uint8_t iv[16],
                const uint8_t *input, size_t n, uint8_t *output) {
  if (!n || n % 16 || psa_crypto_init() != PSA_SUCCESS) return false;
  uint8_t next_iv[16], tail[16];
  if (!encrypt) memcpy(next_iv, input + n - 16, 16);
  psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
  psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
  psa_set_key_bits(&attr, 128);
  psa_set_key_usage_flags(&attr, encrypt ? PSA_KEY_USAGE_ENCRYPT : PSA_KEY_USAGE_DECRYPT);
  psa_set_key_algorithm(&attr, PSA_ALG_CBC_NO_PADDING);
  mbedtls_svc_key_id_t id;
  psa_status_t status = psa_import_key(&attr, key, 16, &id);
  psa_reset_key_attributes(&attr);
  if (status != PSA_SUCCESS) return false;
  psa_cipher_operation_t op = PSA_CIPHER_OPERATION_INIT;
  size_t used = 0, last = 0;
  status = encrypt ? psa_cipher_encrypt_setup(&op, id, PSA_ALG_CBC_NO_PADDING) :
                     psa_cipher_decrypt_setup(&op, id, PSA_ALG_CBC_NO_PADDING);
  if (status == PSA_SUCCESS) status = psa_cipher_set_iv(&op, iv, 16);
  if (status == PSA_SUCCESS) status = psa_cipher_update(&op, input, n, output, n, &used);
  if (status == PSA_SUCCESS) status = psa_cipher_finish(&op, tail, sizeof(tail), &last);
  psa_cipher_abort(&op);
  psa_destroy_key(id);
  if (status != PSA_SUCCESS || used > n || last > n - used || used + last != n) return false;
  if (last) memcpy(output + used, tail, last);
  if (encrypt) memcpy(next_iv, output + n - 16, 16);
  memcpy(iv, next_iv, 16);
  return true;
}
bool miplay_secure_equal(const void *a,const void *b,size_t n) {
  const uint8_t *p=a,*q=b;uint8_t diff=0;
  for(size_t i=0;i<n;i++) diff|=p[i]^q[i];
  return diff==0;
}
bool miplay_safety_init(miplay_safety_t *s,const char *endpoint_text) {
  char material[96], digest[33];
  size_t n=strlen(endpoint_text);
  if(n>=sizeof(material)) return false;
  memset(s,0,sizeof(*s));
  for(size_t i=0;i<n;i++) material[i]=endpoint_text[i]>='0'&&endpoint_text[i]<='9'?
      (char)('a'+endpoint_text[i]-'0'):endpoint_text[i];
  if(!miplay_md_hex(PSA_ALG_MD5,(const uint8_t *)material,n,digest)) return false;
  memcpy(s->key,digest,32);memcpy(s->tx_iv,s->key,16);
  memcpy(s->rx_iv,s->key+16,16);return true;
}
size_t miplay_envelope(const char *tag,const char *json,uint8_t *out,size_t cap) {
  size_t n=strlen(json);
  if(strlen(tag)!=3 || cap<9 || n>cap-9 || n>UINT32_MAX) return 0;
  out[0]=3;memcpy(out+1,tag,3);out[4]=30;
  out[5]=n>>24;out[6]=n>>16;out[7]=n>>8;out[8]=n;
  memcpy(out+9,json,n);return n+9;
}
bool miplay_envelope_payload(const uint8_t *p,size_t n,const char *tag,const uint8_t **payload,size_t *len) {
  if(n<9 || p[0]!=3 || p[4]!=30 || memcmp(p+1,tag,3)) return false;
  uint32_t count=((uint32_t)p[5]<<24)|((uint32_t)p[6]<<16)|((uint32_t)p[7]<<8)|p[8];
  if(count!=n-9) return false;
  *payload=p+9;*len=count;return true;
}
size_t miplay_safety_wrap(miplay_safety_t *s,const uint8_t *p,size_t n,uint8_t *out,size_t cap) {
  if(n>MIPLAY_MAX_CONTROL-25) return 0;
  size_t padding=16-n%16,total=n+padding;
  if(cap<9+total) return 0;
  uint8_t *padded = calloc(1, total);
  if (!padded) return 0;
  if (n) memcpy(padded, p, n);
  uint8_t iv[16];memcpy(iv,s->tx_iv,16);
  bool ok = cbc(true, s->key, iv, padded, total, out + 9);
  free(padded);
  if (!ok) return 0;
  memcpy(s->tx_iv,iv,16);
  uint32_t crc=miplay_crc32_mpeg(out+9,total);
  out[0]=0;out[1]=7;out[2]=1;out[3]=0xe0;out[4]=padding;
  out[5]=crc;out[6]=crc>>8;out[7]=crc>>16;out[8]=crc>>24;
  return total+9;
}
bool miplay_safety_unwrap(miplay_safety_t *s,const uint8_t *p,size_t n,uint8_t *out,size_t cap,size_t *length,const char *tag) {
  if(n<25 || p[0] || p[1]!=7 || p[2]!=1 || p[3]!=0xe0 || !p[4] || p[4]>16 ||
      (n-9)%16 || n-9>cap) return false;
  uint32_t crc=(uint32_t)p[5]|((uint32_t)p[6]<<8)|((uint32_t)p[7]<<16)|((uint32_t)p[8]<<24);
  if(miplay_crc32_mpeg(p+9,n-9)!=crc) return false;
  for(unsigned trial=0;trial<(s->rx_selected?1U:2U);trial++) {
    uint8_t iv[16];memcpy(iv,trial?s->key:s->rx_iv,16);
    if (!cbc(false, s->key, iv, p + 9, n - 9, out)) continue;
    size_t plain=n-9-p[4];bool valid=true;
    for(size_t i=plain;i<n-9;i++) if(out[i]) valid=false;
    const uint8_t *body;size_t len;
    if(tag && !miplay_envelope_payload(out,plain,tag,&body,&len)) valid=false;
    if(!valid) continue;
    memcpy(s->rx_iv,iv,16);s->rx_selected=true;*length=plain;return true;
  }
  return false;
}
static unsigned unhex(uint8_t c) {return c<='9'?c-'0':c-'a'+10;}
bool miplay_safety_digest(const miplay_safety_t *s,const char *challenge,unsigned mode,char out[65]) {
  uint8_t binary[16];const uint8_t *key=s->key;size_t n=32;
  if(mode==1) n=16;
  else if(mode==2) {
    for(unsigned i=0;i<16;i++) binary[i]=(unhex(key[2*i])<<4)|unhex(key[2*i+1]);
    key=binary;n=16;
  } else if(mode!=0) return false;
  return miplay_hmac_hex(PSA_ALG_SHA_256,key,n,(const uint8_t *)challenge,strlen(challenge),out);
}

bool miplay_safety_selftest(void) {
  miplay_safety_t tx, rx;
  char legacy_key[33], digest[65];
  const char *endpoint = "192.168.10.78899192.168.10.2043720";
  if (!miplay_safety_init(&tx, endpoint) ||
      !miplay_secure_equal(tx.key, "a565e5251cce7d9995e34b18bb656c33", 32) ||
      !miplay_md_hex(PSA_ALG_MD5, (const uint8_t *)"0.0.0.0", 7, legacy_key) ||
      !miplay_hmac_hex(PSA_ALG_SHA_1, (const uint8_t *)legacy_key, 32,
                       (const uint8_t *)"123456789012345", 15, digest) ||
      strcmp(digest, "3bc94de4f054fc1c5bfcc839ec4c66774bf8d3bc") ||
      !miplay_safety_digest(&tx, "0123456789abcdef0123456789abcdef", 0, digest) ||
      strcmp(digest, "e9f63431173d3bbd15f80fc1ff79c6a0cfca6b5d06236bafc5168b457678e63a")) return false;
  rx = tx;
  memcpy(rx.rx_iv, tx.tx_iv, 16);
  rx.rx_selected = true;
  static const uint8_t expected[][16] = {
      {0xd5,0xd6,0x0c,0x61,0x0f,0x6f,0x6b,0x05,0x58,0x8c,0x27,0x5c,0x85,0x72,0x69,0x05},
      {0x7b,0xd9,0x6c,0xbc,0x61,0x36,0x56,0x86,0xb4,0xf0,0x5e,0x28,0x1d,0xb0,0xf3,0x7b},
  };
  const char *messages[] = {"first", "second", ""};
  uint8_t wire[48], plain[32];
  size_t n;
  for (unsigned i = 0; i < 3; ++i) {
    size_t len = strlen(messages[i]);
    size_t w = miplay_safety_wrap(&tx, (const uint8_t *)messages[i], len, wire, sizeof(wire));
    if (w != 25 || (i < 2 && memcmp(wire + 9, expected[i], 16))) return false;
    if (!miplay_safety_unwrap(&rx, wire, w, plain, sizeof(plain), &n, NULL) ||
        n != len || memcmp(plain, messages[i], len)) return false;
  }
  wire[24] ^= 1;
  return !miplay_safety_unwrap(&rx, wire, 25, plain, sizeof(plain), &n, NULL);
}
