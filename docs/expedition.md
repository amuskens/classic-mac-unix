# Expedition: a small web browser for the native desktop

Expedition is a native desktop application (`deskweb`, part of the `desk`
binary) that reads web pages. It shows the text, links, pictures and forms
of a page, in the colours, sizes and alignment its style sheets ask for, and
hides what they hide. It has no JavaScript. Sites
that send their text in the HTML work (Wikipedia, Hacker News, text.npr.org,
lite.cnn.com, Project Gutenberg, FrogFind, most documentation). Sites that
build the page with scripts show little or nothing.

## Using it

Choose **Expedition** from the top-left menu, or run `deskweb [ADDRESS]`
or `deskweb FILE` from Terminal. Type an address or some words in the address field and press
Return. A name without `http://` is tried over HTTPS first and then over
plain HTTP. Words that are not an address are searched for.

| action | keys | toolbar |
|---|---|---|
| go to the address field | Command-L | click the field |
| back, forward | Command-[, Command-] | **<**, **>** |
| reload | Command-R | **Reload** |
| stop loading | Command-. or Escape | **Stop** |
| home page | | **Home** |
| scroll | arrow keys, Space, Page Up, Page Down, Home, End, the wheel | scroll bar |
| next field of a form | Tab | click the field |
| find in the page, find again (back) | Command-F, Command-G (Shift-Command-G), Return in the find field | |
| select text, copy it | drag across it (Shift-click extends), Command-A, Command-C | Edit menu |
| copy the address or a field, paste | Command-C, Command-V | Edit menu |
| bookmark the page, show the bookmarks | Command-D, Command-B | |
| the page's source, and back | Command-U | |
| save the page or file in Downloads | Command-S | |
| close | Command-W | close box |

Click a link to follow it. The line at the bottom of the window shows where
a link leads while the pointer is over it, and what the network is doing
while a page loads. Forms with text fields, checkboxes, radio buttons, menus
and buttons can be filled in and sent. Back and Forward show the copy that
was read before, at the place where you left it.

Command-F puts a find field where the address is. What you type is
looked for at once, without regard to case, and selected where it is
found; Return or Command-G goes on to the next, Shift with either goes
back, and Esc puts the address back. A phrase is found only where the
page has it in one piece of text: not across a link or a change of
style.

Bookmarks are listed on the home page. Command-B shows them with a link
to remove each. They are kept in `~/.config/expedition/bookmarks`, an
address, a tab and a title on each line, which can be edited by hand.

Command-S saves what is in view, exactly as it came, in `~/Downloads`,
named after the last part of its address, with `.html` added to a page
without an ending and a number added if the name is taken. A file
Expedition cannot show (an archive, a PDF) is saved the same way, but
only if all of it came: one fetch may take at most half the page budget
(see Memory), so a large download is refused rather than kept in part.
`view-source:` before an address (Command-U) shows the page's HTML as
text.

## What it does and does not do

