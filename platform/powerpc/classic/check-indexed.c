/* Compare the G4 conversion with the scalar reference over all RGB values. */
#include "indexed.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

static uint32_t src[640] __attribute__((aligned(16)));
static uint8_t dst[672] __attribute__((aligned(16)));

int main(void)
{
    for (unsigned v=0; v < 1u<<24; v+=640) {
        for (unsigned i=0; i<640; i++)
            src[i]=0x55000000 | ((v+i)*0x9e3779b1u & 0xffffff);
        index_row(dst,src,640);
        for (unsigned i=0; i<640; i++) {
            if (dst[i]!=indexed_color(src[i]&0xffffff)) {
                fprintf(stderr,"mismatch %08x got %u expected %u\n",
                        src[i],dst[i],indexed_color(src[i]&0xffffff));
                return 1;
            }
        }
    }
    for (unsigned offset=0; offset<16; offset++)
        for (unsigned n=0; n<=65; n++) {
            memset(dst,0x77,sizeof dst);
            index_row(dst+16+offset,src+offset,n);
            for (unsigned i=0; i<sizeof dst; i++) {
                unsigned want = i>=16+offset && i<16+offset+n ?
                    indexed_color(src[i-16]&0xffffff) : 0x77;
                if (dst[i]!=want) return 2;
            }
        }
    puts("RGB and span checks passed");
    return 0;
}
