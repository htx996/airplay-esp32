// SPDX-License-Identifier: MIT
// Reverse WFD handshake based on CastFabric's MIT-licensed protocol reference.
#include "miplay_wfd.h"
#include "miplay_wire.h"
#include "network_output.h"
#include "network_simple_decoder.h"

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define RTSP_LIMIT 4096
typedef struct {
  int rtsp,aux,media;
  miplay_cancel_fn cancelled;
  miplay_started_fn started;
  void *ctx;
  char peer[16],session[80],header[RTSP_LIMIT+1],body[RTSP_LIMIT+1];
  uint8_t packet[MIPLAY_MAX_RTP];
  size_t offset,left;
  bool notified;
} wfd_t;

static bool stop(wfd_t *s) {
  return s->cancelled(s->ctx)||network_output_cancelled(PLAYBACK_SOURCE_MIPLAY);
}
static bool send_all(wfd_t *s,int fd,const void *buf,size_t n) {
  const uint8_t *p=buf;
  while(n&&!stop(s)) {
    int k=send(fd,p,n,0);
    if(k<=0)return false;
    n-=(size_t)k;p+=k;
  }
  return n==0;
}
static bool read_until(wfd_t *s,int fd,void *buf,size_t n,int64_t deadline) {
  uint8_t *p=buf;
  while(n&&!stop(s)&&esp_timer_get_time()<deadline) {
    int k=recv(fd,p,n,0);
    if(k==0)return false;
    if(k<0) {
      if(errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR)continue;
      return false;
    }
    p+=k;n-=(size_t)k;
  }
  return n==0;
}
static bool read_exact(wfd_t *s,int fd,void *buf,size_t n) {
  return read_until(s,fd,buf,n,esp_timer_get_time()+4000000);
}
static int connect_peer(wfd_t *s,uint16_t port) {
  int fd=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
  if(fd<0)return -1;
  struct sockaddr_in addr={.sin_family=AF_INET,.sin_port=htons(port)};
  if(inet_pton(AF_INET,s->peer,&addr.sin_addr)!=1)goto fail;
  if(fcntl(fd,F_SETFL,O_NONBLOCK)<0)goto fail;
  int err=connect(fd,(struct sockaddr *)&addr,sizeof(addr));
  if(err<0&&errno!=EINPROGRESS)goto fail;
  if(err<0) {
    int64_t until=esp_timer_get_time()+3000000;
    bool connected=false;
    while(!stop(s)&&esp_timer_get_time()<until) {
      fd_set set;FD_ZERO(&set);FD_SET(fd,&set);
      struct timeval tv={.tv_usec=200000};
      int n=select(fd+1,NULL,&set,NULL,&tv);
      if(n<0)goto fail;
      if(n>0) {
        int soerr=0;socklen_t len=sizeof(soerr);
        if(getsockopt(fd,SOL_SOCKET,SO_ERROR,&soerr,&len)<0||soerr)goto fail;
        connected=true;break;
      }
    }
    if(!connected)goto fail;
  }
  if(fcntl(fd,F_SETFL,0)<0)goto fail;
  struct timeval tv={.tv_usec=500000};
  setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&tv,sizeof(tv));
  setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&tv,sizeof(tv));
  return fd;
fail:
  close(fd);return -1;
}

