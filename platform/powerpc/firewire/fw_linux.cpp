/*
 *  fw_linux.cpp - see fw_linux.h
 *
 *  Part of Copland OS (GPL v2 or later).
 */

#include "fw_linux.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/firewire-cdev.h>
#include <linux/firewire-constants.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

enum {
	ABI = 5,                        // of firewire-cdev: Linux 3.4
	MAC_ID = 0xffc1,                // the Mac on its own bus (FwOhci::HostPhyId)
	CYCLES = 128 * 8000,            // the cycle timer's period
	STAMPS = 8 * 8000,              // and that of a packet's time stamp
	ANSWER_MS = 250                 // a device that needs longer is given up on
};
#define ALL_TAGS FW_CDEV_ISO_CONTEXT_MATCH_ALL_TAGS

static uint64_t ptr(const void *p) { return (uint64_t)(uintptr_t)p; }

static uint64_t monotonic()
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

FwLinuxNode::FwLinuxNode()
	: stats(), delay_(48), fd_(-1), card_(0), generation_(0), local_id_(0), device_id_(0), next_try_ns_(0),
	  reset_(false), gone_(false), closure_(0), answered_(false), rcode_(0), answer_len_(0), in_head_(0),
	  in_count_(0), reading_(false), ranges_(0), half_offset_(0), half_(0), scan_(0), step_(0), last_step_(0), unsettled_(0), clock_local_(0),
	  clock_bus_(0), clock_offset_(0), clock_freq_(0), clock_rate_(0), clock_last_(0), clock_real_(0),
	  clock_next_(0), clock_set_(false)
{
	path_[0] = name_[0] = 0;
	memset(tx_, 0, sizeof tx_);
	memset(rx_, 0, sizeof rx_);
	for (unsigned i = 0; i < STREAMS; i++)
		tx_[i].fd = rx_[i].fd = -1;
}

void FwLinuxNode::Configure(const char *path, unsigned delay_ms)
{
	snprintf(path_, sizeof path_, "%s", path);
	delay_ = delay_ms < 2 ? 16 : delay_ms > 20 ? 160 : delay_ms * 8;
}

/* --- finding the device ---------------------------------------------------- */

bool FwLinuxNode::Try(const char *path, bool any)
{
	const int fd = open(path, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		static int told;
		if (errno != ENOENT && errno != ENXIO && errno != ENODEV && told != errno) {
			told = errno;
			fprintf(stderr, "firewire: %s: %s\n", path, strerror(errno));
		}
		return false;
	}
	uint32_t rom[256];
	struct fw_cdev_event_bus_reset bus;
	struct fw_cdev_get_info info;
	memset(rom, 0, sizeof rom);
	memset(&bus, 0, sizeof bus);
	memset(&info, 0, sizeof info);
	info.version = ABI;
	info.rom_length = sizeof rom;
	info.rom = ptr(rom);
	info.bus_reset = ptr(&bus);
	if (ioctl(fd, FW_CDEV_IOC_GET_INFO, &info) || info.version < 4 || bus.node_id == bus.local_node_id) {
		if (!any)
			fprintf(stderr, "firewire: %s is not a device on the bus\n", path);
		close(fd);
		return false;
	}
	fd_ = fd;
	card_ = info.card;
	generation_ = bus.generation;
	local_id_ = bus.local_node_id;
	device_id_ = bus.node_id;
	snprintf(name_, sizeof name_, "%s", path);
	fprintf(stderr, "firewire: %s, identifier %08x%08x, is on the Mac's bus\n", path, rom[3], rom[4]);
	return true;
}

