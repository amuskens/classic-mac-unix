# The desktop SDK: applications outside this tree

The native desktop's clients (Terminal, Preview, Expedition, the clock)
are all compiled into the one `desk` binary. The SDK lets a program that
lives somewhere else be a client too. It is the client library those
programs already use, `libdesk.a`, with its headers, a makefile fragment
and an example. It builds for 68k and for 32-bit PowerPC.

This is the first step of a larger plan (see [What is missing](#what-is-missing)).

## Build the SDK

In the Linux build container (`apple-linux-build`), once per architecture
into the same directory:

```sh
make -C desktop sdk OBJ=/work/desk-obj SDK=/work/sdk
make -C desktop sdk OBJ=/work/desk-ppc SDK=/work/sdk \
     DESK_CROSS=powerpc-linux-gnu- CPUFLAGS=-mcpu=powerpc
```

The PowerPC line needs `gcc-powerpc-linux-gnu`, which the `copland-ppc-cd`
image has and `apple-linux-build` does not.

```
sdk/app.mk                          include this from your Makefile
sdk/include/desk/desk.h             includes the rest
sdk/include/desk/*.h                gfx, deskc, deskproto, controls, prefs, clip, alert
sdk/lib/m68k-linux-gnu/libdesk.a    built with -m68030: runs on every supported 68k Mac
sdk/lib/powerpc-linux-gnu/libdesk.a
sdk/examples/hello/
```

`desk` links the same `libdesk.a`, so an outside application runs the code
that the built-in clients run.

## Write an application

[hello.c](../desktop/sdk/examples/hello/hello.c) is a complete one: a
window with a line of text, a checkbox and a button.

```make
APP  = hello
SRCS = hello.c
include /work/sdk/app.mk
```

```sh
make                      # build/m68k/hello
make DESK_ARCH=powerpc    # build/powerpc/hello
```

The result is one static binary. `make install` puts it where the
desktop finds it (see [Installing an application](#installing-an-application)).

How a client works is in [desktop.md](desktop.md), sections 2 to 4. In short:

- `desk_connect` and `desk_window` give you a window. The desktop draws
  its frame, title bar and close box. The contents are a buffer of 8-bit
  palette indices that you share with the desktop.
- Draw into the buffer with `gfx.h` and call `desk_damage` with the
  rectangle you changed. There is no floating point and no back buffer.
- `desk_next_event` blocks until the user does something. Pass a timeout
  only while you have something to animate: an idle application should
  cost nothing.
- `controls.h` draws and tracks buttons, checkboxes, radio buttons, popup
  menus and lists. You describe the controls afresh for each draw and each
  event; the library keeps no pointers.
- `desk_edit` says which Edit menu commands apply; they arrive as
  `DESK_EV_MENU` events.
- `desk_menu` gives the window up to three menus of its own after Edit
  (see [Menus](#menus)).
- `prefs.h` holds the user's settings (highlight colour, date and time
  format). The library keeps them current.

`libdesk` is GPL version 2 or later, and an application links it
statically, so an application you distribute must be under a compatible
licence.

## Menus

A window has File and Edit from the desktop, and up to three menus of
its own after them, shown while it is in front:

```c
DeskMenuItem items[] = {
	{"Show the Time", SHOW_TIME, 'T', DESK_MI_ENABLED | (show_time ? DESK_MI_CHECKED : 0)},
	{"-"},
	{"Reset", RESET, 0, can_reset ? DESK_MI_ENABLED : 0},
};
desk_menu(w, 0, "Clock", items, 3);
```

- Call `desk_menu` again whenever an item changes, for example after each
  draw. It sends nothing if the menu is the same as last time.
  `n = 0` removes the menu.
- A pick arrives as a `DESK_EV_MENU` event. `desk_menu_cmd(&event)` gives
  your `cmd` (0 to 16383), or -1 for the desktop's own commands such as
  Copy.
- `key` is a letter or digit: Command and that key picks the item. The
  desktop keeps Q, W, Z, X, C, V and A for Quit, Close and the Edit
  commands and drops them from your items. A dimmed item's key is
  swallowed, so it does not reach the window as typing.
- Labels are UTF-8 and become MacRoman; characters outside MacRoman
  become `?`. Labels hold 31 bytes, titles 15, and a menu 20 items.
- A menu that changes while it is open changes when it next opens. The
  desktop checks again when the pick is delivered, so a command you have
  just dimmed or removed does not arrive.
- Menus belong to the window: an application with several windows sends
  them for each one.

Two titles and one flag are read specially, so that a window's commands
land where a Mac user looks for them:

- A menu titled `File` (exactly) gets no title of its own. Its items go
  at the top of the desktop's File menu, then a separator, Close Window
  and Quit. Picks, Command keys, dimming and check marks work as in any
  other menu of yours. Your other menus keep their titles after Edit.
- An item with `DESK_MI_ABOUT` in its flags, in any of your menus, is
  shown at the top of the Apple menu, above About This Computer, and not
  in its own menu. Give it a label such as `About Hello...`. Up to two are
  shown.
- While a window that Expedition opened (`DESK_WF_BROWSER`) is in front,
  the File menu begins with the desktop's own New Window (Command-N),
  which starts another Expedition. The window's own items cannot have
  Command-N there; the desktop drops that key from them.
- With the Finder in front, the bar is the Finder's, and none of this
  applies.
- A desktop older than these rules shows a `File` menu as one more title
  after Edit and an About item where it was sent.

```c
DeskMenuItem file[] = {
	{"Save", SAVE, 'S', DESK_MI_ENABLED},
	{"-"},
	{"About Hello...", ABOUT, 0, DESK_MI_ENABLED | DESK_MI_ABOUT},
};
desk_menu(w, 1, "File", file, 3);
```

## Installing an application

An installed application is in the Apple menu, in Applications and the
Dock, and in Finder's Open with menu for the documents it declares. The
desktop finds it through a small file in `/usr/share/desk/apps`, named as
the Apple menu and Finder show it:

```
# /usr/share/desk/apps/Hello
exec /usr/bin/hello
open .hello
```

- `exec` is the program, an absolute path. It starts with no arguments
  from the Apple menu, the Dock or Finder, and with a document's path as
  its one argument when a document opens with it. It runs as the user
  who is logged in.
- `open` lists the documents it takes: four-character Mac file types
  such as `TEXT`, and extensions such as `.md`. A Mac type decides over
  the name, as everywhere in Finder, and `TEXT` also takes untyped `.txt`
  and `.text` files. Up to eight.
- `menu no` leaves it out of the Apple menu, for a program that only
  opens documents.
- Other keys are ignored, so a file written for a later desktop still
  works on this one.
- The icon is the file's resource fork beside it, `.rsrc/Hello`, as for a
  MacBox profile: `ICN#` 128 and, if you have them, `icl8`, `icl4` and
  `ics#` 128. Without one, Finder and the Dock show the generic
  application icon.

The name holds 1 to 31 printable ASCII characters and must not start with
a dot, a hyphen or a space. The Apple menu lists up to 16 applications,
after Clock and before Read Me, by name.

The desktop runs what the file names, so it trusts only root: the folder,
the file and the program must belong to root and must not be writable by
group or others. Anything else is left out, and Finder's Get Info says
why. Install into the root filesystem the image is built from, or as root
on the Mac.

From your Makefile:

```make
APP      = hello
SRCS     = hello.c
APP_NAME = Hello
APP_OPEN = .hello
APP_ICON = hello.r
include /work/sdk/app.mk
```

```sh
make install DESTDIR=/work/rootfs-extra
```

`APP_NAME` defaults to `APP`, and `APP_MENU = no` writes `menu no`.
`APP_ICON` is a Rez source with the icon resources; see
[hello.r](../desktop/sdk/examples/hello/hello.r). Retro68's `Rez` builds
it when it is on the `PATH` or named by `REZ`. The build container has no
Retro68, so there the application is installed without its icon and
`make` says so; build the icon on the host with
`make REZ=/path/to/Rez build/m68k/hello.rsrc` and copy it to
`.rsrc/Hello`.

When Finder opens a document and the user has chosen nothing in Get Info,
Finder's own choices come first: a QuickTime player for movies,
Expedition for web pages, SimpleText for text in Mac Share, Preview for
what it reads. Then comes the first installed application, by name, that
declares the document, before Finder falls back to Text Viewer or Get
Info. An application that declares `TEXT` therefore takes over plain text
files outside Mac Share.

## Tests

| test | what it checks | where it runs |
|---|---|---|
| `make -C desktop test` (`test_sdk`) | the example compiles from the public headers alone, draws, and its checkbox, menu and Quit button work | the host |
| `make -C desktop test` (`test_render`, `test_app_menus`) | the window manager shows a client's menu after Edit, delivers picks and Command keys, dims and checks items, keeps the desktop's keys, and removes the menu; a `File` menu joins the desktop's File menu, an About item heads the Apple menu, an Expedition window's File menu starts with New Window, and the Finder keeps its own menus | the host |
| `make -C desktop test` (`test_render`) | the Apple menu lists registered applications after Clock and a pick sends the right one | the host |
| `make -C desktop test` (`test_finder`, `test_registry`) | the registry reads entries, matches documents as Finder groups them, and refuses entries, programs and folders that are not root's or are writable by others, links, bad names and malformed files | the host |
| `tools/desktop/sdk-test.py` | the example, built outside the tree from a staged SDK and installed with `make install`, starts from the Apple menu, takes clicks, redraws once a second, answers Command-T and its Clock menu, quits, and then opens a `.hello` document from Finder; it leaves screenshots of Applications and the Dock with its icon | QEMU `q800` |

```sh
make install DESTDIR=STAGE            # in the example, with its icon copied to
                                      # STAGE/usr/share/desk/apps/.rsrc/Hello
tools/desktop/sdk-test.py --tree STAGE --add usr/bin/desk=PATH/desk
```

The script appends the staged tree and the named files to the initramfs
as a second archive, all owned by root, so no image has to be rebuilt.

## Size

Measured on 2026-12-23 with GCC 14.2, `-Os`, static glibc, stripped:

| | 68k (`-m68030`) | PowerPC |
|---|---|---|
| `hello` | 665,108 bytes | 922,628 bytes |
| `desk` (server and all built-in clients) | 1,604,576 bytes | 2,146,888 bytes |

`desk` for 68k has the same size and section sizes as before the library
was split out.

A separate static binary does not share its program text with `desk`, as
the built-in clients do (desktop.md, section 1, "One copy of the program
text"). Each outside application that runs therefore costs its own copy of
the C library, the drawing code and the fallback font in memory. How much
of the 665 KB is resident has not been measured. On a 10 or 12 MB machine
this will matter once there are several, and a shared `libdesk.so` is the
likely answer.

## What is missing

- **Menus.** A client cannot use Shift or Option in a key equivalent,
  or have submenus.
- **Installing.** Only root installs applications; there is no
  per-user registry. The built-in clients (Terminal, Expedition, Clock)
  are not in the registry and keep their fixed places in the Apple menu.
  Finder's Open with lists a registered application only for the
  documents it declares, and the Apple menu shows no icons.
- **One event loop and one set of controls.** The built-in clients each
  have their own loop, and scroll bars are implemented three times
  (`controls.c`, `finder.c`, `finder_search.h`). There is no text field
  control that edits by itself.
- **A stable interface.** The headers are the internal ones. They will
  change while the items above are done. An application carries the
  protocol version it was built with (`DESK_PROTO_VERSION`).
- **The Toolbox interface.** The plan is a layer over `libdesk` with the
  Macintosh Toolbox's calls (QuickDraw, the Window, Menu, Control and
  Dialog Managers), so that one source builds with Retro68 into a Mac
  application and with the Linux compilers into a native one for 68k and
  PowerPC. Nothing of it exists yet. Native applications cannot call the
  ROM's own QuickDraw: it is 68k code that needs a whole Mac around it,
  which is what a MacBox is.
- **Hardware.** Nothing here has run on a real Mac, and the PowerPC
  example has only been compiled, not run.
