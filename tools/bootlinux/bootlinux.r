/* Boot Linux needs almost no memory: leave it all to Penguin (min 2 MB,
   preferred 6 MB), which matters on an 8 MB SE/30 in 24-bit mode. */
#include "Processes.r"
#include "Retro68.r"

resource 'SIZE' (-1) {
	reserved, ignoreSuspendResumeEvents, reserved, cannotBackground,
	needsActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
	ignoreChildDiedEvents, is32BitCompatible, notHighLevelEventAware,
	onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
	reserved, reserved, reserved,
	64 * 1024,
	64 * 1024
};
