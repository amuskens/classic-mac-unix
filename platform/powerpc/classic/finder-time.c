/* Run only on a fresh disposable copy of the MacBench Tools system.
 * Detect window open/close in the RFB stream, before host compositing. */
#include "rfb.h"
#include <time.h>

static uint32_t pixels[H][W];
static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void update(void)
{
    unsigned char b[12];
    receive(b,1);
    if (*b==2) return;
    if (*b) exit(4);
    receive(b,3);
    int n=number(b+1);
    while (n--) {
        receive(b,12);
        int x=number(b), y=number(b+2), w=number(b+4), h=number(b+6);
        if (number(b+8)||number(b+10)||x+w>W||y+h>H) exit(3);
        for (int i=y;i<y+h;i++) receive(pixels[i]+x,w*4);
    }
    request(1);
}

static void key(int k, int down)
{
    unsigned char msg[]={4,down,0,0,0,0,k>>8,k&255};
    transmit(msg,8);
}

static void wait_until(double end)
{
    struct pollfd f={fd,POLLIN,0};
    for (;;) {
        double left=end-now();
        if (left<=0 || poll(&f,1,(int)(left*1000)+1)<=0) break;
        update();
    }
}

static int white(void)
{
    int count=0;
    for (int y=85;y<240;y+=4)
        for (int x=180;x<350;x+=4) count+=((pixels[y][x]&0xffffff)==0xffffff);
    return count;
}

static void measure(int k)
{
    double start=now(), elapsed=-1;
    key(0xffeb,1);
    key(k,1);
    wait_until(start+0.09);
    key(k,0);
    key(0xffeb,0);
    while (now()-start<20) {
        struct pollfd f={fd,POLLIN,0};
        if (k=='w'?white()<300:white()>1200) {
            elapsed=now()-start;
            break;
        }
        if (poll(&f,1,100)>0) update();
    }
    if (elapsed<0) {
        fprintf(stderr,"Finder timeout on Command-%c, white=%d\n",k,white());
        exit(5);
    }
    printf("%s %.3f s\n",k=='w'?"close":"open",elapsed);
    wait_until(now()+1.3);
}

int main(int argc, char **argv)
{
    setbuf(stdout,NULL);
    if (argc!=3 || rfb_connect(atoi(argv[2]))) return 1;
    printf("%s starting Finder timing\n",argv[1]);
    alarm(1800);
    request(0);
    double start=now();
    while (white()<=1200 || (pixels[400][300]&0xffffff)!=0x63639c) update();
    printf("Tools window detected after %.2f s\n",now()-start);
    wait_until(now()+5);
    if (white()<=1200) return 2;
    for (int i=0;i<4;i++) {
        measure('w');
        key('m',1);
        usleep(90000);
        key('m',0);
        wait_until(now()+1.2);
        measure('o');
    }
    return 0;
}
