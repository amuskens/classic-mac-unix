// MacBox Sound Manager backend. All guest memory and Toolbox operations
// run on the Mac thread. The desktop input thread only posts PCM blocks.
#include "sysdeps.h"
#include "cpu_emulation.h"
#include "main.h"
#include "macos_util.h"
#include "audio.h"
#include "audio_defs.h"
#include "prefs.h"
#include "snapshot.h"
#include "../../desktop/src/deskproto.h"
#include "audio_pace.h"
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>

// The lean level-1 handler (docs/performance-030.md, "The level-1 handler
// with the sound silent"): emul_op.cpp calls AudioInterrupt() only with
// sound open and NubusPassthroughInterrupt() only with a slot interrupt
// pending, and tests the rarer interrupt flags only when one is set;
// AudioInterrupt() returns before building a block when nothing plays or
// records; timer.cpp keeps the earliest Time Manager task between ticks.
// Off: MACBOX_LEAN_IRQ=0, /etc/macbox/no-lean-irq or the boot word
// nomacleanirq. Read once, before main(), so that every file sees one value.
static bool lean_irq_init()
{
	const char *e = getenv("MACBOX_LEAN_IRQ");
	if (e && !strcmp(e, "0")) return false;
	if (access("/etc/macbox/no-lean-irq", F_OK) == 0) return false;
	char line[1024];
	int fd = open("/proc/cmdline", O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		ssize_t n = read(fd, line, sizeof line - 1);
		close(fd);
		if (n > 0) {
			line[n] = 0;
			for (char *w = strtok(line, " \n"); w; w = strtok(NULL, " \n"))
				if (!strcmp(w, "nomacleanirq")) return false;
		}
	}
	return true;
}
bool macbox_lean_irq = lean_irq_init();

extern bool DeskPlayback(const desk_pcm &);
extern int InstallSoundDriver(uint32 *);
static const uint32 rate = 22050u << 16;
static uint32 volume = 0x01000100, speaker = 0x01000100;
static bool muted, speaker_muted;
static int unit = -1;
static uint32 driver, read_pb, read_dce;
static bool registered, attempted, paused;
static const unsigned slots = 8;
static desk_pcm input[slots];
static unsigned head, tail;

// Playback counters for the SIGUSR2 sample (SoundReport). Only the Mac
// thread writes them. A stream is pulled once per 60 Hz interrupt, so a
// gap between pulls longer than one period is a block the Sound Manager
// never produced: the desktop and driver run dry however they schedule.
static struct {
	uint32 pulls, late, missed, empty, partial, sent, refused;
	uint32 max_gap_us, last_gap_us;
	uint64 last_ns;
} play;

static uint64 audio_ns()
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64)t.tv_sec * 1000000000u + t.tv_nsec;
}

static uint64 count_pull()
{
	const uint64 period = 1000000000u / 60;
	uint64 now = audio_ns();
	play.pulls++;
	if (play.last_ns) {
		uint64 gap = now - play.last_ns;
		play.last_gap_us = (uint32)(gap / 1000);
		if (play.last_gap_us > play.max_gap_us) play.max_gap_us = play.last_gap_us;
		if (gap > period * 3 / 2) {
			play.late++;
			play.missed += (uint32)((gap + period / 2) / period) - 1;
		}
	}
	play.last_ns = now;
	return now;
}

// Sound by the sample clock (audio_pace.h): at most PACE_MAX blocks per
// interrupt. pace_enabled is read once in AudioInit.
static const unsigned PACE_MAX = 3;
static bool pace_enabled;
static AudioPace pace;
// main_macbox.cpp: waiting for the next tick while sound plays
extern bool sound_wait_enabled;
extern uint32 sound_wait_count, sound_wait_timeouts, sound_wait_ready;

