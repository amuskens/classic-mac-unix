// QEMU guestfwd connects to this private Unix socket. No TCP listener on
// the host. A microphone request additionally needs host user consent.
#import <AppKit/AppKit.h>
#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>
#include <stdatomic.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

enum { frames = 368, slots = 8 };
static AudioQueueRef output, input;
static AudioQueueBufferRef buffers[slots];
static _Atomic bool busy[slots];
// Low bits: 0 unasked, 1 waiting, 2 granted, 3 denied. Upper bits change
// on each new desktop handshake, including switches within a running VM.
static _Atomic unsigned consent;
static uint8_t capture[slots][frames];
static _Atomic unsigned head, tail;
static AudioStreamBasicDescription fmt = {
	.mSampleRate = 22050, .mFormatID = kAudioFormatLinearPCM,
	.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked,
	.mBytesPerPacket = 2, .mFramesPerPacket = 1, .mBytesPerFrame = 2,
	.mChannelsPerFrame = 1, .mBitsPerChannel = 16
};

static void played(void *ctx, AudioQueueRef q, AudioQueueBufferRef b)
{
	for (int i = 0; i < slots; i++)
		if (b == buffers[i]) busy[i] = false;
}

static bool speakers(void)
{
	if (AudioQueueNewOutput(&fmt, played, NULL, NULL, NULL, 0, &output)) return false;
	for (int i = 0; i < slots; i++)
		if (AudioQueueAllocateBuffer(output, frames * 2, &buffers[i])) return false;
	return true;
}

static void play(const uint8_t *samples)
{
	for (int i = 0; i < slots; i++) {
		if (atomic_exchange(&busy[i], true)) continue;
		AudioQueueBufferRef b = buffers[i];
		int16_t *p = b->mAudioData;
		for (int j = 0; j < frames; j++) p[j] = (samples[j] - 128) * 256;
		b->mAudioDataByteSize = frames * 2;
		if (AudioQueueEnqueueBuffer(output, b, 0, NULL)) busy[i] = false;
		else AudioQueueStart(output, NULL);
		break;
	}
}

static void captured(void *ctx, AudioQueueRef q, AudioQueueBufferRef b,
		     const AudioTimeStamp *time, UInt32 packets, const AudioStreamPacketDescription *desc)
{
	unsigned h = head;
	if (h - tail < slots && b->mAudioDataByteSize == frames * 2) {
		const int16_t *p = b->mAudioData;
		for (int i = 0; i < frames; i++) capture[h % slots][i] = (p[i] >> 8) + 128;
		head = h + 1;
	}
	AudioQueueEnqueueBuffer(q, b, 0, NULL);
}

static void requestAccess(void)
{
	unsigned session = consent;
	if (session & 3) return;
	consent = session + 1;
	dispatch_async(dispatch_get_main_queue(), ^{
		if (consent != session + 1) return;
		NSAlert *alert = [[NSAlert alloc] init];
		alert.messageText = @"Allow this Copland session to use the microphone?";
		alert.informativeText = @"Recording apps in this QEMU session can receive microphone audio. Select Off in Copland’s Sound panel to stop sharing.";
		[alert addButtonWithTitle:@"Don’t Allow"];
		[alert addButtonWithTitle:@"Allow"];
		[NSApp activateIgnoringOtherApps:YES];
		if ([alert runModal] != NSAlertSecondButtonReturn) {
			unsigned waiting = session + 1;
			atomic_compare_exchange_strong(&consent, &waiting, session + 3);
			return;
		}
		if (consent != session + 1) return;
		[AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio
				       completionHandler:^(BOOL ok) {
			unsigned waiting = session + 1;
			atomic_compare_exchange_strong(&consent, &waiting, session + (ok ? 2 : 3));
		}];
	});
}

static void stopInput(void)
{
	if (!input) return;
	AudioQueueStop(input, true);
	AudioQueueDispose(input, true);
	input = NULL;
	head = tail = 0;
	memset(capture, 0, sizeof capture);
}

static bool startInput(void)
{
	if (AudioQueueNewInput(&fmt, captured, NULL, NULL, NULL, 0, &input)) return false;
	for (int i = 0; i < 4; i++) {
		AudioQueueBufferRef b;
		if (AudioQueueAllocateBuffer(input, frames * 2, &b) ||
		    AudioQueueEnqueueBuffer(input, b, 0, NULL)) return false;
	}
	return !AudioQueueStart(input, NULL);
}

static void serve(int fd)
{
	uint8_t block[frames + 1];
	size_t have = 0;
	struct pollfd p = {fd, POLLIN, 0};
	while (true) {
		int rc = poll(&p, 1, input ? 250 : -1);
		if (rc < 0 && errno == EINTR) continue;
		if (!rc) { stopInput(); continue; }
		if (rc < 0) break;
		ssize_t n = read(fd, block + have, sizeof block - have);
		if (n <= 0) break;
		have += n;
		if (have < sizeof block) continue;
		have = 0;
		uint8_t op = block[0];
		if (op != 'M') stopInput();
		if (op == 'P' || op == 'M') play(block + 1);
		if (op == 'P') continue;
		memset(block + 1, 128, frames);
		block[0] = '!';
		if (op == '?') {
			consent = (consent & ~3u) + 4;
		} else if (op == 'A') {
			requestAccess();
			block[0] = (consent & 3) == 2 ? 'A' : (consent & 3) == 3 ? 'X' : 'W';
		} else if (op == 'M') {
			if ((consent & 3) == 2 && !input && !startInput()) { stopInput(); consent |= 3; }
			block[0] = (consent & 3) == 2 ? 'M' : 'X';
			unsigned t = tail;
			if (input && t != head) {
				memcpy(block + 1, capture[t % slots], frames);
				tail = t + 1;
			}
		} else if (op != '?') break;
		if (send(fd, block, sizeof block, MSG_DONTWAIT) != sizeof block) break;
	}
	stopInput();
	AudioQueueDispose(output, true);
	close(fd);
}

int main(int argc, char **argv)
{
	@autoreleasepool {
		struct sockaddr_un a = {.sun_family = AF_UNIX};
		if (argc != 2 || strlcpy(a.sun_path, argv[1], sizeof a.sun_path) >= sizeof a.sun_path) return 2;
		signal(SIGPIPE, SIG_IGN);
		int sock = socket(AF_UNIX, SOCK_STREAM, 0);
		if (sock < 0 || !speakers() || bind(sock, (struct sockaddr *)&a, sizeof a) || listen(sock, 1)) return 1;
		int fd = accept(sock, NULL, NULL);
		close(sock);
		unlink(a.sun_path);
		if (fd < 0) return 1;
		[NSApplication sharedApplication];
		[NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
		dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
			serve(fd);
			exit(0);
		});
		[NSApp run];
	}
	return 0;
}
