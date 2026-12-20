/* Local Q800 console. Fixed RFB 3.8, raw RGB and a private Unix socket. */
#include "deskc.h"
#include "indexed.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <string.h>
#include <signal.h>
#include <errno.h>

enum { W=640, H=480 };
static int fd;
static void receive(void *buf, size_t n)
{
    if (recv(fd, buf, n, MSG_WAITALL) != (ssize_t)n) {
        fprintf(stderr, "Classic display disconnected\n");
        exit(1);
    }
}
static void transmit(const void *buf, size_t n)
{
    if (send(fd, buf, n, MSG_NOSIGNAL) != (ssize_t)n) exit(1);
}
static unsigned number(const unsigned char *p) { return p[0]*256+p[1]; }
static void handshake(void)
{
    unsigned char b[4096];
    receive(b,12);
    if (memcmp(b,"RFB 003.008\n",12)) exit(1);
    transmit(b,12);
    receive(b,1);
    int n=b[0];
    receive(b,n);
    if (!memchr(b,1,n)) exit(1);
    transmit("\1",1);
    receive(b,4);
    if (memcmp(b,"\0\0\0\0",4)) exit(1);
    transmit("\1",1);
    receive(b,24);
    if (number(b)!=W || number(b+2)!=H || number(b+20) || number(b+22)>sizeof b) exit(1);
    receive(b,number(b+22));
    unsigned char fmt[20]={0,0,0,0,32,24,1,1,0,255,0,255,0,255,16,8,0};
    transmit(fmt,sizeof fmt);
    transmit("\2\0\0\1\0\0\0\0",8);
}
static void request(int incremental)
{
    unsigned char b[]={3,incremental,0,0,0,0,W>>8,W&255,H>>8,H&255};
    transmit(b,sizeof b);
}
static void update(DeskWin *w)
{
    unsigned char b[12];
    receive(b,1);
    if (*b==2) return; /* bell */
    if (*b!=0) exit(1);
    receive(b,3);
    int n=number(b+1);
    while (n--) {
        receive(b,12);
        int x=number(b), y=number(b+2), width=number(b+4), h=number(b+6);
        if (number(b+8)||number(b+10)||x+width>W||y+h>H) exit(1);
        if (gfx_screen_bits==8) {
            /* Convert only damaged pixels. Both RFB and the G4 use
             * big-endian xRGB. Batch reads to amortize socket calls. */
            enum { BATCH=8 };
            static uint32_t pixels[W*BATCH];
            for (int i=0;i<h;i+=BATCH) {
                int count=h-i<BATCH?h-i:BATCH;
                receive(pixels,width*count*4);
                for (int j=0;j<count;j++)
                    index_row(w->s.pix+(y+i+j)*w->s.stride+x,
                              pixels+j*width,width);
            }
        } else {
            for (int i=0;i<h;i++)
                receive(w->s.pix+(i+y)*w->s.stride+x*4,width*4);
        }
        desk_damage(w,rect_make(x,y,width,h));
    }
    request(1);
}
static unsigned keysym(unsigned k)
{
    static const char keys[]="  1234567890-=  qwertyuiop[]  asdfghjkl;'\x60 \\zxcvbnm,./";
    switch (k) {
    case 1:return 0xff1b;
    case 14:return 0xff08;
    case 15:return 0xff09;
    case 28:return 0xff0d;
    case 29:case 97:return 0xffe3;
    case 42:case 54:return 0xffe1;
    case 56:case 100:return 0xffe9;
    case 57:return 32;
    case 103:return 0xff52;
    case 105:return 0xff51;
    case 106:return 0xff53;
    case 108:return 0xff54;
    case 111:return 0xffff;
    case 125:case 126:return 0xffeb;
    default:return k<sizeof keys ? keys[k]:0;
    }
}
int main(int argc,char **argv)
{
    if (argc!=3) return 1;
    struct sockaddr_un a={.sun_family=AF_UNIX,.sun_path="display"};
    fd=socket(AF_UNIX,SOCK_STREAM,0);
    if (fd<0) return 1;
    for (int i=0;connect(fd,(void *)&a,sizeof a)<0;i++) {
        if (i>=1200 || kill(atoi(argv[2]),0)<0) return 1;
        usleep(100000);
    }
    handshake();
    DeskConn c;
    if (desk_connect(&c,argv[1])) return 1;
    int indexed=gfx_screen_bits==8;
    DeskWin *w=desk_window(&c,W,H,80,65,argv[1],DESK_WF_RAW|(indexed?0:DESK_WF_RGB32));
    if (!w || w->s.stride<W*(indexed?1:4)) return 1;
    struct pollfd f[]={{fd,POLLIN,0},{c.fd,POLLIN,0}};
    int down=0;
    request(0);
    while (poll(f,2,-1)>0) {
        if (f[0].revents) update(w);
        if (!f[1].revents) continue;
        struct desk_event e;
        if (desk_next_event(&c,&e,0)<1 || e.kind==DESK_EV_CLOSE) break;
        if (e.kind==DESK_EV_KEY) {
            unsigned k=keysym(e.code);
            unsigned char b[]={4,!!e.value,0,0,0,0,k>>8,k&255};
            if (k) transmit(b,sizeof b);
        } else if (e.kind>=DESK_EV_MOUSE_DOWN && e.kind<=DESK_EV_MOUSE_MOVE) {
            if (e.kind!=DESK_EV_MOUSE_MOVE) down=e.kind==DESK_EV_MOUSE_DOWN;
            int x=e.x<0?0:e.x>=W?W-1:e.x, y=e.y<0?0:e.y>=H?H-1:e.y;
            unsigned char b[]={5,down,x>>8,x&255,y>>8,y&255};
            transmit(b,sizeof b);
        }
    }
    return 0;
}