// Called from the SIGUSR2 sampler on the Mac thread: no locks needed.
// "missed blocks" counts interrupts that came late; with pacing on, the
// blocks are still produced afterwards ("paced extra") unless a stall
// passed 50 ms ("debt dropped", in frames).
int SoundReport(char *buf, int size)
{
	return snprintf(buf, size, "  sound: %s pulls %u late %u missed blocks %u (max gap %u us, last %u us)"
		" empty %u partial %u sent %u refused %u; pace %s extra %u skipped %u debt dropped %u;"
		" sound wait %s waits %u timeouts %u ready %u\n",
		AudioStatus.num_sources > 0 ? "playing" : "idle", play.pulls, play.late, play.missed,
		play.max_gap_us, play.last_gap_us, play.empty, play.partial, play.sent, play.refused,
		pace_enabled ? "on" : "off", pace.extra, pace.skipped, pace.dropped,
		sound_wait_enabled ? "on" : "off", sound_wait_count, sound_wait_timeouts, sound_wait_ready);
}

static bool in_ram(uint32 p, uint32 n)
{
	return p >= 0x100 && p < RAMSize && n <= RAMSize - p;
}

void AudioInit()
{
	AudioStatus = {rate, 8, 1, 0, 0};
	audio_component_flags = cmpWantsRegisterMessage | k8BitRawOut;
	audio_sample_rates.push_back(rate);
	audio_sample_sizes.push_back(8);
	audio_channel_counts.push_back(1);
	audio_frames_per_block = DESK_FRAMES;
	audio_open = getenv("MACBOX_DESKTOP") && !PrefsFindBool("nosound");
	const char *p = getenv("MACBOX_AUDIO_PACE");
	pace_enabled = (!p || strcmp(p, "0")) && access("/etc/macbox/no-audio-pace", F_OK) != 0;
}
// The desktop has no speaker and no audio bridge (DESK_WELCOME
// no_sound_out; every 68030 Mac). Called by DeskVideoInit, after AudioInit
// and before the Mac boots: no sound driver, as with "nosound", so the
// guest Sound Manager does not mix blocks nobody hears. Sound input goes
// too (it is only the desktop's test tone on such a machine).
// MACBOX_SOUND_ANYWAY=1 keeps the driver, to compare the cost.
void AudioDeskNoOutput()
{
	if (!audio_open) return;
	const char *keep = getenv("MACBOX_SOUND_ANYWAY");
	if (keep && !strcmp(keep, "1")) {
		fprintf(stderr, "macbox: the desktop has no sound output; MACBOX_SOUND_ANYWAY=1: Mac sound stays on\n");
		return;
	}
	audio_open = false;
	fprintf(stderr, "macbox: the desktop has no sound output: Mac sound is off\n");
}
void AudioExit() { audio_open = false; }
void audio_enter_stream() {}
void audio_exit_stream() {}
bool audio_set_sample_rate(int index) { return index == 0; }
bool audio_set_sample_size(int index) { return index == 0; }
bool audio_set_channels(int index) { return index == 0; }
bool audio_get_main_mute() { return muted; }
uint32 audio_get_main_volume() { return volume; }
bool audio_get_speaker_mute() { return speaker_muted; }
uint32 audio_get_speaker_volume() { return speaker; }
void audio_set_main_mute(bool m) { muted = m; }
void audio_set_main_volume(uint32 v) { volume = v; }
void audio_set_speaker_mute(bool m) { speaker_muted = m; }
void audio_set_speaker_volume(uint32 v) { speaker = v; }

void SoundInstallDriver()
{
	read_pb = 0;
	registered = attempted = false;
	unit = audio_open ? InstallSoundDriver(&driver) : -1;
}

