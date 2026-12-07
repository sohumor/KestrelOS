#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../libweb/ws.h"

static int checks, failures;
#define CHECK(x,n) do{checks++; if(!(x)){failures++; printf("FAIL %s\n",n);}}while(0)

struct mock { unsigned char in[65536]; unsigned long ilen,ipos; unsigned char out[65536]; unsigned long olen; };
static int mread(void *u,void *b,int n){struct mock*m=u;unsigned long a=m->ilen-m->ipos;if(!a)return WS_E_WOULDBLOCK;if((unsigned long)n>a)n=(int)a;memcpy(b,m->in+m->ipos,n);m->ipos+=n;return n;}
static int mwrite(void *u,const void*b,int n){struct mock*m=u;if(m->olen+n>sizeof(m->out))return WS_E_SEND;memcpy(m->out+m->olen,b,n);m->olen+=n;return n;}
static int mtime(void*u,int ms){(void)u;(void)ms;return 0;}
static void mclose(void*u){(void)u;}
static int rnd(void*u,unsigned char*out,unsigned long n){unsigned long i;(void)u;for(i=0;i<n;i++)out[i]=(unsigned char)(i*17+3);return 0;}
static int mopen(void*u,const char*h,int p,int sec,struct ws_transport*t,char*e,unsigned long es){struct mock*m=u;(void)h;(void)p;(void)sec;(void)e;(void)es;t->ctx=m;t->read=mread;t->write=mwrite;t->set_timeout=mtime;t->close=mclose;return WS_OK;}
static void mput(struct mock*m,const void*b,unsigned long n){memcpy(m->in+m->ilen,b,n);m->ilen+=n;}