bool FwLinuxNode::Open()
{
	bool found = false;
	if (strcmp(path_, "auto"))
		found = Try(path_, false);
	else
		for (unsigned i = 0; i < 32 && !found; i++) {
			char path[32];
			snprintf(path, sizeof path, "/dev/fw%u", i);
			found = Try(path, true);
		}
	if (!found)
		return false;
	reset_ = gone_ = false;
	ranges_ = 0;
	half_offset_ = 0;
	in_head_ = in_count_ = 0;
	reading_ = false;
	// What the device may write to in the Mac: all its memory, and the
	// registers AV/C devices answer to. Other addresses are asked for when
	// the Mac tells them to the device (Expect).
	for (unsigned i = 0; i < 3; i++) {
		struct fw_cdev_allocate a;
		memset(&a, 0, sizeof a);
		a.offset = i < 2 ? (uint64_t)i << 31 : 0xfffff0000d00ull;
		a.length = i < 2 ? 1u << 31 : 0x200;
		a.region_end = a.offset + a.length;
		if (ioctl(fd_, FW_CDEV_IOC_ALLOCATE, &a) == 0) {
			range_[ranges_].start = a.offset;
			range_[ranges_++].end = a.offset + a.length;
		}
	}
	return true;
}

void FwLinuxNode::Close()
{
	for (unsigned i = 0; i < STREAMS; i++) {
		CloseStream(tx_[i]);
		CloseStream(rx_[i]);
	}
	if (fd_ >= 0)
		close(fd_);
	fd_ = -1;
}

/* --- events ---------------------------------------------------------------- */

void FwLinuxNode::Events(int fd, Stream *s, bool to_device)
{
	uint64_t buf[(sizeof(struct fw_cdev_event_request2) + SLOT * 2) / 8];
	for (;;) {
		// firewire-cdev knows no O_NONBLOCK: a read with nothing there waits
		struct pollfd ready = { fd, POLLIN, 0 };
		if (poll(&ready, 1, 0) <= 0)
			return;
		if (!(ready.revents & POLLIN)) {
			gone_ = true;
			return;
		}
		const ssize_t n = read(fd, buf, sizeof buf);
		if (n < 0) {
			gone_ = errno != EINTR;
			return;
		}
		const union fw_cdev_event *e = (const union fw_cdev_event *)buf;
		if (n < (ssize_t)sizeof e->common)
			return;
		switch (e->common.type) {
		case FW_CDEV_EVENT_BUS_RESET:
			if (s)
				break;
			generation_ = e->bus_reset.generation;
			local_id_ = e->bus_reset.local_node_id;
			device_id_ = e->bus_reset.node_id;
			reset_ = true;
			break;
		case FW_CDEV_EVENT_RESPONSE:
			if (e->response.closure != closure_ || answered_)
				break;
			answered_ = true;
			rcode_ = e->response.rcode;
			answer_len_ = e->response.length < sizeof answer_ ? e->response.length : (uint32_t)sizeof answer_;
			memcpy(answer_, e->response.data, answer_len_);
			break;
		case FW_CDEV_EVENT_REQUEST2: {
			const struct fw_cdev_event_request2 &q = e->request2;
			const bool rd = q.tcode == TCODE_READ_QUADLET_REQUEST || q.tcode == TCODE_READ_BLOCK_REQUEST;
			const bool wr = q.tcode == TCODE_WRITE_QUADLET_REQUEST || q.tcode == TCODE_WRITE_BLOCK_REQUEST;
			if (q.card != card_ || q.source_node_id != device_id_) {
				Respond(q.handle, RCODE_ADDRESS_ERROR, 0, 0);
				break;
			}
			if ((!rd && !wr) || q.length > FW_MAX_PAYLOAD) {
				Respond(q.handle, RCODE_TYPE_ERROR, 0, 0);
				break;
			}
			if (in_count_ == INBOX) {
				stats.refused++;
				Respond(q.handle, RCODE_CONFLICT_ERROR, 0, 0);
				break;
			}
			stats.from_device++;
			Request &r = inbox_[(in_head_ + in_count_++) % INBOX];
			r.offset = q.offset;
			r.handle = q.handle;
			r.len = q.length;
			r.read = rd;
			if (wr) {
				memcpy(r.data, q.data, q.length);
				Respond(q.handle, RCODE_COMPLETE, 0, 0);    // the Mac takes it at the next Poll()
			}
			break;
		}
		case FW_CDEV_EVENT_ISO_INTERRUPT: {
			if (!s)
				break;
			const unsigned quads = e->iso_interrupt.header_length / 4;
			if (to_device) {
				s->completed += quads;
				break;
			}
			for (unsigned i = 0; i + 1 < quads; i += 2) {
				const unsigned slot = s->completed++ % SLOTS;
				s->header[slot] = fw_be32(&e->iso_interrupt.header[i]);
				s->stamp[slot] = (uint16_t)fw_be32(&e->iso_interrupt.header[i + 1]);
			}
			break;
		}
		default: break;
		}
	}
}