void SoundSignIn(M68kRegisters *saved)
{
	if (unit < 0 || attempted || !HasMacStarted() || (uint32)saved >= RAMSize ||
	    (ReadMacInt16((uint32)saved - 2) & 0x0700)) return;
	attempted = true;
	// SPBSignInDevice(~unit, driverName), Pascal calling convention.
	static const uint16 code[] = {0x554f, 0x3f01, 0x2f08, 0x203c, 0x030c, 0x0014,
				      0xa800, 0x301f, 0x4e75};
	M68kRegisters r = {};
	r.d[0] = 80;
	Execute68kTrap(0xa71e, &r);
	uint32 addr = r.a[0];
	if (!addr) return;
	M68kRegisters a = {};
	WriteMacInt32(addr + ioNamePtr, driver + 18);
	r.a[0] = addr;
	Execute68kTrap(0xa000, &r); // Open the driver before registration
	if ((int16)r.d[0]) {
		r.a[0] = addr;
		Execute68kTrap(0xa01f, &r);
		return;
	}
	Host2Mac_memcpy(addr, code, sizeof code);
	FlushCodeCache(Mac2HostAddr(addr), sizeof code);
	r.a[0] = driver + 18;
	r.d[1] = ~unit;
	Execute68k(addr, &r);
	bool ok = !(int16)r.d[0];
	r.a[0] = addr;
	Execute68kTrap(0xa01f, &r);
	if (!ok) return;
	registered = true;
	// System 7 still prefers its built-in hardware driver for a nil or empty
	// device name. Redirect just that SPBOpenDevice argument, leaving
	// named devices and all other SoundDispatch calls unchanged.
	a.d[0] = 0xa800;
	Execute68kTrap(0xa746, &a);
	uint32 original = a.a[0];
	// SetToolTrapAddress would limit the redirect to the signing-in process.
	// Only patch the classic Toolbox table if it matches GetToolTrapAddress.
	const uint32 sound_dispatch = 0x0e00;
	if (!original || ReadMacInt32(sound_dispatch) != original) return;
	a.d[0] = 8;
	Execute68kTrap(0xa71e, &a);
	uint32 tramp = a.a[0];
	if (!tramp) return;
	WriteMacInt16(tramp, 0x71f1);
	WriteMacInt16(tramp + 2, 0x4ef9); // jmp original
	WriteMacInt32(tramp + 4, original);
	FlushCodeCache(Mac2HostAddr(tramp), 8);
	WriteMacInt32(sound_dispatch, tramp);
	fprintf(stderr, "macbox: Sound Input Manager registered .LinuxAudio\n");
}

bool SoundActive(void) { return read_pb || AudioStatus.num_sources > 0; }

bool SoundSave(SnapBuf &b)
{
	if (SoundActive()) {
		snapshot_refusal = "sound stream active";
		return false;
	}
	b.u32(unit); b.u32(driver); b.u8(registered);
	b.u32(volume); b.u32(speaker); b.u8(muted); b.u8(speaker_muted);
	return true;
}
bool SoundRestore(SnapReader &r)
{
	unit = r.u32(); driver = r.u32(); registered = attempted = r.u8();
	volume = r.u32(); speaker = r.u32(); muted = r.u8(); speaker_muted = r.u8();
	return unit == -1 || (audio_open && unit >= 48 && in_ram(driver, 94));
}

void DeskCapture(const desk_pcm &b)
{
	unsigned h = __atomic_load_n(&head, __ATOMIC_RELAXED);
	if (b.frames != DESK_FRAMES || h - __atomic_load_n(&tail, __ATOMIC_ACQUIRE) >= slots) return;
	input[h % slots] = b;
	__atomic_store_n(&head, h + 1, __ATOMIC_RELEASE);
}

static void record_tick()
{
	unsigned t = __atomic_load_n(&tail, __ATOMIC_RELAXED);
	if (t == __atomic_load_n(&head, __ATOMIC_ACQUIRE)) return;
	uint32 pb = read_pb;
	uint32 p = ReadMacInt32(pb + ioBuffer), count = ReadMacInt32(pb + ioReqCount);
	uint32 done = ReadMacInt32(pb + ioActCount);
	int err = 0;
	if (!in_ram(p, count) || done > count) err = -50;
	else {
		unsigned n = count - done;
		if (n > DESK_FRAMES) n = DESK_FRAMES;
		Host2Mac_memcpy(p + done, input[t % slots].samples, n);
		done += n;
		WriteMacInt32(pb + ioActCount, done);
	}
	__atomic_store_n(&tail, t + 1, __ATOMIC_RELEASE);
	if (err || done == count) {
		M68kRegisters r = {};
		r.a[0] = pb;
		r.a[1] = read_dce;
		r.d[0] = err;
		read_pb = 0;
		Execute68k(ReadMacInt32(0x8fc), &r); // JIODone
	}
}

