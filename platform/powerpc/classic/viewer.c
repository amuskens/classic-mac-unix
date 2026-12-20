/* Classic guest console. */
#include "deskc.h"
#include "indexed.h"
#include "rfb.h"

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
            static uint32_t pixels[W*BATCH] __attribute__((aligned(16)));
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
    if (rfb_connect(atoi(argv[2]))) return 1;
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