FwLinuxNode::Change FwLinuxNode::Service()
{
	if (fd_ < 0) {
		const uint64_t now = monotonic();
		if (!path_[0] || now < next_try_ns_)
			return NONE;
		next_try_ns_ = now + 500000000u;
		return Open() ? PLUGGED : NONE;
	}
	unsettled_ = Settled() && unsettled_ <= 50 ? 0 : unsettled_ + 1;
	last_step_ = step_;
	step_ = 0;
	Events(fd_, 0, false);
	for (unsigned i = 0; i < STREAMS; i++) {
		struct fw_cdev_flush_iso f = { 0 };
		if (tx_[i].fd >= 0) {
			ioctl(tx_[i].fd, FW_CDEV_IOC_FLUSH_ISO, &f);
			Events(tx_[i].fd, &tx_[i], true);
		}
		if (rx_[i].fd >= 0) {
			ioctl(rx_[i].fd, FW_CDEV_IOC_FLUSH_ISO, &f);
			Events(rx_[i].fd, &rx_[i], false);
			Refill(rx_[i]);
		}
	}
	if (gone_) {
		fprintf(stderr, "firewire: %s is gone\n", name_);
		Close();
		next_try_ns_ = 0;
		return UNPLUGGED;
	}
	SampleClock();
	if (reset_) {
		reset_ = false;
		return RESET;
	}
	return NONE;
}

/* --- asynchronous requests ------------------------------------------------- */

int FwLinuxNode::Transact(uint32_t tcode, uint64_t offset, const void *data, uint32_t len)
{
	stats.requests++;
	answer_len_ = 0;
	if (fd_ < 0 || gone_) {
		stats.failed++;
		return FW_RCODE_CONFLICT;
	}
	struct fw_cdev_send_request r;
	memset(&r, 0, sizeof r);
	r.tcode = tcode;
	r.length = len;
	r.offset = offset;
	r.closure = ++closure_;
	r.data = ptr(data);
	r.generation = generation_;
	answered_ = false;
	if (ioctl(fd_, FW_CDEV_IOC_SEND_REQUEST, &r)) {
		stats.failed++;
		return errno == EIO || errno == EINVAL ? FW_RCODE_TYPE_ERROR : FW_RCODE_CONFLICT;
	}
	const uint64_t start = monotonic();
	uint64_t took = 0;
	while (!answered_ && !gone_ && took < ANSWER_MS * 1000000ull) {
		struct pollfd p = { fd_, POLLIN, 0 };
		poll(&p, 1, ANSWER_MS - (int)(took / 1000000));
		Events(fd_, 0, false);
		took = monotonic() - start;
	}
	if (took / 1000 > stats.late_us)
		stats.late_us = (uint32_t)(took / 1000);
	if (answered_ && rcode_ <= RCODE_ADDRESS_ERROR) {
		stats.failed += rcode_ != RCODE_COMPLETE;
		return (int)rcode_;
	}
	stats.failed++;                 // no answer, or the bus was reset: the Mac may try again
	return FW_RCODE_CONFLICT;
}

int FwLinuxNode::Read(uint64_t offset, void *buf, size_t len)
{
	const int rc = Transact(len == 4 ? TCODE_READ_QUADLET_REQUEST : TCODE_READ_BLOCK_REQUEST, offset, 0, (uint32_t)len);
	if (rc == FW_RCODE_COMPLETE) {
		if (answer_len_ < len)
			return FW_RCODE_DATA_ERROR;
		memcpy(buf, answer_, len);
	}
	return rc;
}

