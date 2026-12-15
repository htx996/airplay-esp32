// SPDX-License-Identifier: MIT
// MiPlay wire interoperability based on CastFabric, licenses/CastFabric-MIT.txt.
#include "miplay_receiver.h"
#include "miplay_safety.h"
#include "miplay_wire.h"
#include "miplay_wfd.h"
#include "network_output.h"
#include "playback_control.h"
#include "playback_events.h"
#include "settings.h"
#include "wifi.h"

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "mdns.h"
#include "base64.h"
#include "psa/crypto.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define CONTROL_PORT 8899
static const char *TAG="miplay";
static bool started;
static SemaphoreHandle_t client_slots, media_slot;
typedef struct {
  int fd;
  char peer[16],local[16],challenge[16],name[65];
  uint16_t port;
  int volume;
  bool auth,version_seen,source_set,opened,cancel,media_running,media_started,notified;
  bool owns_media_slot;
  miplay_safety_t safety;
  uint8_t input[MIPLAY_MAX_CONTROL+1],plain[MIPLAY_MAX_CONTROL+1],tx[MIPLAY_MAX_CONTROL+1];
} session_t;

static bool cancelled(void *ctx) {
  session_t *s=ctx;
  return __atomic_load_n(&s->cancel,__ATOMIC_ACQUIRE)||!wifi_is_connected();
}
static void first_pcm(void *ctx) {
  session_t *s=ctx;
  __atomic_store_n(&s->media_started,true,__ATOMIC_RELEASE);
}
static void media_worker(void *ctx) {
  session_t *s=ctx;
  bool ok=miplay_wfd_run(s->peer,s->port,cancelled,first_pcm,s);
  network_output_finish(PLAYBACK_SOURCE_MIPLAY,ok);
  __atomic_store_n(&s->media_running,false,__ATOMIC_RELEASE);
  vTaskDelete(NULL);
}
static bool read_exact(session_t *s,void *buf,size_t n) {
  uint8_t *p=buf;
  int64_t until=esp_timer_get_time()+4000000;
  while(n&&!cancelled(s)&&esp_timer_get_time()<until) {
    int k=recv(s->fd,p,n,0);
    if(k==0)return false;
    if(k<0) {
      if(errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR)continue;
      return false;
    }
    p+=k;n-=(size_t)k;
  }
  return n==0;
}
static bool send_all(session_t *s,const void *buf,size_t n) {
  const uint8_t *p=buf;
  while(n&&!cancelled(s)) {
    int k=send(s->fd,p,n,0);
    if(k<=0)return false;
    p+=k;n-=(size_t)k;
  }
  return n==0;
}
static bool command(session_t *s,uint16_t cmd,uint16_t seq,const uint8_t *data,size_t n,bool secure) {
  if(secure) {
    n=miplay_safety_wrap(&s->safety,data,n,s->tx,sizeof(s->tx));
    if(!n)return false;
    data=s->tx;
  }
  uint8_t h[MIPLAY_HEADER];
  return n<=MIPLAY_MAX_CONTROL&&miplay_frame_header(h,cmd,seq,(uint32_t)n)&&
      send_all(s,h,sizeof(h))&&(!n||send_all(s,data,n));
}
static bool reply(session_t *s,uint16_t cmd,uint16_t seq,const void *data,size_t n) {
  return command(s,cmd,seq,data,n,s->safety.negotiated);
}
static bool scalar(session_t *s,uint16_t cmd,uint16_t seq,uint32_t v) {
  uint8_t p[5]={0,v>>24,v>>16,v>>8,v};
  return reply(s,cmd,seq,p,sizeof(p));
}
static bool notify(session_t *s,const char *label,uint8_t value,uint16_t seq) {
  uint8_t p[64];size_t n=strlen(label);
  if(n>60)return false;
  p[0]=n;memcpy(p+1,label,n);p[n+1]=3;p[n+2]=value;
  return reply(s,0x22,seq,p,n+3);
}
static bool device_info(session_t *s,uint16_t seq) {
  const char *keys[]={"name","model","support","mirrorMode"};
  const char *values[]={s->name,"esp32.audio","audio","2"};
  uint8_t p[300];size_t n=3;
  for(unsigned i=0;i<4;i++) {
    size_t k=strlen(keys[i]),v=strlen(values[i]);
    if(n+4+k+v>sizeof(p))return false;
    p[n++]=k;memcpy(p+n,keys[i],k);n+=k;p[n++]=12;
    p[n++]=v>>8;p[n++]=v;memcpy(p+n,values[i],v);n+=v;
  }
  size_t size=n-3;p[0]=size>>16;p[1]=size>>8;p[2]=size;
  return reply(s,0x1f,seq,p,n);
}
static bool mask(cJSON *obj,const char *key,unsigned required) {
  const cJSON *v=cJSON_GetObjectItemCaseSensitive(obj,key);
  unsigned long m=0;
  if(cJSON_IsString(v)) {
    char *end; m=strtoul(v->valuestring,&end,10);
    if(!*v->valuestring||*end)return false;
  } else if(cJSON_IsNumber(v)&&v->valuedouble>=0&&v->valuedouble<=4294967295.0) {
    m=(unsigned long)v->valuedouble;
    if((double)m!=v->valuedouble)return false;
  } else return false;
  return (m&required)==required;
}
static cJSON *parse_envelope(const uint8_t *p,size_t n,const char *tag) {
  const uint8_t *data;size_t len;
  if(!miplay_envelope_payload(p,n,tag,&data,&len))return NULL;
  return cJSON_ParseWithLength((const char *)data,len);
}
static bool safety_ack(session_t *s,const char *challenge,unsigned mode,uint16_t seq) {
  char digest[65],json[128];uint8_t p[160];
  if(!miplay_safety_digest(&s->safety,challenge,mode,digest))return false;
  snprintf(json,sizeof(json),"{\"result\":\"0\",\"authMsgAck\":\"%s\"}",digest);
  size_t n=miplay_envelope("ack",json,p,sizeof(p));
  return n&&command(s,0x1403,seq,p,n,true);
}
static bool safety_info(session_t *s,miplay_frame_t f) {
  if(!s->auth||s->safety.negotiated||s->opened)return false;
  cJSON *j=parse_envelope(s->input,f.size,"cmd");
  bool valid=j&&mask(j,"authKeyTypes",1)&&mask(j,"authAlgorithmTypes",4)&&
      mask(j,"integrityTypes",1)&&mask(j,"aesKeyTypes",1)&&mask(j,"aesIvTypes",2);
  cJSON_Delete(j);if(!valid)return false;
  struct sockaddr_in peer,local;socklen_t plen=sizeof(peer),llen=sizeof(local);
  if(getpeername(s->fd,(struct sockaddr *)&peer,&plen)||
     getsockname(s->fd,(struct sockaddr *)&local,&llen))return false;
  char endpoints[64],random[32];
  snprintf(endpoints,sizeof(endpoints),"%s%u%s%u",s->local,(unsigned)ntohs(local.sin_port),
           s->peer,(unsigned)ntohs(peer.sin_port));
  if(!miplay_safety_init(&s->safety,endpoints))return false;
  esp_fill_random(random,sizeof(random));
  if(!miplay_md_hex(PSA_ALG_MD5,(const uint8_t *)random,sizeof(random),s->safety.local_challenge))return false;
  uint8_t p[256];
  size_t n=miplay_envelope("ack","{\"result\":\"0\",\"authKeyType\":\"1\",\"authAlgorithmType\":\"4\",\"integrityType\":\"1\",\"aesKeyType\":\"1\",\"aesIvType\":\"2\"}",p,sizeof(p));
  if(!n||!command(s,0x1401,f.sequence,p,n,false))return false;
  char json[80];snprintf(json,sizeof(json),"{\"authMsg\":\"%s\"}",s->safety.local_challenge);
  n=miplay_envelope("cmd",json,p,sizeof(p));s->safety.negotiated=true;
  return n&&command(s,0x1402,0,p,n,true);
}
static bool safety_auth(session_t *s,miplay_frame_t f) {
  if(!s->safety.negotiated)return false;
  bool ack=f.command==0x1403;size_t n;
  if(!miplay_safety_unwrap(&s->safety,s->input,f.size,s->plain,sizeof(s->plain),&n,ack?"ack":"cmd"))return false;
  cJSON *j=parse_envelope(s->plain,n,ack?"ack":"cmd");if(!j)return false;
  bool ok=false;
  if(!ack&&!s->safety.peer_verified) {
    const cJSON *v=cJSON_GetObjectItemCaseSensitive(j,"authMsg");
    if(cJSON_IsString(v)&&strlen(v->valuestring)==32) {
      memcpy(s->safety.peer_challenge,v->valuestring,33);s->safety.peer_seq=f.sequence;
      ok=safety_ack(s,s->safety.peer_challenge,s->safety.auth_mode,f.sequence);
      s->safety.peer_verified=ok;
    }
  } else if(ack&&!s->safety.local_verified&&f.sequence==0) {
    const cJSON *v=cJSON_GetObjectItemCaseSensitive(j,"authMsgAck");
    const cJSON *result=cJSON_GetObjectItemCaseSensitive(j,"result");
    if(cJSON_IsString(v)&&strlen(v->valuestring)==64&&cJSON_IsString(result)&&
        (!strcmp(result->valuestring,"0")||!strcmp(result->valuestring,"1"))) {
      char provided[65],digest[65];memcpy(provided,v->valuestring,65);
      for(unsigned i=0;i<64;i++)if(provided[i]>='A'&&provided[i]<='F')provided[i]+='a'-'A';
      for(unsigned mode=0;mode<3;mode++)if(miplay_safety_digest(&s->safety,s->safety.local_challenge,mode,digest)&&
           miplay_secure_equal(provided,digest,64)) {
        s->safety.auth_mode=mode;s->safety.local_verified=true;ok=true;
        if(mode&&s->safety.peer_verified)ok=safety_ack(s,s->safety.peer_challenge,mode,s->safety.peer_seq);
        break;
      }
    }
  }
  cJSON_Delete(j);return ok;
}
static bool open_media(session_t *s,const uint8_t *data,size_t n) {
  if(s->opened||!n||n>=160||(!s->source_set&&!s->safety.negotiated))return false;
  if(data[n-1]==0)n--;
  else if(!s->safety.negotiated)return false;
  if(memchr(data,0,n))return false;
  char text[160];memcpy(text,data,n);text[n]=0;
  if(strncmp(text,"wfd://",6))return false;
  char *colon=strchr(text+6,':');if(!colon)return false;
  *colon=0;
  if(strcmp(text+6,s->peer))return false; // Only connect back to the actual control peer.
  char *end;unsigned long port=strtoul(colon+1,&end,10);
  if(end==colon+1||!port||port>65535)return false;
  if(strcmp(end,"?mirrorMode=2") &&
      !(s->safety.negotiated && s->safety.local_verified && s->safety.peer_verified &&
        !strcmp(end,"?mirrorMode=1")))return false;
  // Multiple control probes are harmless, but only one media session owns
  // the MiPlay sink. Keep the slot until its control task has fully retired.
  if(xSemaphoreTake(media_slot,0)!=pdTRUE)return false;
  if(!network_output_claim(PLAYBACK_SOURCE_MIPLAY)) {
    xSemaphoreGive(media_slot);
    return false;
  }
  s->owns_media_slot=true;
  s->port=(uint16_t)port;s->opened=true;
  playback_control_set_volume_percent(s->volume);
  __atomic_store_n(&s->media_running,true,__ATOMIC_RELEASE);
  if(xTaskCreate(media_worker,"miplay_wfd",8192,s,5,NULL)!=pdPASS) {
    network_output_finish(PLAYBACK_SOURCE_MIPLAY,false);
    __atomic_store_n(&s->media_running,false,__ATOMIC_RELEASE);
    return false;
  }
  return true;
}
static void metadata(const uint8_t *data,size_t len) {
  cJSON *j=cJSON_ParseWithLength((const char *)data,len);
  if(!j)return;
  playback_event_data_t d={0};
  const cJSON *title=cJSON_GetObjectItemCaseSensitive(j,"title");
  const cJSON *artist=cJSON_GetObjectItemCaseSensitive(j,"artist");
  const cJSON *album=cJSON_GetObjectItemCaseSensitive(j,"album");
  if(cJSON_IsString(title))snprintf(d.metadata.title,sizeof(d.metadata.title),"%s",title->valuestring);
  if(cJSON_IsString(artist))snprintf(d.metadata.artist,sizeof(d.metadata.artist),"%s",artist->valuestring);
  if(cJSON_IsString(album))snprintf(d.metadata.album,sizeof(d.metadata.album),"%s",album->valuestring);
  if(d.metadata.title[0]||d.metadata.artist[0]||d.metadata.album[0])
    playback_events_emit(PLAYBACK_SOURCE_MIPLAY,PLAYBACK_EVENT_METADATA,&d);
  cJSON_Delete(j);
}
static bool process(session_t *s,miplay_frame_t f) {
  const uint8_t *p=s->input;size_t n=f.size;
  if(f.command==0x36&&!s->safety.negotiated&&!s->opened) {
    if(s->version_seen || !n || n>128 || p[n-1]!=0 || memchr(p,0,n-1))return false;
    s->version_seen=true;
    const char version[]="2.1.5091615";
    return command(s,0x37,f.sequence,(const uint8_t *)version,sizeof(version),false);
  }
  if(f.command==0x29&&!s->auth) {
    char key[33],digest[41];
    s->auth=f.sequence==0&&n==40&&miplay_md_hex(PSA_ALG_MD5,(const uint8_t *)"0.0.0.0",7,key)&&
        miplay_hmac_hex(PSA_ALG_SHA_1,(const uint8_t *)key,32,(const uint8_t *)s->challenge,strlen(s->challenge),digest)&&
        miplay_secure_equal(p,digest,40);
    return s->auth;
  }
  if(!s->auth)return false;
  if(f.command==0x1400)return safety_info(s,f);
  if(f.command==0x1402||f.command==0x1403)return safety_auth(s,f);
  if(s->safety.negotiated) {
    if(!s->safety.local_verified||!s->safety.peer_verified||
        !miplay_safety_unwrap(&s->safety,p,n,s->plain,sizeof(s->plain),&n,NULL))return false;
    p=s->plain;
  }
  switch(f.command) {
  case 0x1e:return !n&&device_info(s,f.sequence);
  case 0x34:return !n&&scalar(s,0x35,f.sequence,2);
  case 0x0e:
    if(s->opened&&!network_output_cancelled(PLAYBACK_SOURCE_MIPLAY))
      s->volume=playback_control_get_level_percent();
    return !n&&scalar(s,0x0f,f.sequence,s->volume);
  case 0x1c:return !n&&scalar(s,0x1d,f.sequence,
      __atomic_load_n(&s->media_started,__ATOMIC_ACQUIRE)&&
      !network_output_is_paused(PLAYBACK_SOURCE_MIPLAY)?2:3);
  case 0x10:return !n&&scalar(s,0x11,f.sequence,network_output_position_secs(PLAYBACK_SOURCE_MIPLAY));
  case 0x14:return !n&&reply(s,0x15,f.sequence,NULL,0);
  case 0x1a:return !n&&reply(s,0x1b,f.sequence,NULL,0);
  case 0x58:return reply(s,0x59,f.sequence,NULL,0);
  case 0x416:return true;
  case 0x40:s->source_set=true;return reply(s,0x41,f.sequence,NULL,0);
  case 0x00:return open_media(s,p,n);
  case 0x0c: {
    if(n!=4||p[0]||p[1]||p[2]||p[3]>100)return false;
    s->volume=p[3];
    if(s->opened&&!network_output_cancelled(PLAYBACK_SOURCE_MIPLAY))playback_control_set_volume_percent(s->volume);
    return reply(s,0x0d,f.sequence,NULL,0);
  }
  case 0x12:
    if(s->opened&&!network_output_cancelled(PLAYBACK_SOURCE_MIPLAY))metadata(p,n);
    return reply(s,0x13,f.sequence,NULL,0);
  case 0x04:
    if(s->opened)network_output_pause(PLAYBACK_SOURCE_MIPLAY,true);
    return reply(s,0x05,f.sequence,NULL,0);
  case 0x06:
    if(s->opened)network_output_pause(PLAYBACK_SOURCE_MIPLAY,false);
    return reply(s,0x07,f.sequence,NULL,0);
  case 0x02:return false;
  default:ESP_LOGW(TAG,"Unsupported control command 0x%04x",f.command);return false;
  }
}
static void serve(int fd,const struct sockaddr_in *peer,const char *local) {
  session_t *s=heap_caps_calloc(1,sizeof(*s),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
  if(!s){close(fd);return;}
  s->fd=fd;s->volume=playback_control_get_level_percent();
  if(!inet_ntop(AF_INET,&peer->sin_addr,s->peer,sizeof(s->peer))){free(s);close(fd);return;}
  strcpy(s->local,local);settings_get_device_name(s->name,sizeof(s->name));
  snprintf(s->challenge,sizeof(s->challenge),"%09u%06u",(unsigned)(esp_random()%900000000+100000000),(unsigned)(esp_random()%1000000));
  struct timeval tv={.tv_usec=500000};
  setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&tv,sizeof(tv));
  setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&tv,sizeof(tv));
  int64_t deadline=esp_timer_get_time()+20000000;
  if(!command(s,0x28,0,(const uint8_t *)s->challenge,strlen(s->challenge),false))goto done;
  while(!cancelled(s)) {
    if(s->opened&&!__atomic_load_n(&s->media_running,__ATOMIC_ACQUIRE))break;
    if(!s->opened&&esp_timer_get_time()>deadline)break;
    if(s->opened&&network_output_cancelled(PLAYBACK_SOURCE_MIPLAY))break;
    if(!s->notified&&__atomic_load_n(&s->media_started,__ATOMIC_ACQUIRE)) {
      s->notified=true;
      if(!notify(s,"first-audiopcm",1,1)||!notify(s,"state",2,2))break;
    }
    fd_set set;FD_ZERO(&set);FD_SET(fd,&set);
    struct timeval timeout={.tv_usec=250000};
    int ready=select(fd+1,&set,NULL,NULL,&timeout);
    if(ready<0)break;
    if(!ready)continue;
    uint8_t h[MIPLAY_HEADER];miplay_frame_t f;
    if(!read_exact(s,h,sizeof(h))||!miplay_frame_parse(h,sizeof(h),&f)||
       (f.size&&!read_exact(s,s->input,f.size)))break;
    s->input[f.size]=0;
    if(!process(s,f))break;
  }
