/*
 *  sf_proxy.h - an application's customised Open and Save dialogs, shown
 *  by a file picker of the host's (docs/native-file-dialogs.md)
 *
 *  The Mac's side of it, for any host: it uses the Mac's memory and traps
 *  (cpu_emulation.h), nothing of Linux or of the desktop, and works on a
 *  real 68k and on an emulated one. The host's Standard File code
 *  (sf_macbox.cpp on Copland OS) decides which calls go to its picker,
 *  shows it and fills in the reply.
 *
 *  Everything here is called on the Mac's thread, inside an EMUL_OP at
 *  task level. A picker on another thread or in another process queues
 *  what the user does until the Mac's thread asks.
 *
 *    SfProxyPrepare   at the call; the layout for the picker, or why not
 *    SfProxyHit       item 0 when the picker is open: the hook runs from
 *                     now on; then for each item of the application's used
 *    SfProxyIdle      a few times a second while the picker is open: the
 *                     hook's null event. Applications finish and correct
 *                     their items there. In an Open dialog the host first
 *                     puts the selected file into the reply record (sfGood
 *                     false), as Standard File does; Photoshop shows that
 *                     file's format. No layout is sent if nothing changed.
 *    SfProxyAccept    Open or Save, the reply filled in: does the hook
 *                     let it through? If not, show the picker again.
 *    SfProxyCancel    the dialog ends without a file
 *    SfProxyEnd       after an accepted choice, or before the hook ran
 *
 *  (C) 2026 apple-linux project, GPL v2 or later (same as Basilisk II).
 */

#ifndef SF_PROXY_H
#define SF_PROXY_H

#include "../sf_layout.h"

struct M68kRegisters;

struct SfProxyHost {
	// Give the picker the layout of request ID: new, or the items' new state
	void (*layout)(uint32 id, const sfl_layout *l);
	// N MacRoman bytes as text for the picker, NUL-terminated, at most SIZE bytes
	void (*text)(char *out, size_t size, const uint8 *mac, size_t n);
	void (*log)(const char *line);
};

struct SfProxyCall {
	int16 dlg_id;		// the application's DLOG
	uint32 hook, data;	// dlgHook and yourDataPtr (Mac addresses)
	bool save;
	const char *name;	// Save: the default name (MacRoman)
};

extern void SfProxyInit(const SfProxyHost *host);
// The application's registers, for its code: at every entry from the Mac
extern void SfProxyEnter(const M68kRegisters *r);
// Read the dialog from the application's resources. NULL, or why the
// Mac's own dialog must be used. Nothing of the application's runs.
extern const char *SfProxyPrepare(const SfProxyCall *c);
extern void SfProxyShow(uint32 id);	// sends the layout: before the picker opens
extern bool SfProxyOn(void);		// this call has a layout
extern bool SfProxyLive(void);		// the application's hook has run
// VALUE is a menu item from 1, NAME the name typed so far (MacRoman)
extern void SfProxyHit(uint32 id, int item, int value, const char *name);
extern void SfProxyIdle(uint32 id);
extern int16 SfProxyAccept(const char *name);	// the hook's answer; 1: let through
extern void SfProxyCancel(void);
extern void SfProxyEnd(void);
extern void SfProxyForget(void);	// the application is gone, its dialog with it

#endif