static bool field(const char *head,const char *key,char *out,size_t cap) {
  const char *p=strstr(head,"\r\n");
  size_t kn=strlen(key);bool found=false;
  while(p&&p[2]&&p[2]!='\r') {
    p+=2;const char *end=strstr(p,"\r\n");
    if(!end)return false;
    if((size_t)(end-p)>kn&&p[kn]==':'&&!strncasecmp(p,key,kn)) {
      if(found)return false;
      const char *v=p+kn+1;
      while(v<end&&(*v==' '||*v=='\t'))v++;
      size_t n=(size_t)(end-v);
      if(n>=cap)return false;
      memcpy(out,v,n);out[n]=0;found=true;
    }
    p=end;
  }
  return found;
}
static bool number(const char *s,unsigned limit,unsigned *n) {
  if(!*s)return false;
  unsigned v=0;
  for(;*s;s++) {
    if(*s<'0'||*s>'9'||v>(limit-(unsigned)(*s-'0'))/10)return false;
    v=v*10+(unsigned)(*s-'0');
  }
  if (v > limit) {
    return false;
  }
  *n = v;
  return true;
}
static bool message(wfd_t *s,unsigned *seq) {
  size_t n=0;
  int64_t deadline=esp_timer_get_time()+4000000;
  while(n<RTSP_LIMIT) {
    if(!read_until(s,s->rtsp,s->header+n,1,deadline))return false;
    n++;
    if(n>=4&&!memcmp(s->header+n-4,"\r\n\r\n",4))break;
  }
  if(n<4||memcmp(s->header+n-4,"\r\n\r\n",4))return false;
  s->header[n]=0;
  char v[40];unsigned body=0;
  if(!field(s->header,"CSeq",v,sizeof(v))||!number(v,65535,seq))return false;
  if(field(s->header,"Content-Length",v,sizeof(v))&&!number(v,RTSP_LIMIT,&body))return false;
  if(body&&!read_until(s,s->rtsp,s->body,body,deadline))return false;
  s->body[body]=0;return true;
}
static bool method(wfd_t *s,const char *name) {
  size_t n=strlen(name);return !strncmp(s->header,name,n)&&s->header[n]==' ';
}
static bool response(wfd_t *s,unsigned seq,const char *body) {
  char header[256];size_t n=body?strlen(body):0;
  int k=snprintf(header,sizeof(header),
      "RTSP/1.0 200 OK\r\nCSeq: %u\r\n%s%s%s%sContent-Length: %u\r\n\r\n",
      seq,s->session[0]?"Session: ":"",s->session,s->session[0]?"\r\n":"",
      n?"Content-Type: text/parameters\r\n":"",(unsigned)n);
  return k>0&&k<(int)sizeof(header)&&send_all(s,s->rtsp,header,k)&&
      (!n||send_all(s,s->rtsp,body,n));
}
static bool expect(wfd_t *s,const char *name,unsigned expected) {
  unsigned seq;
  return message(s,&seq)&&seq==expected&&
     (name?method(s,name):!strncmp(s->header,"RTSP/1.0 200 OK\r\n",17));
}
static bool handshake(wfd_t *s) {
  static const char options[]="OPTIONS * RTSP/1.0\r\nCSeq: 1\r\nRequire: org.wfa.wfd1.0\r\nlib_version: audio-speaker-mico-cloud 2.1.5091615\r\n\r\n";
  static const char capabilities[]="wfd_video_formats: none\r\nwfd_audio_codecs: AAC 00000001 00\r\nwfd_client_rtp_ports: RTP/AVP/TCP;interleaved mode=play\r\nwfd_tcp_enable: 1\r\n";
  char req[256];
  if(!expect(s,"OPTIONS",1)||!response(s,1,NULL)||
     !send_all(s,s->rtsp,options,sizeof(options)-1)||!expect(s,NULL,1)||
     !expect(s,"GET_PARAMETER",2)||!response(s,2,capabilities)||
     !expect(s,"SET_PARAMETER",3)||!strstr(s->body,"AAC")||
     !strstr(s->body,"RTP/AVP/TCP")||!response(s,3,NULL)||
     !expect(s,"SET_PARAMETER",4)||!strstr(s->body,"SETUP")||
     !response(s,4,NULL))return false;
  int n=snprintf(req,sizeof(req),"SETUP rtsp://%s/wfd1.0/streamid=0 RTSP/1.0\r\nCSeq: 2\r\nTransport: RTP/AVP/TCP;interleaved=0-1\r\n\r\n",s->peer);
  if(n<=0||n>=(int)sizeof(req)||!send_all(s,s->rtsp,req,n)||!expect(s,NULL,2)||
      !field(s->header,"Session",s->session,sizeof(s->session)))return false;
  char *semi=strchr(s->session,';');if(semi)*semi=0;
  if(!s->session[0]||strspn(s->session,"0123456789")!=strlen(s->session))return false;
  n=snprintf(req,sizeof(req),"PLAY rtsp://%s/wfd1.0/streamid=0 RTSP/1.0\r\nCSeq: 3\r\nSession: %s\r\n\r\n",s->peer,s->session);
  if(n<=0||n>=(int)sizeof(req)||!send_all(s,s->rtsp,req,n)||!expect(s,NULL,3))return false;
  unsigned seq;return message(s,&seq)&&method(s,"TIME_OFFSET")&&response(s,seq,NULL);
}
static int media_read(void *ctx,uint8_t *out,size_t capacity) {
  wfd_t *s=ctx;int64_t deadline=esp_timer_get_time()+15000000;
  while(!s->left&&!stop(s)&&(esp_timer_get_time()<deadline ||
        network_output_is_paused(PLAYBACK_SOURCE_MIPLAY))) {
    fd_set set;FD_ZERO(&set);FD_SET(s->rtsp,&set);FD_SET(s->media,&set);
    int max=s->rtsp>s->media?s->rtsp:s->media;
    struct timeval tv={.tv_usec=250000};
    int n=select(max+1,&set,NULL,NULL,&tv);
    if(n<0)return -1;
    if(n==0)continue;
    if(FD_ISSET(s->rtsp,&set)) {
      unsigned seq;
      if(!message(s,&seq))return -1;
      if(method(s,"TEARDOWN")) {response(s,seq,NULL);return 0;}
      if(!method(s,"VIDEO_LATENCY")&&
          (!(method(s,"OPTIONS")||method(s,"GET_PARAMETER")||method(s,"SET_PARAMETER"))||
           !response(s,seq,NULL)))return -1;
      deadline=esp_timer_get_time()+15000000;
    }
    if(FD_ISSET(s->media,&set)) {
      uint8_t h[4];
      if(!read_exact(s,s->media,h,4)||h[0]!=0x24)return -1;
      size_t len=((size_t)h[1]<<16)|((size_t)h[2]<<8)|h[3];
      if(len>sizeof(s->packet)||!read_exact(s,s->media,s->packet,len))return -1;
      const uint8_t *ts;size_t ts_len;
      if(!miplay_rtp_ts(s->packet,len,&ts,&ts_len))return -1;
      s->offset=(size_t)(ts-s->packet);s->left=ts_len;
    }
  }
  if(stop(s)||!s->left)return -1;
  size_t n=s->left<capacity?s->left:capacity;
  memcpy(out,s->packet+s->offset,n);s->offset+=n;s->left-=n;return (int)n;
}
static bool pcm_sink(void *ctx,const int32_t *pcm,size_t frames,uint32_t rate,unsigned bits) {
  wfd_t *s=ctx;
  if(!network_output_push(PLAYBACK_SOURCE_MIPLAY,pcm,frames,rate,bits))return false;
  if(!s->notified){s->notified=true;s->started(s->ctx);}
  return true;
}
bool miplay_wfd_run(const char *peer,uint16_t port,miplay_cancel_fn cancelled,
                    miplay_started_fn started,void *ctx) {
  wfd_t *s=heap_caps_calloc(1,sizeof(*s),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
  if(!s)return false;
  s->rtsp=s->aux=s->media=-1;
  s->cancelled=cancelled;s->started=started;s->ctx=ctx;
  if(strlen(peer)>=sizeof(s->peer)){free(s);return false;}
  strcpy(s->peer,peer);bool ok=false;
  if((s->rtsp=connect_peer(s,port))>=0&&(s->aux=connect_peer(s,port))>=0&&
     (s->media=connect_peer(s,port))>=0&&handshake(s))
    ok=network_simple_decode(NETWORK_CODEC_TS,media_read,s,pcm_sink,s);
  if(s->rtsp>=0)close(s->rtsp);
  if(s->aux>=0)close(s->aux);
  if(s->media>=0)close(s->media);
  free(s);return ok;
}