int FwLinuxNode::Write(uint64_t offset, const void *buf, size_t len)
{
	uint8_t data[FW_MAX_PAYLOAD];
	if (len > sizeof data)
		return FW_RCODE_TYPE_ERROR;
	memcpy(data, buf, len);
	Translate(offset, data, len);
	return Transact(len == 4 ? TCODE_WRITE_QUADLET_REQUEST : TCODE_WRITE_BLOCK_REQUEST, offset, data, (uint32_t)len);
}

int FwLinuxNode::Lock(uint64_t offset, unsigned ext, const void *arg, size_t len, void *old, size_t *old_len)
{
	*old_len = 0;
	if (ext < 1 || ext > 6)
		return FW_RCODE_TYPE_ERROR;
	const int rc = Transact(TCODE_LOCK_MASK_SWAP - 1 + ext, offset, arg, (uint32_t)len);
	if (rc == FW_RCODE_COMPLETE && answer_len_ <= 16) {
		memcpy(old, answer_, answer_len_);
		*old_len = answer_len_;
	}
	return rc;
}

// The Mac tells the device where to write by an address with the Mac's own
// node number in front. That number means nothing on the real bus, so it is
// replaced; and Linux must be asked for the address, or it refuses the write.
void FwLinuxNode::Translate(uint64_t offset, uint8_t *data, size_t len)
{
	const uint32_t first = len == 4 || len == 8 ? fw_be32(data) : 0;
	const bool second = half_offset_ && len == 4 && offset == half_offset_;
	half_offset_ = 0;
	if (second) {
		Expect((uint64_t)(half_ & 0xffff) << 32 | first);
		return;
	}
	if (first >> 16 != MAC_ID)
		return;
	if (len == 8)
		Expect((uint64_t)(first & 0xffff) << 32 | fw_be32(data + 4));
	else {
		half_offset_ = offset + 4;
		half_ = first;
	}
	fw_put_be32(data, local_id_ << 16 | (first & 0xffff));
}

void FwLinuxNode::Expect(uint64_t offset)
{
	offset &= ~3ull;
	for (unsigned i = 0; i < ranges_; i++)
		if (offset >= range_[i].start && offset < range_[i].end)
			return;
	if (ranges_ == RANGES || fd_ < 0)
		return;
	// How much the device will write is not said; another program may have the rest
	for (uint32_t len = 512; len >= 4; len /= 2) {
		struct fw_cdev_allocate a;
		memset(&a, 0, sizeof a);
		a.offset = offset;
		a.length = len;
		a.region_end = offset + len;
		if (a.region_end <= 1ull << 48 && ioctl(fd_, FW_CDEV_IOC_ALLOCATE, &a) == 0) {
			range_[ranges_].start = offset;
			range_[ranges_++].end = offset + len;
			return;
		}
	}
	fprintf(stderr, "firewire: Linux keeps address %012llx for itself; the device cannot reach the Mac there\n",
	        (unsigned long long)offset);
}

void FwLinuxNode::Respond(uint32_t handle, uint32_t rcode, const void *data, uint32_t len)
{
	struct fw_cdev_send_response r;
	memset(&r, 0, sizeof r);
	r.rcode = rcode;
	r.length = len;
	r.data = ptr(data);
	r.handle = handle;
	ioctl(fd_, FW_CDEV_IOC_SEND_RESPONSE, &r);
}

void FwLinuxNode::BusReset()
{
	if (reading_)
		HostReadDone(FW_FAILED, 0, 0);
}

void FwLinuxNode::HostReadDone(int rc, const void *data, size_t len)
{
	if (!reading_ || !in_count_)
		return;
	const Request &r = inbox_[in_head_];
	const bool ok = rc == FW_RCODE_COMPLETE && len == r.len;
	Respond(r.handle, ok ? (uint32_t)RCODE_COMPLETE : rc > 0 ? (uint32_t)rc : (uint32_t)RCODE_CONFLICT_ERROR,
	        ok ? data : 0, ok ? r.len : 0);
	reading_ = false;
	in_head_ = (in_head_ + 1) % INBOX;
	in_count_--;
}

