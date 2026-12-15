// SPDX-License-Identifier: MIT
// See licenses/CastFabric-MIT.txt.
#include "miplay_safety.h"
#include "miplay_wire.h"
#include "mbedtls/aes.h"
#include "mbedtls/md.h"
#include <string.h>

static void hex(const uint8_t *p, size_t n, char *out) {
  static const char chars[]="0123456789abcdef";
  for(size_t i=0;i<n;i++) {out[2*i]=chars[p[i]>>4];out[2*i+1]=chars[p[i]&15];}
  out[2*n]=0;
}
bool miplay_md_hex(int type,const uint8_t *data,size_t n,char *out) {
  uint8_t digest[64];
  const mbedtls_md_info_t *md=mbedtls_md_info_from_type((mbedtls_md_type_t)type);
  if(!md || mbedtls_md(md,data,n,digest)) return false;
  hex(digest,mbedtls_md_get_size(md),out);return true;
}
bool miplay_hmac_hex(int type,const uint8_t *key,size_t key_len,const uint8_t *data,size_t n,char *out) {
  uint8_t digest[64];
  const mbedtls_md_info_t *md=mbedtls_md_info_from_type((mbedtls_md_type_t)type);
  if(!md || mbedtls_md_hmac(md,key,key_len,data,n,digest)) return false;
  hex(digest,mbedtls_md_get_size(md),out);return true;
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
  if(!miplay_md_hex(MBEDTLS_MD_MD5,(const uint8_t *)material,n,digest)) return false;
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
  if(n) memmove(out+9,p,n);
  memset(out+9+n,0,padding);
  mbedtls_aes_context aes;mbedtls_aes_init(&aes);
  uint8_t iv[16];memcpy(iv,s->tx_iv,16);
  int err=mbedtls_aes_setkey_enc(&aes,s->key,128);
  if(!err) err=mbedtls_aes_crypt_cbc(&aes,MBEDTLS_AES_ENCRYPT,total,iv,out+9,out+9);
  mbedtls_aes_free(&aes);
  if(err) return 0;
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
    mbedtls_aes_context aes;mbedtls_aes_init(&aes);
    int err=mbedtls_aes_setkey_dec(&aes,s->key,128);
    if(!err) err=mbedtls_aes_crypt_cbc(&aes,MBEDTLS_AES_DECRYPT,n-9,iv,p+9,out);
    mbedtls_aes_free(&aes);
    if(err) continue;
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
  return miplay_hmac_hex(MBEDTLS_MD_SHA256,key,n,(const uint8_t *)challenge,strlen(challenge),out);
}
