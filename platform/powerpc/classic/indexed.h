/* Match wm.c's direct-color conversion on an 8-bit desktop. */
#pragma once
#include <stdint.h>

static uint8_t indexed_color(uint32_t v)
{
	int r = v >> 16, g = (v >> 8) & 255, b = v & 255;
	int k = (5 - (r + 25) / 51) * 36 + (5 - (g + 25) / 51) * 6 + 5 - (b + 25) / 51;
	if (k == 215)
		k = 255;
	if (r == g && g == b) {
		int level = (255 - r + 8) / 17;
		if (level % 3)
			k = 244 + level - level / 3;
	}
	return k;
}

#if defined(__ALTIVEC__) && !defined(DESK_FORCE_C) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#include <altivec.h>
typedef vector unsigned char Bytes;

/* x = 17*hi + (lo-hi). Round to a 4-bit level by adjusting hi only
 * where the two nibbles differ by more than eight. Rounding this level
 * to thirds gives exactly the original 51-step cube boundaries. */
static inline Bytes levels(Bytes x)
{
    Bytes hi = vec_sr(x, vec_splats((unsigned char)4));
    Bytes lo = x & vec_splats((unsigned char)15);
    Bytes eight = vec_splats((unsigned char)8);
    return hi - (Bytes)vec_cmpgt(lo, hi + eight) + (Bytes)vec_cmpgt(hi, lo + eight);
}

static inline Bytes palette16(const uint32_t *p)
{
    const unsigned char *s = (const unsigned char *)p;
    Bytes a = vec_ld(0,s), b = vec_ld(16,s), c = vec_ld(32,s), d = vec_ld(48,s);
    const Bytes rg = {1,5,9,13,17,21,25,29, 2,6,10,14,18,22,26,30};
    const Bytes blue = {3,7,11,15,19,23,27,31, 0,0,0,0,0,0,0,0};
    const Bytes first = {0,1,2,3,4,5,6,7,16,17,18,19,20,21,22,23};
    Bytes ab=vec_perm(a,b,rg), cd=vec_perm(c,d,rg);
    Bytes r=vec_perm(ab,cd,first);
    Bytes g=vec_perm(ab,cd,first+vec_splats((unsigned char)8));
    Bytes bl=vec_perm(vec_perm(a,b,blue),vec_perm(c,d,blue),first);
    const Bytes red = {180,180,144,144,144,108,108,108,72,72,72,36,36,36,0,0};
    const Bytes green = {30,30,24,24,24,18,18,18,12,12,12,6,6,6,0,0};
    const Bytes unit = {5,5,4,4,4,3,3,3,2,2,2,1,1,1,0,0};
    const Bytes gray = {255,254,253,172,252,251,129,250,249,86,248,247,43,246,245,0};
    Bytes lr=levels(r);
    Bytes k=vec_perm(red,red,lr)+vec_perm(green,green,levels(g))+vec_perm(unit,unit,levels(bl));
    k |= (Bytes)vec_cmpeq(k,vec_splats((unsigned char)215));
    return vec_sel(k,vec_perm(gray,gray,lr),vec_cmpeq(r,g) & vec_cmpeq(g,bl));
}
#endif

static inline void index_row(uint8_t *dst, const uint32_t *src, unsigned count)
{
#if defined(__ALTIVEC__) && !defined(DESK_FORCE_C) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    /* Classic AltiVec loads/stores round down. Never touch row padding. */
    if (!(((uintptr_t)dst | (uintptr_t)src) & 15)) {
        while (count >= 16) {
            vec_st(palette16(src),0,dst);
            src+=16; dst+=16; count-=16;
        }
    }
#endif
    uint32_t previous = ~0u;
    uint8_t k = 0;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t v = src[i] & 0xffffff;
        if (v != previous) {
            k = indexed_color(v);
            previous = v;
        }
        dst[i] = k;
    }
}