done:
  __atomic_store_n(&s->cancel,true,__ATOMIC_RELEASE);
  if(s->opened)network_output_cancel(PLAYBACK_SOURCE_MIPLAY);
  shutdown(fd,SHUT_RDWR);close(fd);
  while(__atomic_load_n(&s->media_running,__ATOMIC_ACQUIRE))vTaskDelay(pdMS_TO_TICKS(50));
  if(s->owns_media_slot)xSemaphoreGive(media_slot);
  free(s);
}

typedef struct {
  int fd;
  struct sockaddr_in peer;
  char local[16];
} control_client_t;

static void control_task(void *arg) {
  control_client_t client=*(control_client_t *)arg;
  free(arg);
  serve(client.fd,&client.peer,client.local);
  xSemaphoreGive(client_slots);
  vTaskDelete(NULL);
}

static void accept_control(int fd,const struct sockaddr_in *peer,const char *ip) {
  if(xSemaphoreTake(client_slots,0)!=pdTRUE) {close(fd);return;}
  control_client_t *client=malloc(sizeof(*client));
  if(client) {
    client->fd=fd;client->peer=*peer;strcpy(client->local,ip);
    if(xTaskCreate(control_task,"miplay_session",8192,client,4,NULL)==pdPASS)return;
    free(client);
  }
  close(fd);
  xSemaphoreGive(client_slots);
}

