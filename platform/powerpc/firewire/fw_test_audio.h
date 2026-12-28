/*
 *  fw_test_audio.h - a stand-in for a Digi 002, to test with
 *
 *  It has the registers and the two streams that Linux's snd-firewire-digi00x
 *  uses, as far as a test needs them, and sends back the packets it gets. It
 *  knows no audio format and says nothing about Digidesign's own driver.
 *
 *  Part of Copland OS (GPL v2 or later).
 */

#ifndef FW_TEST_AUDIO_H
#define FW_TEST_AUDIO_H

#include "fw_bus.h"
#include <string.h>

class FwTestAudio : public FwNode {
public:
	enum { STATE = 0x00, SET = 0x04, MESSAGE = 0x14, CHANNELS = 0x100, RATE = 0x110, SIZE = 0x200 };
	static uint64_t Base() { return 0xffffe0000000ull; }

	FwTestAudio() : say_(false), len_(-1)
	{
		static const char name[] = "Digi 002";
		memset(reg_, 0, sizeof reg_);
		memset(rom_, 0, sizeof rom_);
		uint32_t q[20];
		unsigned n = 0;
		q[n++] = 0x04040000;                    // the bus information block
		q[n++] = 0x31333934;
		q[n++] = 0x0000a002;
		q[n++] = 0x00a07e00;
		q[n++] = 0x00000001;
		q[n++] = 2u << 16;                      // the root directory
		q[n++] = 0x0300a07e;
		q[n++] = 0xd1000001;
		q[n++] = 4u << 16;                      // the unit
		q[n++] = 0x1200a07e;
		q[n++] = 0x13000001;
		q[n++] = 0x17000001;                    // the console
		q[n++] = 0x81000001;
		q[n++] = 4u << 16;                      // its name
		q[n++] = 0;
		q[n++] = 0;
		for (unsigned i = 0; i < 2; i++)
			q[n++] = fw_be32(name + i * 4);
		for (unsigned i = 0; i < n; i++)
			fw_put_be32(rom_ + i * 4, q[i]);
		Sum(0, 4); Sum(5, 2); Sum(8, 4); Sum(13, 4);
	}
	int Read(uint64_t at, void *b, size_t n)
	{
		if (at >= FW_CONFIG_ROM && at + n <= FW_CONFIG_ROM + sizeof rom_)
			memcpy(b, rom_ + (at - FW_CONFIG_ROM), n);
		else if (at >= Base() && at + n <= Base() + SIZE)
			memcpy(b, reg_ + (at - Base()), n);
		else
			return FW_RCODE_ADDRESS_ERROR;
		return FW_RCODE_COMPLETE;
	}
	int Write(uint64_t at, const void *b, size_t n)
	{
		if (at < Base() || at + n > Base() + SIZE)
			return FW_RCODE_ADDRESS_ERROR;
		memcpy(reg_ + (at - Base()), b, n);
		if (at == Base() + SET) {
			const uint32_t v = fw_be32(b);
			fw_put_be32(reg_ + STATE, v == 3 ? 0 : v);
			len_ = -1;
			say_ = true;
		}
		return FW_RCODE_COMPLETE;
	}
	// Tells the Mac of the new state at the address the Mac gave
	bool Poll(FwHost &host)
	{
		const uint64_t to = (uint64_t)(fw_be32(reg_ + MESSAGE) & 0xffff) << 32 | fw_be32(reg_ + MESSAGE + 4);
		if (!say_ || !to)
			return false;
		uint8_t q[4];
		fw_put_be32(q, 0x51000000u | fw_be32(reg_ + STATE));
		if (host.HostWrite(to, q, 4) == FW_BUSY)
			return false;
		say_ = false;
		return true;
	}
	void IsoReceive(uint32_t, const FwIsoPacket &p)
	{
		if (fw_be32(reg_ + STATE) && p.channel == (fw_be32(reg_ + CHANNELS) & 63)) {
			memcpy(line_, p.data, p.len);
			len_ = p.len;
			tag_ = p.tag;
		}
	}
	bool IsoSend(uint32_t, unsigned, FwIsoPacket *p, void *buf)
	{
		if (len_ < 0)
			return false;
		memcpy(buf, line_, (size_t)len_);
		p->channel = fw_be32(reg_ + CHANNELS) >> 16 & 63;
		p->tag = tag_;
		p->len = (uint16_t)len_;
		len_ = -1;
		return true;
	}

private:
	uint8_t reg_[SIZE], rom_[80], line_[FW_MAX_ISO], tag_;
	bool say_;
	int len_;
	void Sum(unsigned at, unsigned n)           // IEEE 1212's CRC-16
	{
		uint32_t crc = 0;
		for (unsigned i = 1; i <= n; i++) {
			const uint32_t q = fw_be32(rom_ + (at + i) * 4);
			for (int shift = 28; shift >= 0; shift -= 4) {
				const uint32_t sum = (crc >> 12 ^ q >> shift) & 15;
				crc = crc << 4 ^ sum << 12 ^ sum << 5 ^ sum;
			}
			crc &= 0xffff;
		}
		rom_[at * 4 + 2] = (uint8_t)(crc >> 8);
		rom_[at * 4 + 3] = (uint8_t)crc;
	}
};

#endif
