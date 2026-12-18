/*
 * rtb_proto.h - Remote Toolbox protocol (docs/remote-toolbox.md).
 *
 * Shared by three programs, so it is plain C89 with no includes:
 *   - macbox (macbox/basilisk/rtb_macbox.cpp): the socket server and the
 *     .LinuxToolbox Mac driver;
 *   - the Linux command-line tools (macbox/mactool.c: macalert, macask,
 *     macdialog, macfile, maccopy, macpaste);
 *   - the Mac agent "Linux Toolbox" (tools/toolbox/, Retro68).
 *
 * One message ("frame") is a 20-byte header followed by a payload of
 * fields. Everything is big-endian (m68k on both sides; the Linux tools
 * write it byte by byte anyway). On the Linux socket, strings are UTF-8
 * with LF line ends; macbox converts every string field to MacRoman with
 * CR line ends before the Mac sees it, and back on the way out.
 *
 *   header  +0  u32 magic    RTB_MAGIC ('MTBX')
 *           +4  u16 version  RTB_VERSION
 *           +6  u16 type     RTB_T_* (requests) / RTB_T_REPLY / RTB_T_CANCEL
 *           +8  u32 id       request id (chosen by the sender of a request,
 *                            echoed in its reply)
 *           +12 i32 status   0 or RTB_E_* in replies; 0 in requests
 *           +16 u32 length   payload bytes, at most RTB_MAX_PAYLOAD
 *   payload: fields, each  u16 tag, u16 len, len bytes (no padding).
 *           Tags below 0x40 are strings, 0x40..0x7F integers or binary.
 */
#ifndef RTB_PROTO_H
#define RTB_PROTO_H

#define RTB_MAGIC		0x4D544258UL	/* 'MTBX' */
#define RTB_VERSION		1
#define RTB_HDR			20
#define RTB_MAX_PAYLOAD	(256UL * 1024)	/* clipboard frames */
#define RTB_MAX_UI_PAYLOAD	8192		/* everything that goes to the Mac agent */
#define RTB_MAX_STRING	2048			/* one string field (message text) */
#define RTB_MAX_SHORT	255				/* labels, button titles, edit-field values */
#define RTB_MAX_BUTTONS	4
#define RTB_MAX_ITEMS	12				/* macdialog: text + fields + checkboxes */

/* Message types. 1-15: UI requests (go to the Mac agent);
   32-47: handled by macbox itself; 64+: control. */
#define RTB_T_ALERT		1
#define RTB_T_ASK		2
#define RTB_T_DIALOG	3
#define RTB_T_FILE_OPEN	4
#define RTB_T_FILE_SAVE	5
#define RTB_T_CLIP_SYNC	6		/* macbox -> agent only: come to the front (the old front
								   application exports its private scrap), read the scrap
								   (the Linux text goes in), go back (the application gets
								   it with its resume event) */