// One pull of the guest Sound Manager mixer into block. False when the
// mixer is gone (the stream stopped during an earlier pull).
static bool pull_block(desk_pcm &block)
{
	if (AudioStatus.num_sources <= 0 || !AudioStatus.mixer || !in_ram(audio_data, SIZEOF_adat))
		return false;
	M68kRegisters r = {};
	r.a[0] = audio_data + adatStreamInfo;
	r.a[1] = AudioStatus.mixer;
	Execute68k(audio_data + adatGetSourceData, &r);
	uint32 info = ReadMacInt32(audio_data + adatStreamInfo);
	if (in_ram(info, scd_buffer + 4) && !muted && !speaker_muted) {
		uint32 n = ReadMacInt32(info + scd_sampleCount), p = ReadMacInt32(info + scd_buffer);
		if (n > DESK_FRAMES) n = DESK_FRAMES;
		if (!n) play.empty++;
		else if (n < DESK_FRAMES) play.partial++;
		if (n && in_ram(p, n)) {
			block.frames = n;
			Mac2Host_memcpy(block.samples, p, n);
			unsigned v = volume & 0xffff, s = speaker & 0xffff;
			if (v > 256) v = 256;
			if (s > 256) s = 256;
			for (unsigned i = 0; i < n; i++)
				block.samples[i] = 128 + ((int(block.samples[i]) - 128) * int(v*s) >> 16);
		}
	}
	return true;
}

static void send_block(desk_pcm &block)
{
	if (!block.frames && !block.capture) return;
	block.h = {DESK_PCM, sizeof block, 0};
	if (DeskPlayback(block)) play.sent += block.frames != 0;
	else play.refused += block.frames != 0;
}

void AudioInterrupt()
{
	if (!audio_open) return;
	// Nothing plays and nothing records: what the code below would do
	// without building and zeroing a block it would not send.
	if (macbox_lean_irq && !(read_pb && !paused) && AudioStatus.num_sources <= 0) {
		play.last_ns = 0;
		pace.stop();
		return;
	}
	desk_pcm block = {};
	if (read_pb && !paused) {
		record_tick();
		block.capture = read_pb != 0;
	}
	bool playing = AudioStatus.num_sources > 0 && AudioStatus.mixer && in_ram(audio_data, SIZEOF_adat);
	if (!playing) {
		play.last_ns = 0;
		pace.stop();
		send_block(block);
		return;
	}
	uint64 now = count_pull();
	// By the sample clock: the blocks owed since the last interrupt, at
	// most PACE_MAX (50 ms). Off (MACBOX_AUDIO_PACE=0): one per interrupt.
	unsigned blocks = pace_enabled ? pace.step(now, 22050, DESK_FRAMES, PACE_MAX) : 1;
	for (unsigned i = 0; i < blocks; i++) {
		if (i) block = desk_pcm();
		if (!pull_block(block)) break;
		send_block(block);
		// An empty pull: the mixer has nothing now (a channel held open
		// in silence, as HyperCard does). More pulls this interrupt would
		// only cost CPU.
		if (!block.frames) break;
	}
	if (!blocks) send_block(block);	// a capture request still goes out
}

int16 SoundInOpen(uint32, uint32) { return audio_open ? noErr : -23; }
int16 SoundInClose(uint32, uint32) { read_pb = 0; return noErr; }