static bool advertise(void) {
  uint8_t mac[6],uuid[16]={0x3e,0xbc,0x43,0x80,0x5c,0x63,0x4e,0x8f,0x9a,0x02};
  if(esp_read_mac(mac,ESP_MAC_WIFI_STA)!=ESP_OK)return false;
  memcpy(uuid+10,mac,6);
  uint8_t hash[32];
  size_t hash_len = 0;
  if (psa_crypto_init() != PSA_SUCCESS ||
      psa_hash_compute(PSA_ALG_SHA_256, uuid, sizeof(uuid), hash,
                       sizeof(hash), &hash_len) != PSA_SUCCESS ||
      hash_len != sizeof(hash)) return false;
  char id[40],json[80],name[65],id_hash[8],app_data[180];
  snprintf(id,sizeof(id),"3ebc4380-5c63-4e8f-9a02-%02x%02x%02x%02x%02x%02x",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
  int n=snprintf(json,sizeof(json),"{\"mico\":{\"device_id\":\"%s\"}}",id);
  if(n<=0||n>=(int)sizeof(json))return false;
  uint8_t raw[128]={0x81,0,(uint8_t)(25+n),0x04,0x83,CONTROL_PORT>>8,CONTROL_PORT&255};
  memcpy(raw+7,hash,6);raw[7]=(raw[7]&0xfc)|2;
  memcpy(raw+28,json,n);
  int size = base64_encode(hash, 3, id_hash, sizeof(id_hash) - 1);
  if (size < 0 || size >= (int)sizeof(id_hash)) return false;
  id_hash[size] = 0;
  size = base64_encode(raw, 28 + (size_t)n, app_data, sizeof(app_data) - 1);
  if (size < 0 || size >= (int)sizeof(app_data)) return false;
  app_data[size] = 0;
  settings_get_device_name(name,sizeof(name));
  mdns_txt_item_t txt[]={{"name",name},{"version","65545"},{"apps","[5]"},{"appsData",app_data},
       {"dev","4"},{"sec","2"},{"flags","Ag=="},{"idHash",id_hash},{"commonData","0"}};
  return mdns_service_add(name,"_mi-connect","_udp",56666,txt,sizeof(txt)/sizeof(txt[0]))==ESP_OK;
}
static void listen_task(void *ctx) {
  (void)ctx;
  for(;;) {
    char ip[16];
    if(!wifi_is_connected()||wifi_get_ip_str(ip,sizeof(ip))!=ESP_OK) {
      vTaskDelay(pdMS_TO_TICKS(1000));continue;
    }
    int fd=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    if(fd<0){vTaskDelay(pdMS_TO_TICKS(1000));continue;}
    int yes=1;setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof(yes));
    struct sockaddr_in addr={.sin_family=AF_INET,.sin_port=htons(CONTROL_PORT)};
    bool advertised=false;
    if(inet_pton(AF_INET,ip,&addr.sin_addr)==1&&
        bind(fd,(struct sockaddr *)&addr,sizeof(addr))==0&&listen(fd,1)==0) {
      advertised=advertise();
      if(advertised)ESP_LOGI(TAG,"Experimental MiPlay control listening on %d",CONTROL_PORT);
      while(advertised&&wifi_is_connected()) {
        char current[16];if(wifi_get_ip_str(current,sizeof(current))!=ESP_OK||strcmp(current,ip))break;
        fd_set set;FD_ZERO(&set);FD_SET(fd,&set);struct timeval tv={.tv_sec=1};
        int n=select(fd+1,&set,NULL,NULL,&tv);if(n<0)break;if(!n)continue;
        struct sockaddr_in peer;socklen_t len=sizeof(peer);
        int client=accept(fd,(struct sockaddr *)&peer,&len);
        if(client>=0) {
          uint32_t a=ntohl(peer.sin_addr.s_addr);
          if((a>>24)==10||(a>>20)==0xac1||(a>>16)==0xc0a8)accept_control(client,&peer,ip);
          else close(client);
        }
      }
    }
    if(advertised)mdns_service_remove("_mi-connect","_udp");
    close(fd);vTaskDelay(pdMS_TO_TICKS(1000));
  }
}
esp_err_t miplay_receiver_start(void) {
  if(started)return ESP_OK;
  if(!miplay_safety_selftest()) {
    ESP_LOGE(TAG,"MiPlay PSA cryptographic self-test failed; receiver not advertised");
    return ESP_FAIL;
  }
  ESP_LOGI(TAG,"MiPlay PSA cryptographic self-test passed");
  if(network_output_init()!=ESP_OK)return ESP_ERR_NO_MEM;
  client_slots=xSemaphoreCreateCounting(3,3);
  media_slot=xSemaphoreCreateMutex();
  if(!client_slots||!media_slot||
     xTaskCreate(listen_task,"miplay_ctrl",4096,NULL,4,NULL)!=pdPASS) {
    if(client_slots)vSemaphoreDelete(client_slots);
    if(media_slot)vSemaphoreDelete(media_slot);
    client_slots=media_slot=NULL;
    return ESP_ERR_NO_MEM;
  }
  started=true;return ESP_OK;
}