#define RTB_T_OPEN_DOCS	7		/* macbox -> agent only: the Finder opened documents whose
								   application has an app Mac (docs/app-macs.md section 6).
								   Fields: AEDATA, AEREFCON (the launch's Apple event, flat),
								   APPVREF, APPDIR, NAME (the application). The agent posts
								   the event to itself and answers with a DOC field per
								   document on the shared folder; it opens the others in the
								   local application itself (after RTB_CS_PASS) */
#define RTB_T_CATALOG 11 /* visible applications on the startup disk */
#define RTB_T_LAUNCH 10 /* Finder open by absolute Mac path */
#define RTB_T_PANEL 9 /* open a named System 7 Control Panel */
#define RTB_T_APPLE 8 /* select a named entry in the System 7 Apple menu */
#define RTB_T_CLIP_SET	32
#define RTB_T_CLIP_GET	33
#define RTB_T_PING		34		/* reply: RTB_F_AGENT (u16 1/0), RTB_F_VERSION */
#define RTB_T_REPLY		64
#define RTB_T_CANCEL	65		/* macbox -> Mac agent: drop request <id> */

#define RTB_IS_UI(t)	((t) >= 1 && (t) <= 15)

/* Field tags: strings (< 0x40) */
#define RTB_F_TEXT		0x01	/* main message / prompt */
#define RTB_F_INFO		0x02	/* secondary (smaller) text */
#define RTB_F_TITLE		0x03	/* window title (movable dialog) */
#define RTB_F_BUTTON	0x04	/* button title; repeatable, in order */
#define RTB_F_DEFTEXT	0x05	/* initial text of the edit field (ASK) */
#define RTB_F_VALUE		0x06	/* reply: edit-field / checkbox value, in item order */
#define RTB_F_LABEL		0x07	/* DIALOG: static text item */
#define RTB_F_FIELD		0x08	/* DIALOG: edit field: "label\0default" */
#define RTB_F_CHECK		0x09	/* DIALOG: checkbox: "label" (see RTB_F_CHECKED) */
#define RTB_F_NAME		0x0A	/* FILE_SAVE: default file name */
#define RTB_F_PATH		0x0B	/* reply: Linux path (macbox fills it in) */
#define RTB_F_MACPATH	0x0C	/* reply: Mac path, "Volume:Folder:File" */
#define RTB_F_CLIPTEXT	0x0D	/* CLIP_SET / CLIP_GET reply: the text */
#define RTB_F_COMP		0x0E	/* agent reply: one path component, root first, repeatable */
#define RTB_F_DIR		0x0F	/* FILE_*: start folder, a Linux path under the shared folder */
#define RTB_F_DOC		0x10	/* OPEN_DOCS reply: a document on the shared folder, its Mac
								   path "Volume:Folder:File" (MacRoman; Mac names have no ':') */
/* integers / binary (>= 0x40) */
#define RTB_F_BUTTONIDX	0x40	/* u16: reply: 0-based index of the button */
#define RTB_F_DEFAULT	0x41	/* u16: index of the default button (Return) */
#define RTB_F_CANCELIDX	0x42	/* u16: index of the cancel button (Esc, Cmd-.), 0xFFFF none */
#define RTB_F_ICON		0x43	/* u16: RTB_ICON_* */
#define RTB_F_TIMEOUT	0x44	/* u32: seconds until the dialog gives up (0 = never) */
#define RTB_F_CHECKED	0x45	/* u16: initial state of the preceding RTB_F_CHECK */
#define RTB_F_FILETYPE	0x46	/* u32 OSType filter (FILE_OPEN), up to 4 */
#define RTB_F_FSID		0x47	/* u16: agent reply: file system id of the volume */
#define RTB_F_AGENT		0x48	/* u16: PING reply: 1 if the Mac agent is running */
#define RTB_F_VERSIONF	0x49	/* u16: PING reply: protocol version */
#define RTB_F_CLIPTYPE	0x4A	/* u32 OSType of the clipboard data ('TEXT' only for now) */
#define RTB_F_PASSWORD	0x4B	/* reserved: ASK with masked typing (not implemented) */
#define RTB_F_AEDATA	0x4C	/* OPEN_DOCS: the Apple event's message buffer (binary) */
#define RTB_F_AEREFCON	0x4D	/* u32 OPEN_DOCS: its eventRefCon */
#define RTB_F_APPVREF	0x4E	/* u16 OPEN_DOCS: the application's FSSpec: vRefNum */
#define RTB_F_APPDIR	0x4F	/* u32 OPEN_DOCS: ... parID (NAME: its name) */
#define RTB_F_LOCAL		0x50	/* u16 OPEN_DOCS reply: documents opened in the local application */

#define RTB_IS_STRING_TAG(t)	((t) < 0x40)

#define RTB_ICON_NONE		0
#define RTB_ICON_NOTE		1
#define RTB_ICON_CAUTION	2
#define RTB_ICON_STOP		3

/* Reply status codes (negative; also the exit-code table in mactool.c) */
#define RTB_OK				0
#define RTB_E_PROTO		(-1)	/* malformed frame or field */
#define RTB_E_VERSION	(-2)	/* unsupported protocol version */
#define RTB_E_TYPE		(-3)	/* unknown request type */
#define RTB_E_TOOBIG	(-4)	/* payload or a field over its limit */
#define RTB_E_NOAGENT	(-5)	/* the Mac agent is not running / did not answer */
#define RTB_E_BUSY		(-6)	/* too many requests queued */
#define RTB_E_TIMEOUT	(-7)	/* the dialog's timeout ran out */
#define RTB_E_CANCELLED	(-8)	/* cancelled (client went away, Mac quit) */
#define RTB_E_NOTSHARED	(-9)	/* the chosen file is not in the shared folder */
#define RTB_E_EMPTY		(-10)	/* the clipboard holds no text */
#define RTB_E_MAC		(-11)	/* a Toolbox call failed (memory, ...) */
#define RTB_E_PERM		(-12)	/* peer not allowed */

/* .LinuxToolbox driver (Mac side). csParam offsets, as for .LinuxPTY. */
#define RTB_DRVR_NAME	"\p.LinuxToolbox"
#define RTB_CS_VERSION	300		/* Status: +10 'LTB1', +14 u16 protocol, +16 u32 max frame */
#define RTB_CS_NEXT		301		/* Status: +2 buf.l +6 len.l +14 flags.w -> +10 count.l (0: nothing);
						   flags bit 0: CANCEL frames only (a dialog is up)
						   flags bit 1: agent handles OPEN_DOCS */
#define RTB_NEXT_OPEN_DOCS 2
#define RTB_CS_REPLY	310		/* Control: +2 buf.l +6 len.l */
#define RTB_CS_REGISTER	311		/* Control: the agent is running */
#define RTB_CS_GOODBYE	312		/* Control: the agent quits; open requests fail */
#define RTB_CS_LOG		313		/* Control: +2 buf.l +6 len.l: a line for macbox's log */
#define RTB_CS_PASS		314		/* Control: the agent launches an application itself: the next
						   _Launch (within 3 s) is not diverted (OPEN_DOCS) */
#define RTB_DRVR_SIG	0x4C544231UL	/* 'LTB1' */

#endif