int main(void){
 char accept[29],sel[64],err[128],req[1024]; unsigned char frame[2048],raw[64]; unsigned long n; struct ws_frame_info fi;
 const char *resp="HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: keep-alive, Upgrade\r\nSec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\nSec-WebSocket-Protocol: chat\r\n\r\n";
 ws_handshake_accept("dGhlIHNhbXBsZSBub25jZQ==",accept);
 CHECK(!strcmp(accept,"s3pPLMBiTxaQ9kYGzzhZRbK+xOo="),"RFC 6455 accept proof");
 CHECK(ws_handshake_validate(resp,strlen(resp),"dGhlIHNhbXBsZSBub25jZQ==","chat, super",sel,sizeof(sel),err,sizeof(err))==WS_OK&&!strcmp(sel,"chat"),"handshake validation and subprotocol");
 CHECK(ws_handshake_validate(resp,strlen(resp),"wrong","chat",sel,sizeof(sel),err,sizeof(err))!=WS_OK,"bad accept rejected");
 CHECK(ws_handshake_build(req,sizeof(req),"/chat","example.test","key","chat","https://example.test")>0&&strstr(req,"Upgrade: websocket")&&strstr(req,"Sec-WebSocket-Version: 13"),"upgrade request shape");
 n=0; CHECK(ws_frame_build(frame,sizeof(frame),WS_OP_TEXT,1,"hello",5,(unsigned char*)"\x12\x34\x56\x78",&n)==WS_OK&&n==11&&(frame[1]&0x80),"masked frame build");
 CHECK(ws_frame_parse_header(frame,n,&fi)==WS_OK&&fi.masked&&fi.payload_len==5,"frame parse header");
 memcpy(raw,frame+fi.header_len,5);ws_frame_apply_mask(raw,5,fi.mask);CHECK(!memcmp(raw,"hello",5),"mask round trip");
 frame[0]|=0x40;CHECK(ws_frame_parse_header(frame,n,&fi)==WS_E_PROTO,"RSV rejected");
 frame[0]=0x89;frame[1]=126;CHECK(ws_frame_parse_header(frame,n,&fi)==WS_E_PROTO,"fragmented/oversized control rejected");
 /* connected state machine over a deterministic in-memory transport */
 {
  struct mock m; struct ws_open_config cfg; struct ws_client *ws; struct ws_event ev; unsigned char ping[2]={0x89,0}; unsigned char txt[7]={0x81,5,'e','c','h','o','!'}; unsigned char closef[4]={0x88,2,3,232};
  memset(&m,0,sizeof(m));{char rc2[512];snprintf(rc2,sizeof(rc2),"%s",resp);char *ap=strstr(rc2,"s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");if(ap)memcpy(ap,"0dUxmzmR6DcB2mK90oFaPbhS9rE=",28);mput(&m,rc2,strlen(rc2));}ws_open_config_default(&cfg);cfg.open=mopen;cfg.user=&m;cfg.random=rnd;
  err[0]=0;ws=ws_connect("ws://example.test/chat","chat",&cfg,err,sizeof(err));
  CHECK(ws!=0,err[0]?err:"mock handshake connect");
  CHECK(ws&&m.olen>0&&strstr((char*)m.out,"Sec-WebSocket-Key:")&&strstr((char*)m.out,"Sec-WebSocket-Protocol: chat"),"client upgrade request sent");
  mput(&m,txt,sizeof(txt));memset(&ev,0,sizeof(ev));CHECK(ws&&ws_poll(ws,&ev)==1&&ev.type==WS_EVENT_MESSAGE&&ev.len==5&&!memcmp(ev.data,"echo!",5),"text message event");
  ws_event_clear(&ev);
  {
   unsigned char f1[3]={0x01,1,0xe2},f2[4]={0x80,2,0x82,0xac};
   mput(&m,f1,sizeof(f1));mput(&m,f2,sizeof(f2));memset(&ev,0,sizeof(ev));
   CHECK(ws&&ws_poll(ws,&ev)==1&&ev.type==WS_EVENT_MESSAGE&&ev.len==3&&!memcmp(ev.data,"\xe2\x82\xac",3),"fragmented multibyte UTF-8 accepted");
   ws_event_clear(&ev);
  }
  mput(&m,ping,sizeof(ping));memset(&ev,0,sizeof(ev));CHECK(ws&&ws_poll(ws,&ev)==0&&m.olen>6&&(m.out[m.olen-6]&15)==WS_OP_PONG,"ping auto-pong");
  CHECK(ws&&ws_send(ws,WS_OP_TEXT,"hi",2)==WS_OK,"queue text send");
  memset(&ev,0,sizeof(ev));CHECK(ws_poll(ws,&ev)==0&&m.olen>=4,"flush send");
  mput(&m,closef,sizeof(closef));memset(&ev,0,sizeof(ev));CHECK(ws&&ws_poll(ws,&ev)==1&&ev.type==WS_EVENT_CLOSE&&ev.code==1000&&ev.was_clean,"close event");
  ws_event_clear(&ev);ws_client_free(ws);
 }
 /* Invalid UTF-8 is a message-level error: fail the socket with close 1007. */
 {
  struct mock m; struct ws_open_config cfg; struct ws_client *ws; struct ws_event ev;
  unsigned char f1[3]={0x01,1,0xe2},f2[4]={0x80,1,0x41};
  unsigned long start,pos,flen; struct ws_frame_info cf; unsigned char payload[8];
  memset(&m,0,sizeof(m));{char rc2[512];snprintf(rc2,sizeof(rc2),"%s",resp);char *ap=strstr(rc2,"s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");if(ap)memcpy(ap,"0dUxmzmR6DcB2mK90oFaPbhS9rE=",28);mput(&m,rc2,strlen(rc2));}ws_open_config_default(&cfg);cfg.open=mopen;cfg.user=&m;cfg.random=rnd;
  ws=ws_connect("ws://example.test/chat","chat",&cfg,err,sizeof(err));
  CHECK(ws!=0,"utf8 failure fixture connected");
  mput(&m,f1,sizeof(f1));mput(&m,f2,sizeof(f2));memset(&ev,0,sizeof(ev));
  CHECK(ws&&ws_poll(ws,&ev)<0,"fragmented invalid UTF-8 rejected");
  start=0;flen=0;memset(&cf,0,sizeof(cf));pos=m.olen>=8?m.olen-8:0;
  if(m.olen>=8&&ws_frame_parse_header(m.out+pos,8,&cf)==WS_OK&&
     cf.opcode==WS_OP_CLOSE&&cf.header_len+cf.payload_len==8){
   start=pos;flen=8;
  }
  CHECK(flen&&cf.payload_len==2,"utf8 failure queued a close frame");
  if(flen&&cf.payload_len==2){
   memcpy(payload,m.out+start+cf.header_len,2);ws_frame_apply_mask(payload,2,cf.mask);
   CHECK(payload[0]==(1007>>8)&&payload[1]==(1007&255),"invalid UTF-8 close code is 1007");
  }
  ws_client_free(ws);
 }
 printf("%d passed, %d failed\n",checks-failures,failures);return failures?1:0;
}