bool FwLinuxNode::Poll(FwHost &host)
{
	if (!in_count_ || reading_)
		return false;
	Request &r = inbox_[in_head_];
	int rc;
	if (r.read) {
		reading_ = true;
		rc = host.HostRead(r.offset, r.data, r.len);
		if (rc == FW_PENDING)
			return true;
		if (rc != FW_BUSY) {
			HostReadDone(rc, r.data, r.len);
			return true;
		}
		reading_ = false;
		return false;
	}
	rc = host.HostWrite(r.offset, r.data, r.len);
	if (rc == FW_BUSY)
		return false;
	stats.refused += rc != FW_RCODE_COMPLETE;
	in_head_ = (in_head_ + 1) % INBOX;
	in_count_--;
	return true;
}

/* --- isochronous streams ---------------------------------------------------
 * Linux allows one context for each open file, so each stream has its own. */

bool FwLinuxNode::OpenStream(Stream &s, bool to_device, unsigned channel, unsigned speed)
{
	memset(&s, 0, sizeof s);
	s.fd = open(name_, O_RDWR | O_CLOEXEC);
	if (s.fd < 0)
		return false;
	s.channel = (int)channel;
	s.holding = to_device;
	struct fw_cdev_get_info info;
	memset(&info, 0, sizeof info);
	info.version = ABI;
	void *map = MAP_FAILED;
	struct fw_cdev_create_iso_context c;
	memset(&c, 0, sizeof c);
	c.type = to_device ? FW_CDEV_ISO_CONTEXT_TRANSMIT : FW_CDEV_ISO_CONTEXT_RECEIVE;
	c.header_size = to_device ? 0 : 8;              // the packet's header and its time stamp
	c.channel = channel;
	c.speed = speed;
	if (ioctl(s.fd, FW_CDEV_IOC_GET_INFO, &info) == 0)
		map = mmap(0, SLOTS * SLOT, to_device ? PROT_READ | PROT_WRITE : PROT_READ, MAP_SHARED, s.fd, 0);
	if (map == MAP_FAILED || ioctl(s.fd, FW_CDEV_IOC_CREATE_ISO_CONTEXT, &c)) {
		fprintf(stderr, "firewire: channel %u: %s\n", channel, strerror(errno));
		if (map != MAP_FAILED)
			munmap(map, SLOTS * SLOT);
		close(s.fd);
		s.fd = -1;
		return false;
	}
	s.map = (uint8_t *)map;
	// Linux keeps the reservation over bus resets. Without one the stream
	// runs all the same; only another device could then take the channel.
	struct fw_cdev_allocate_iso_resource r;
	memset(&r, 0, sizeof r);
	r.channels = 1ull << channel;
	r.bandwidth = 512 + 1024;
	ioctl(s.fd, FW_CDEV_IOC_ALLOCATE_ISO_RESOURCE, &r);
	if (!to_device) {
		Refill(s);
		struct fw_cdev_start_iso go = { -1, 0, ALL_TAGS, 0 };
		if (ioctl(s.fd, FW_CDEV_IOC_START_ISO, &go)) {
			fprintf(stderr, "firewire: channel %u: %s\n", channel, strerror(errno));
			CloseStream(s);
			return false;
		}
	}
	return true;
}

void FwLinuxNode::CloseStream(Stream &s)
{
	if (s.fd < 0)
		return;
	munmap(s.map, SLOTS * SLOT);
	close(s.fd);                                    // ends the context and its reservation
	s.fd = -1;
}

// Hands the pending packets to Linux. Their data lie one after the other.
void FwLinuxNode::Submit(Stream &s)
{
	if (!s.pending)
		return;
	struct fw_cdev_queue_iso q;
	memset(&q, 0, sizeof q);
	unsigned bytes = 0;
	for (unsigned i = 0; i < s.pending; i++)
		bytes += s.control[i] & 0xffff;
	q.packets = ptr(s.control);
	q.size = s.pending * 4;
	q.data = ptr(s.map + s.offset - bytes);
	const int n = ioctl(s.fd, FW_CDEV_IOC_QUEUE_ISO, &q);
	if (n < 0 || (unsigned)n < s.pending)
		stats.send_dropped += s.pending - (n < 0 ? 0 : (unsigned)n);
	s.queued += n < 0 ? 0 : (unsigned)n;
	s.pending = 0;
}

