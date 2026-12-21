/*
 *  atalk_frame.h - which Ethernet frames are AppleTalk (docs/appletalk.md)
 *
 *  EtherTalk Phase 2: an 802.3 frame (length, not an EtherType, at offset
 *  12) carrying 802.2 LLC AA AA 03 and a SNAP header, either
 *  08-00-07 / 0x809B (DDP) or 00-00-00 / 0x80F3 (AARP). Only those cross
 *  between the Mac and its AppleTalk tap; everything else stays on slirp.
 *  Header only, so tools/nettest/atalkframe-test.c can test it on the host.
 *
 *  GPL v2, like the Basilisk II code it is part of.
 */
#ifndef ATALK_FRAME_H
#define ATALK_FRAME_H

#include <stdint.h>
#include <string.h>

/* 1 = DDP, 2 = AARP, 0 = not AppleTalk */
static inline int macbox_atalk_frame(const uint8_t *p, int len)
{
	static const uint8_t ddp[8] = { 0xaa, 0xaa, 0x03, 0x08, 0x00, 0x07, 0x80, 0x9b };
	static const uint8_t aarp[8] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x80, 0xf3 };
	if (len < 22 || len > 1514)
		return 0;
	int l = p[12] << 8 | p[13];	/* 802.3 length; > 1500 is an EtherType */
	if (l < 8 || l > 1500 || 14 + l > len)
		return 0;
	if (memcmp(p + 14, ddp, 8) == 0)
		return 1;
	if (memcmp(p + 14, aarp, 8) == 0)
		return 2;
	return 0;
}

#endif
