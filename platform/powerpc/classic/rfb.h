/* Local private Unix socket, RFB 3.8, 640x480 raw big-endian xRGB. */
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <string.h>
#include <signal.h>
#include <stdint.h>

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
static int rfb_connect(int pid)
{
    struct sockaddr_un a={.sun_family=AF_UNIX,.sun_path="display"};
    fd=socket(AF_UNIX,SOCK_STREAM,0);
    if (fd<0) return 1;
    for (int i=0;connect(fd,(void *)&a,sizeof a)<0;i++) {
        if (i>=1200 || kill(pid,0)<0) return 1;
        usleep(100000);
    }
    handshake();
    return 0;
}