void FwLinuxNode::Skip(Stream &s, unsigned n)
{
	while (n-- && s.queued + s.pending - s.completed < SLOTS - 8 && s.pending < SLOTS) {
		s.control[s.pending] = FW_CDEV_ISO_SKIP | ((s.queued + s.pending) % 8 == 7 ? FW_CDEV_ISO_INTERRUPT : 0);
		s.pending++;
	}
}

void FwLinuxNode::IsoReceive(uint32_t cycle, const FwIsoPacket &p)
{
	if (fd_ < 0 || gone_)
		return;
	Stream *s = 0, *unused = 0;
	for (unsigned i = 0; i < STREAMS && !s; i++) {
		if (tx_[i].fd >= 0 && tx_[i].channel == p.channel)
			s = &tx_[i];
		else if (tx_[i].fd < 0 && !unused)
			unused = &tx_[i];
	}
	const uint32_t at = (cycle >> 25) * 8000 + (cycle >> 12 & 0x1fff);
	if (!s) {
		if (!unused || !OpenStream(*unused, true, p.channel, p.speed)) {
			stats.send_dropped++;
			return;
		}
		s = unused;
		s->last = (at + CYCLES - 1) % CYCLES;
	}
	s->idle = 0;
	// The cycles without a packet stay so, or the ones after come early
	const uint32_t gap = (at + CYCLES - s->last - 1) % CYCLES;
	s->last = at;
	if (gap && gap < 800 && s->begun)
		Skip(*s, gap);
	const unsigned room = (p.len + 3u) & ~3u;
	if (s->queued + s->pending - s->completed >= SLOTS - 8 || room > SLOT) {
		stats.send_dropped++;                   // the Mac is far ahead of the bus
		return;
	}
	if (s->offset + room > SLOTS * SLOT || s->pending == SLOTS) {
		Submit(*s);
		if (s->offset + room > SLOTS * SLOT)
			s->offset = 0;
	}
	// The data are packed closely only if every length is a multiple of 4;
	// a packet of another length ends its batch.
	memcpy(s->map + s->offset, p.data, p.len);
	s->offset += p.len;
	const bool irq = (s->queued + s->pending) % 8 == 7;
	s->control[s->pending++] = p.len | FW_CDEV_ISO_TAG((uint32_t)p.tag) | FW_CDEV_ISO_SY((uint32_t)p.sy) |
	                           (irq ? FW_CDEV_ISO_INTERRUPT : 0);
	stats.sent++;
	if (p.len & 3) {
		Submit(*s);
		s->offset = (s->offset + 3) & ~3u;
	}
}

void FwLinuxNode::Flush()
{
	for (unsigned i = 0; i < STREAMS; i++) {
		Stream &s = tx_[i];
		if (s.fd < 0)
			continue;
		if (!s.pending) {
			if (++s.idle > 200)                     // ticks: the Mac has stopped sending
				CloseStream(s);
			continue;
		}
		if (s.begun && !s.holding && s.queued == s.completed) {
			stats.underruns++;                      // Linux has run out
			s.holding = true;
			s.fresh = s.waited = 0;
		}
		if (s.holding) {
			// At the start, and after a gap: the Mac is behind and catches up.
			// Go on when it has, with no more in hand than was asked for; the
			// late packets would only make the delay longer for good.
			const uint32_t step = s.pending - s.fresh;
			if (s.pending > delay_) {
				if (s.begun)
					stats.send_dropped += s.pending - delay_;
				memmove(s.control, s.control + s.pending - delay_, delay_ * 4);
				s.pending = delay_;
			}
			s.fresh = s.pending;
			if (step >= BEHIND && ++s.waited < 50)
				continue;
			s.holding = false;
			// Empty cycles first, so that the next late tick finds something
			struct fw_cdev_queue_iso q;
			uint32_t skips[160];
			const unsigned n = delay_ - s.pending;
			for (unsigned k = 0; k < n; k++)
				skips[k] = FW_CDEV_ISO_SKIP | (k % 8 == 7 ? FW_CDEV_ISO_INTERRUPT : 0);
			memset(&q, 0, sizeof q);
			q.packets = ptr(skips);
			q.size = n * 4;
			const int done = n ? ioctl(s.fd, FW_CDEV_IOC_QUEUE_ISO, &q) : 0;
			s.queued += done > 0 ? (unsigned)done : 0;
		}
		Submit(s);
		if (!s.begun) {
			struct fw_cdev_start_iso go = { -1, 0, 0, 0 };
			if (ioctl(s.fd, FW_CDEV_IOC_START_ISO, &go)) {
				fprintf(stderr, "firewire: channel %d: %s\n", s.channel, strerror(errno));
				CloseStream(s);
				continue;
			}
			s.begun = true;
		}
	}
}