int16 SoundInPrime(uint32 pb, uint32 dce)
{
	if (!in_ram(pb, 44) || read_pb || (ReadMacInt16(pb + 6) & 0x200)) return -50;
	fprintf(stderr, "macbox: audio read %lu bytes\n", (unsigned long)ReadMacInt32(pb + ioReqCount));
	if (!in_ram(ReadMacInt32(pb + ioBuffer), ReadMacInt32(pb + ioReqCount))) return -50;
	WriteMacInt32(pb + ioActCount, 0);
	read_pb = pb;
	read_dce = dce;
	paused = false;
	__atomic_store_n(&tail, __atomic_load_n(&head, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
	return 1; // queued, completed by JIODone
}

int16 SoundInControl(uint32 pb, uint32)
{
	if (!in_ram(pb, 36)) return -50;
	uint16 code = ReadMacInt16(pb + csCode);
	if (code == 1) { read_pb = 0; return noErr; }
	if (code != 2) return -231;
	uint32 sel = ReadMacInt32(pb + csParam);
	uint16 val = ReadMacInt16(pb + csParam + 4);
	switch (sel) {
	case siCloseDriver: case siInitializeDriver: read_pb = 0; return noErr;
	case FOURCC('p','a','u','s'): paused = val != 0; return noErr;
	case siNumberChannels: return val == 1 ? noErr : -50;
	case siSampleSize: return val == 8 ? noErr : -50;
	case siSampleRate: return ReadMacInt32(pb + csParam + 4) == rate ? noErr : -50;
	case FOURCC('c','o','m','p'):
		return ReadMacInt32(pb + csParam + 4) == FOURCC('N','O','N','E') ? noErr : -50;
	case FOURCC('l','m','e','t'):
	case FOURCC('q','u','a','l'):
	case FOURCC('u','s','e','r'): return noErr;
	default: return -231;
	}
}

int16 SoundInStatus(uint32 pb, uint32)
{
	if (!in_ram(pb, 36)) return -50;
	if (ReadMacInt16(pb + csCode) != 2) return -231;
	uint32 sel = ReadMacInt32(pb + csParam);
	uint32 dst = ReadMacInt32(pb + csParam + 4);
	uint32 val = 0, len = 2;
	switch (sel) {
	case siChannelAvailable: case siSampleSizeAvailable: case siSampleRateAvailable: {
		if (!in_ram(dst, 6)) return -50;
		M68kRegisters r = {};
		unsigned width = sel == siSampleRateAvailable ? 4 : 2;
		r.d[0] = width;
		Execute68kTrap(0xa122, &r); // NewHandle for the caller's SoundInfoList
		uint32 h = r.a[0];
		if (!in_ram(h, 4) || !in_ram(ReadMacInt32(h), width)) return memFullErr;
		if (width == 4) WriteMacInt32(ReadMacInt32(h), rate);
		else WriteMacInt16(ReadMacInt32(h), sel == siChannelAvailable ? 1 : 8);
		WriteMacInt16(dst + sil_count, 1);
		WriteMacInt32(dst + sil_infoHandle, h);
		len = 0;
		break;
	}
	case siDeviceName:
		if (!in_ram(dst, 8)) return -50;
		Host2Mac_memcpy(dst, "\007Copland", 8);
		len = 0;
		break;
	case siNumberChannels: case FOURCC('a','s','y','n'): case FOURCC('d','c','o','n'): val = 1; break;
	case siSampleSize: val = 8; break;
	case FOURCC('c','m','f','a'): val = 1; break; // no compression
	case FOURCC('d','b','i','n'): val = DESK_FRAMES; len = 4; break; // mono 8-bit bytes
	case siSampleRate: val = rate; len = 4; break;
	case FOURCC('c','o','m','p'): val = FOURCC('N','O','N','E'); len = 4; break;
	case FOURCC('l','m','e','t'): case FOURCC('t','w','o','s'): case FOURCC('c','o','n','t'): break;
	default: return -231;
	}
	if (len && !in_ram(dst, len)) return -50;
	// Results are written to the supplied buffer. No inline bytes to copy.
	WriteMacInt32(pb + csParam, 0);
	if (len == 2) WriteMacInt16(dst, val);
	if (len == 4) WriteMacInt32(dst, val);
	return noErr;
}

void SoundDefault(uint32 sp)
{
	if (!registered || unit < 0 || !in_ram(sp, 16)) return;
	uint32 name = ReadMacInt32(sp + 10);
	if (!name || (in_ram(name, 1) && !ReadMacInt8(name)))
		WriteMacInt32(sp + 10, driver + 18);
}