| | |
|---|---|
| Pages | HTML in UTF-8, Latin-1 or Windows-1252, and plain text. Characters outside MacRoman become their nearest ASCII form or `?`. |
| Text | Headings, paragraphs, bold, italic (slanted from the plain font), underline, strike-through, lists, block quotes, rules and preformatted text. One font in two sizes. |
| Style sheets | See below. |
| Tables | Laid out in columns: each column as wide as its contents want, shared out when the window is narrower, with `colspan`, `width`, `cellpadding`, `border`, `align`, `valign`, `bgcolor` and captions, and tables in cells six deep. Not `rowspan`, nor CSS widths, borders or `display: table`. A table that cannot fit the window, or has more than 64 columns, has its cells set one after another. |
| Pictures | PNG, JPEG, GIF (first frame) and BMP, through [Preview](preview.md)'s decoders, dithered to the screen's colours. At most 64 a page. SVG, WebP and AVIF are not fetched; the picture's description is shown in a box. |
| Security | HTTPS with the certificates in `/etc/ssl/certs/ca-certificates.crt`. A server whose certificate cannot be checked is refused and no request is sent to it. There is no way to override this. |
| Confinement | Expedition shuts itself in before it reads a page: it can reach a few folders and no programs, and only its helper reaches the network. See [Confinement](#confinement). |
| Cookies | Kept in `~/.config/expedition-cookies/cookies`, a folder of their own that only the helper can reach. Delete the file to forget them. A jar an earlier Expedition kept in `~/.config/expedition/cookies` is moved there at the first start. |
| Local files | `file:///path` or a path in the address field, for files in `~/Documents`, `~/Downloads`, `~/Desktop`, `~/Public` and `/usr/share/doc`; `deskweb FILE` for a file anywhere ([Local files](#local-files)). A page from the network cannot open a `file:` link. |
| Not there | JavaScript, CSS layout (columns, floats, flex, grid, positions), web fonts, frames, video and sound, large downloads, tabs, printing, proxies. Finder does not open `.html` files with it yet. |

Searches go to [FrogFind](http://frogfind.com/), a service run by someone
else that returns results as plain HTML. It is reached over plain HTTP, so
the words you search for can be read on the way. The larger search engines
answered Expedition's requests with a test for robots that needs scripts.
`WEB_SEARCH` in `desktop/src/web.h` names the service.

## Style sheets

Expedition reads a page's `<style>` elements, its `<link rel=stylesheet>`
sheets (not alternate ones, and only those whose `media` suits a screen),
`@import` three deep, and `style` attributes. It fetches the sheets before
the pictures and then reads the page again; fields already typed in keep
what was typed.

What it takes from them:

| | |
|---|---|
| Hiding | `display: none`, `visibility: hidden`, and the ways pages hide text for screen readers: absolute positions far off the page, 1-pixel boxes with `clip`, `overflow: hidden` at height 0, `text-indent` of -999px or more, and `font-size: 0`. |
| Look | `color`, `background-color` (painted behind the text), `font-weight`, `font-style`, `text-decoration`, `font-size` in two steps, `text-align`, `text-transform`, `white-space: pre`, `list-style: none`, and `display` block, inline or list-item. Margins and padding of lists and block quotes become their indent. |
| Selectors | Types, classes, ids, `*`, attributes with every operator, descendant, child and both sibling combinators, `:not()`, `:is()` and `:where()` with simple selectors in them, `:first-child`, `:nth-child()`, `:link`, `:root`. A selector that needs what comes later in the page (`:last-child`, `:empty`) or a state Expedition does not have (`:hover`, `:focus`, `::before`) does not match. |
| Rules | Specificity, order and `!important`. `@media` by width (re-applied when the window changes size) and type; `@supports`, `@layer` and `@container` are read as if they held. `var()` from custom properties on `:root`, `html`, `body` or `*`. |

The text colour is kept readable: if it is too close to the background it
becomes black or white, and a background close to the page's is not
painted. On a 1-bit screen the text is black or white on whatever is
behind it.

A sheet is parsed once and only the rules Expedition can use are kept
(Wikipedia's 206 KB sheet becomes about 67 KB). Ten sheets are kept between
pages; together they may use a quarter of the page budget. A sheet that
could not be fetched is remembered as failed for the session.

## Memory

A page's text, layout and pictures may use a quarter of the memory that is
available when the window opens, at least 512 KB and at most 6 MB. A page
that needs more is cut off with a note at its end, and its later pictures
are left out. History keeps 24 pages and drops the stored copies of the
oldest first when the budget is short.

The network helper is a separate program of about 830 KB on disk. It runs
only while a page or picture is being fetched. The starter that runs it
(see [Confinement](#confinement)) is a copy of `deskweb` made before
anything is loaded; it stays for as long as the window does and shares
almost all of its memory with it.

## How it is built

| file | part |
|---|---|
| `desktop/src/web_url.c` | Addresses: resolving a link against its page, escaping, what was typed. |
| `desktop/src/web_html.c` | A tolerant one-pass HTML reader. It produces a flat list of items (words, breaks, pictures, controls) with a style and a link each, not a tree. |
| `desktop/src/web_css.c` | Style sheets: parsing to a compact rule list indexed by id, class and tag, matching against the reader's stack of open elements and their earlier siblings, and the cache of sheets. |
| `desktop/src/web_layout.c` | Breaks the items into lines for a width, sets tables in columns, draws them and finds what is under the pointer. A table's row is one line as tall as the row. |
| `desktop/src/web.c` | The view: toolbar, address field, scrolling, history, forms. It has no file descriptors and no clock, so the host test drives it whole. |
| `desktop/src/web_fetch.c`, `web_app.c` | Asking for a fetch and reading the reply without blocking; the window and its event loop. |
| `desktop/src/web_confine.c`, `web_policy.h` | What `deskweb` and its starter give up, the starter itself, and the self-test. The list of system calls the helper needs, shared with the helper. |
| `desktop/src/confine.c` | Landlock rules and the seccomp filter, with no kernel headers, so that the helper (another C library) and the host test build it too. |
| `tools/expedition/fetch.c` | `/usr/libexec/expedition-fetch`, the helper: one request with libcurl, after it has confined itself. |

The helper is a separate static program so that `desk` does not link TLS.
`tools/linux-apps/expedition.sh` links it against the libcurl 8.23.0,
Mbed TLS 3.6.8 and zlib that `tools/linux-apps/git.sh` builds for Git, so
it is in the image only when the build has `LINUX_APPS=1` (the default).
Without it Expedition still opens `file:` addresses and says that the
network helper is missing for the rest. Those libraries are downloaded by
the build and keep their own licences; none of their code is in this
repository.

The helper takes the address as its argument, `-p` to read a form's body
from standard input, `-j FILE` for the cookie jar and `-a TYPES` for the
Accept header. It writes lines and then the body:

```
stage Looking for example.com...     any number, shown in the status line
status 200
url https://example.com/             after redirects (at most ten)
type text/html; charset=utf-8
                                     an empty line, then the body
```

or `error TEXT` in place of all that. It follows only `http:` and `https:`
redirects. Set `EXPEDITION_FETCH` to use another program in its place; it
must be a static program that lives with the helper's confinement, or
`EXPEDITION_NOSANDBOX=1` must be set too.

## Confinement

Expedition reads whatever a server sends: with hand-written C for HTML,
style sheets and tables, with [Preview](preview.md)'s picture decoders,
and in the helper with libcurl and Mbed TLS. A fault in any of them could
let a page run code of its own in the process that reads it. So that such
a page does not get the user's account, Expedition gives up for good what
it does not need, before it reads anything a page sent. It uses the
kernel's Landlock and seccomp filters ([sandbox.md](sandbox.md) 2.2 and
2.3 describe both on this kernel) and does it itself, as the session user:
nothing here runs as root and root sets nothing up.

Expedition is three processes:

```
deskweb ---- address, pipes ----> starter --- fork, exec ---> helper
   ^                                                            |
   +------------------------ the reply, by a pipe --------------+
```

| process | what it does | when it confines itself |
|---|---|---|
| `deskweb` | The window. Reads pages, style sheets and pictures. | After it has connected to the desktop, made its window and found the file named on its command line; before it reads a page, a local file or the bookmarks. |
| the starter (`expedition-run` in `ps`) | A copy of `deskweb`, forked first of all. Starts one helper for each fetch and ends it. | Before it takes its first request. |
| the helper (`expedition-fetch`) | One request with libcurl. | First thing in `main`, before it looks at its arguments. |

The starter is there because both mechanisms are inherited by every
program a process starts: a helper started by a confined `deskweb` could
make no socket either. The starter is forked while there is nothing to
inherit and takes requests from `deskweb` over a socket pair: an address,
an Accept header, whether a form's body follows, and the pipes for the
body and the reply. It does not trust them. The address must begin with
`http://` or `https://` and hold no control characters, and `deskweb`
chooses neither the program that is run nor the cookie jar. `deskweb`
itself then needs no fork, no exec, no signal and no new socket at all.
The starter waits two seconds for a helper that has closed its pipe and
then kills it.

Each process also sets `NO_NEW_PRIVS`: no set-id program could give it
more rights, if it could run one.

### Files and the network (Landlock)

Every right on files that the kernel's Landlock knows is refused except
where a rule allows it. The kernel here has version 7; on an older one the
rights it lacks are not refused (truncating before 3, TCP before 4,
signals and abstract sockets before 6).

| | `deskweb` | starter | helper |
|---|---|---|---|
| Read files and list folders | `~/Documents`, `~/Desktop`, `~/Public`, `~/Downloads`, `/usr/share/doc`; the file named on the command line and its folder | | |
| Read files | `~/.config/expedition` (the bookmarks) | the helper's program, the files in `/etc`, `/dev/urandom`, the cookie folder | `/etc/ssl/certs/ca-certificates.crt`, `/etc/resolv.conf`, `/etc/hosts`, `/dev/urandom`, the cookie folder |
| Make, write, replace and remove plain files | `~/Downloads`, `~/.config/expedition` | `~/.config/expedition-cookies` | `~/.config/expedition-cookies` |
| Run a program | none | the helper | none |
| Make a folder, a link, a device, a socket or a pipe by name; move a file to another folder | no | no | no |
| Connect by TCP | no | yes | yes |
| Listen on a TCP port | no | no | no |
| Signal a process outside, or reach its abstract Unix socket | no | no (its helpers are inside) | no |

A rule covers a folder and all beneath it. The rules for the user's
folders are made without following symbolic links, as in
[sandbox.md](sandbox.md) (B1): a `~/Downloads` that is a link gets no rule
and cannot be reached. A folder that is not there when Expedition starts
gets none either, so Expedition makes `~/Downloads`, `~/.config/expedition`
and `~/.config/expedition-cookies` at its start.

The starter may read the files in `/etc` rather than three of them: a rule
belongs to the file that is there when it is made, and `/etc/resolv.conf`
may only be written once the network is up. Each helper makes its own
rules for the three files as they are then. What only root can read
(`/etc/shadow`) stays unreadable.

The cookie jar is in a folder of its own, beside the folder with the
bookmarks and not in it, so that `deskweb` cannot read the cookies and the
helper cannot write the bookmarks. The helper's rules are made before it
looks at its arguments: a jar named with `-j` somewhere else can be
neither read nor written.

### System calls (seccomp)

Each process lists the calls it may make. Any other call is not made: the
process gets `ENOSYS` from it and writes `deskweb: the confinement refused
system call N` on standard error (the first twelve times). A process whose
calls are of another architecture is killed. The filter sees numbers, not
what a pointer points to, so which file a call may open is Landlock's
part. The lists are for m68k:

| calls | why | who |
|---|---|---|
| `read`, `write`, `writev`, `close`, `poll`, `ppoll`, `ppoll_time64` | files, pipes and waiting | all |
| `sendto`, `recvfrom`, `sendmsg`, `recvmsg`, `shutdown` | sockets that exist | all |
| `socketcall`, for send, recv, sendto, recvfrom, shutdown, sendmsg and recvmsg only | glibc on m68k sends every socket call through this one: the desktop's socket (each event and each drawn rectangle) and the socket between `deskweb` and the starter. Not socket, bind, connect, listen, accept or socketpair. | `deskweb`, starter |
| `get_thread_area` | m68k keeps the thread pointer in the kernel: every `errno` asks for it | all |
| `clock_gettime`, `clock_gettime64`, `gettimeofday`, `time`, `nanosleep`, `clock_nanosleep`, `clock_nanosleep_time64` | the clock | all |
| `brk`, `mmap2`, `munmap`, `mremap`, `madvise`, `mprotect` | memory, and the window's shared pixels | all |
| `open`, `openat`, only with a mode that has no execute, set-id or sticky bit | files where Landlock allows; a new file can never be a program | all |
| `lseek`, `_llseek`, `fstat64`, `stat64`, `lstat64`, `fstatat64`, `statx`, `fcntl`, `fcntl64` | files | all |
| `rename`, `renameat`, `renameat2`, `unlink`, `unlinkat` | the bookmarks and the cookie jar are written as a new file that takes the old one's place | all |
| `ioctl`, answered with `ENOTTY` | the C library asks whether a file is a terminal; no device is touched | all |
| `pipe`, `pipe2` | the pipes handed to the starter for a fetch; libcurl's wake-up | all |
| `getpid`, `getrandom`, `rt_sigaction`, `rt_sigprocmask`, `rt_sigreturn`, `sigreturn`, `restart_syscall`, `exit`, `exit_group` | the C library | all |
| `socket`, for `AF_INET` and `AF_INET6` only | TCP to servers, UDP to the name server. No Unix socket (the desktop's, a Mac's Remote Toolbox, the print service), netlink or packet socket. | starter, helper |
| `connect`, `bind`, `getsockopt`, `setsockopt`, `getsockname`, `getpeername` | libcurl and the resolver | starter, helper |
| `readv`, `access`, `faccessat`, `eventfd2`, `gettid`, `getuid32`, `geteuid32` | musl, libcurl, Mbed TLS | starter, helper |
| `fchmod`, with the same rule for the mode as `open` | libcurl gives a new cookie jar the old one's mode, and keeps no jar if it may not | starter, helper |
| `fork`, `clone` with the flags of a plain fork, `execve`, `wait4`, `waitid`, `kill`, `dup2`, `dup3` | starting a helper and ending it. Landlock allows one program to be run, and signals only to the helpers. | starter |
| `set_thread_area`, `set_tid_address`, `set_robust_list`, `rseq` | a program's C library as it starts | starter |
| `prctl` for `PR_SET_NO_NEW_PRIVS` only, `seccomp`, `landlock_create_ruleset`, `landlock_add_rule`, `landlock_restrict_self`, `openat2`, `getppid` | the helper confining itself | starter |

A filter is inherited too, so the starter's list holds all that the helper
needs, and the helper then runs under both lists: its own refuses what the
starter needed and it does not (`fork`, `execve`, `kill`, `socketcall` and
the rest of the last three rows). Not in any list: `ptrace`, `mount`,
`chmod` and `chown`, `mkdir`, `symlink`, `link`, `mknod`, `listen`,
`accept`, `socketpair`, `setuid` and its kin, `bpf`, `io_uring`,
namespaces, and every call that is added to Linux later.

The lists were written from the code and then corrected from runs in QEMU
with every refusal logged. A page that leads Expedition down a path those
runs did not take could meet a call that is not listed: that request then
fails, and the line on standard error names the call. The desktop starts
its applications with standard error closed off, so to see the line start
`deskweb` from Terminal.

### Local files

A `file:` address, or a path typed in the address field, opens only in the
folders of the table above. For a file elsewhere Expedition says:
"Expedition may open files only in Documents, Downloads, Desktop and
Public in your home folder, in /usr/share/doc, and beside a file it was
started with. This file is somewhere else, or you may not read it."

`deskweb FILE` opens a file anywhere that the user can read. The name is
resolved before Expedition confines itself, and the file and its folder
(for the pictures and style sheets beside it) are allowed for that run. If
the folder is the home folder or one above it (`/home`, `/`), only the file
itself is allowed. This is the user's choice and a page cannot make it,
but it holds for the whole run: pages read later in that window can reach
that folder too.

### If Expedition cannot confine itself

A kernel without Landlock (not built, or left out of `lsm=`) or without
seccomp filters cannot confine Expedition, and neither can a failure on
the way (no starter, no rule for the helper). Then Expedition fetches
nothing from the network. The home page and the status line say so, with
the reason, and an `http:` or `https:` address is answered with the same
text. Files on the computer still open; `deskweb` is not confined then.
The helper decides for itself in the same way: started on such a kernel
it fetches nothing and answers `error The part of Expedition that reaches
the network could not confine itself (...)`.

`EXPEDITION_NOSANDBOX=1` in the environment runs Expedition and the helper
unconfined, as before: there is no starter and `deskweb` starts the helper
itself. The home page then says that Expedition is not confined.

The lists of system calls are written for m68k. A build for another
processor on Linux (PowerPC) has no confinement and switches the network
off in the same way unless `EXPEDITION_NOSANDBOX=1` is set; that image has
no helper in any case. A build for a system that is not Linux (the host
tests on macOS) leaves all of this out.

### What a page that took over can still do

If a page takes over `deskweb` it can:

- read the files in `~/Documents`, `~/Desktop`, `~/Public`, `~/Downloads`
  and `/usr/share/doc`, the bookmarks, and the folder of a file named on
  the command line;
- send any of that to any server: it can ask the starter for any `http:`
  or `https:` address with any form body, including addresses on this
  computer and the local network;
- change, add and remove plain files in `~/Downloads` and the bookmarks
  (a bookmark could lead to a look-alike of the site it names). It cannot
  make a program there, but it can leave a file that Preview, Finder or a
  Mac, none of them confined like this, is later asked to open;
- learn whether a path exists and its size and dates (`stat` is not
  Landlock's to refuse), but not read it;
- do what any application of the desktop can with its connection: read
  and set the session clipboard, open more windows and title them as it
  likes, come to the front. It cannot ask the desktop to open a document
  or an application (the desktop takes that from Finder and from Macs
  only);
- use up memory, processor time, and the disk through `~/Downloads`: no
  limits are set;
- write to whatever its standard output and error were when it was
  started (a terminal, if it was started from one).

It cannot read the cookie jar, `~/.ssh`, the rest of `~/.config`, dot
files in the home folder, `/etc` or another user's files; cannot write
outside the two folders; cannot start a program, signal or trace a
process, or make a socket.

If a server takes over the helper (through libcurl or Mbed TLS) it can:

- connect by TCP and send UDP to any address the user can reach, including
  services on this computer, and bind UDP ports. It cannot listen for TCP;
- read and rewrite the whole cookie jar, so every site's cookies, and send
  them anywhere;
- read the certificates, `/etc/resolv.conf` and `/etc/hosts`;
- hand `deskweb` any reply it likes for that one request, which `deskweb`
  reads as it reads any page;
- use memory and processor time until the starter ends it: when the page
  is stopped or closed, or two seconds after it closes its pipe.

It cannot read or write any other file of the user, start a program, or
signal anything.

The starter reads only fixed-size messages from `deskweb` and nothing from
the network. Whoever took it over as well could read the files in `/etc`
that the user can read, run the helper, write the cookie folder and reach
the network.

Not done: limits on memory, processor time and disk space; a filter on
where the helper may connect (the loopback and local addresses are
reachable); confining Preview, which opens what Expedition saved.

### Testing it

`deskweb --confine-test` and `/usr/libexec/expedition-fetch
--confine-test`, run as an ordinary user, apply the real confinement in
child processes and then try what must fail (writing a dot file in the
home folder, reading `~/.ssh` and `/etc/shadow`, a socket, `execve` of
`/bin/sh`, a signal to the parent, `ptrace`, a link or a program in
`~/Downloads`) and what must work (a file in `~/Downloads`, the bookmarks,
the cookie jar, a helper started through the starter). Each prints one
`PASS` or `FAIL` line a test and ends with status 0 only if all passed.
With `landlock` or `seccomp` after the option only that layer is applied,
which shows that each refuses its part alone. The tests make a few files
named `confine-test` and remove them.

## Tests

`make -C desktop test` runs `test_web`: addresses, the reader on the pages
in `desktop/tests/web/`, layout at several widths, truncated and damaged
input (300 rounds), style sheets on `style.html` (hiding, selectors,
`var()`, colours, `@media`, `@import`, a failed sheet, 300 rounds of
damaged CSS), tables on `table.html` (columns, spans, a cell's
wrapping, a table in a cell, too narrow, deep and broken tables), and
the whole view with a stand-in for the network:
typing, the HTTPS-then-HTTP fallback, a failure, pictures, scrolling, an
anchor, a form, history, a timed redirect, the clipboard, a small window
and a 1-bit screen; then finding (as typed, again, back, round the end),
selecting by dragging and Shift-click (the window must equal one drawn
afresh), Select All, copying with returns and tabs, the source of a page
in hand and of one fetched, bookmarks (added, listed, removed by their
own link only), and the names pages and files are saved under. It writes pictures of the window to `desktop/obj/shots`.
Nothing is confined in that test. `test_confine` builds the seccomp filter
for each list shape and runs it in a small interpreter: both byte orders,
arguments at either place (the m68k kernel shifts them by one), every
number from 0 to 599, masks and error answers.

`python3 tools/expedition/qemu-test.py [--online]` boots the desktop on a
QEMU Quadra 800. It checks that the kernel has Landlock and seccomp, runs
both self-tests as the logged-in user (whole, and each layer alone),
starts Expedition from the menu, checks that it and its starter are
confined, and reads a page with a picture from a server on the host. It
checks that a cookie jar in the old place is moved and still sent, that a
server with a self-signed certificate is refused before any request, and
that no system call was refused. Then it starts Expedition from a shell,
keeps a bookmark, saves a page, opens a file in `~/Documents`, is refused
`/etc/passwd`, and opens a file named on the command line. `--online` also
reads https://example.com/ (with the helper alone and in the confined
browser) and a Wikipedia article. Results go to `out/expedition`.

`--no-landlock` boots the same kernel with `lsm=capability` instead, and
checks that the helper and Expedition fetch nothing and say why, and that
`EXPEDITION_NOSANDBOX=1` brings the network back. Results go to
`out/expedition-no-landlock`.

## Measured

On 23 December 2026, QEMU Quadra 800 with 64 MB, 640x480 in 256 colours,
Linux 6.18.68 with Landlock version 7: all 30 steps passed with
`--online`, and all 8 with `--no-landlock`. The self-tests passed whole
(54 lines for `deskweb`, 30 for the helper) and with each layer alone.
No system call was refused while browsing. `deskweb` used 1.8 MB of
resident memory with the test page and its picture and 5.7 MB with the
Wikipedia article "Mac (computer)" and its pictures; the starter showed
0.8 MB, nearly all of it pages it shares with `deskweb`. In the m68k
`desk` the browser's code is about 108 KB, of which the confinement and
its self-test are 17 KB; the helper is 830 KB.

What confining costs, in QEMU only: `deskweb` and its starter confined
themselves in 14 ms and the helper in 3 ms; ten fetches of the test page
by the helper took 0.21 s confined and 0.15 s with
`EXPEDITION_NOSANDBOX=1`, one run each. Every system call of a confined
process also runs its filter, or is answered from the kernel's cache for
calls that are simply allowed ([sandbox.md](sandbox.md) 2.3); that cost
was not measured apart.

QEMU is far faster than a real 68k Mac: these runs say nothing about how
long confining, a TLS handshake or a JPEG takes on a 68030. Expedition
has not been run on a real Mac yet, confined or not.