void FwLinuxNode::IsoListen(uint64_t channels)
{
	for (unsigned i = 0; i < STREAMS; i++)
		if (rx_[i].fd >= 0) {
			if (channels >> rx_[i].channel & 1)
				channels &= ~(1ull << rx_[i].channel);
			else
				CloseStream(rx_[i]);
		}
	// A context of the Mac's for every channel at once is a bus analyser's: not for this
	for (unsigned ch = 0, i = 0; ch < 64; ch++) {
		if (!(channels >> ch & 1))
			continue;
		while (i < STREAMS && rx_[i].fd >= 0)
			i++;
		if (i == STREAMS || fd_ < 0 || !OpenStream(rx_[i], false, ch, 0))
			break;
	}
}

// Gives Linux back the slots the Mac has taken the packets out of
void FwLinuxNode::Refill(Stream &s)
{
	if (s.completed - s.taken > SLOTS * 3 / 4) {        // the Mac does not keep up
		const uint32_t n = s.completed - s.taken - delay_ / 2;
		stats.receive_dropped += n;
		s.taken += n;
		s.anchored = false;
	}
	while (s.queued - s.taken < SLOTS) {
		const unsigned first = s.queued % SLOTS;
		unsigned n = SLOTS - (s.queued - s.taken);
		if (n > SLOTS - first)
			n = SLOTS - first;
		uint32_t control[SLOTS];
		for (unsigned i = 0; i < n; i++)
			control[i] = SLOT | FW_CDEV_ISO_HEADER_LENGTH(8u) | ((first + i) % 8 == 7 ? FW_CDEV_ISO_INTERRUPT : 0);
		struct fw_cdev_queue_iso q;
		memset(&q, 0, sizeof q);
		q.packets = ptr(control);
		q.data = ptr(s.map + first * SLOT);
		q.size = n * 4;
		const int done = ioctl(s.fd, FW_CDEV_IOC_QUEUE_ISO, &q);
		if (done <= 0)
			return;
		s.queued += (unsigned)done;
	}
}

// Packets reach the Mac as far apart as they were on the real bus, a fixed
// time later.
bool FwLinuxNode::IsoSend(uint32_t cycle, unsigned n, FwIsoPacket *p, void *)
{
	const uint32_t at = (cycle >> 25) * 8000 + (cycle >> 12 & 0x1fff);
	if (n == 0) {
		scan_ = 0;
		step_++;
	}
	while (scan_ < STREAMS) {
		Stream &s = rx_[scan_++];
		if (s.fd < 0 || s.completed == s.taken)
			continue;
		const unsigned slot = s.taken % SLOTS;
		const uint16_t bus = (uint16_t)((s.stamp[slot] >> 13) * 8000 + (s.stamp[slot] & 0x1fff));
		const uint32_t reserve = delay_ / 2;
		if (s.anchored && step_ < BEHIND && last_step_ < BEHIND && s.completed - s.taken > reserve + 64) {
			s.anchored = false;                     // the Mac has lost cycles: see below
			stats.receive_dropped += s.completed - s.taken - reserve;
		}
		if (s.anchored && (uint32_t)(bus + STAMPS - s.before) % STAMPS > 800)
			s.anchored = false;                     // the device had stopped
		if (!s.anchored) {
			// Not while the Mac is catching up after a late tick, or that
			// delay would stay for good. What came before now is let go.
			if (s.completed - s.taken < reserve || !Settled())
				continue;
			if (s.completed - s.taken > reserve + 8) {
				s.taken = s.completed - reserve;
				scan_--;                            // look at this stream again
				continue;
			}
			s.anchored = true;
			s.mac0 = at;
			s.bus0 = bus;
		}
		const uint32_t due = (uint32_t)(bus + STAMPS - s.bus0) % STAMPS;
		const uint32_t gone = (at + CYCLES - s.mac0) % CYCLES % STAMPS;
		if ((gone + STAMPS - due) % STAMPS >= STAMPS / 2)
			continue;                               // not yet
		s.before = bus;
		s.taken++;
		const uint32_t h = s.header[slot];
		if (h >> 16 > SLOT) {
			stats.receive_dropped++;
			continue;
		}
		p->channel = h >> 8 & 63;
		p->tag = h >> 14 & 3;
		p->sy = h & 15;
		p->speed = 2;
		p->len = (uint16_t)(h >> 16);
		p->data = s.map + slot * SLOT;
		stats.received++;
		return true;
	}
	return false;
}

/* --- time ------------------------------------------------------------------
 * The two buses' cycles must come at the same pace, or packets pile up on
 * one side and run out on the other. The Mac's clock therefore follows the
 * real cycle timer, by changing its rate a little and never by a step. */

uint64_t FwLinuxNode::Clock()
{
	const int64_t t = (int64_t)monotonic() - clock_local_;
	return (uint64_t)(clock_bus_ + t + (clock_rate_ ? t / 1000 * clock_rate_ / 1000000 : 0));
}

void FwLinuxNode::SampleClock()
{
	struct fw_cdev_get_cycle_timer2 c;
	memset(&c, 0, sizeof c);
	const uint64_t now = monotonic();
	if (now < clock_next_)
		return;
	clock_next_ = now + 100000000u;
	c.clk_id = CLOCK_MONOTONIC;
	if (ioctl(fd_, FW_CDEV_IOC_GET_CYCLE_TIMER2, &c))
		return;
	const int64_t local = c.tv_sec * 1000000000ll + c.tv_nsec;
	const uint32_t cycle = (c.cycle_timer >> 25) * 8000 + (c.cycle_timer >> 12 & 0x1fff);
	const uint64_t ticks = (c.cycle_timer & 0xfff) * 125000ull / 3072;
	if (!clock_set_) {
		// Until now this was plain local time; go on from there
		clock_set_ = true;
		clock_last_ = cycle;
		clock_real_ = ticks;
		clock_offset_ = (int64_t)Clock() - ((int64_t)now - local) - (int64_t)clock_real_;
		return;
	}
	clock_real_ = clock_real_ / 125000 * 125000 + (uint64_t)((cycle + CYCLES - clock_last_) % CYCLES) * 125000u + ticks;
	clock_last_ = cycle;
	const int64_t mine = (int64_t)Clock() - ((int64_t)monotonic() - local);
	int64_t error = (int64_t)clock_real_ + clock_offset_ - mine;
	if (error > 1000000 || error < -1000000) {
		// The timer was set anew, or this program stood still
		clock_offset_ -= error;
		error = 0;
	}
	clock_freq_ += error / 40;                      // billionths, for errors in ns
	int64_t rate = clock_freq_ + error / 2;
	const int64_t most = 500000;
	if (clock_freq_ > most) clock_freq_ = most;
	if (clock_freq_ < -most) clock_freq_ = -most;
	if (rate > 2 * most) rate = 2 * most;
	if (rate < -2 * most) rate = -2 * most;
	const uint64_t then = monotonic();
	const int64_t t = (int64_t)then - clock_local_;
	clock_bus_ += t + (clock_rate_ ? t / 1000 * clock_rate_ / 1000000 : 0);
	clock_local_ = (int64_t)then;
	clock_rate_ = rate;
}
