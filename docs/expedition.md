# Expedition: a small web browser for the native desktop

Expedition is a native desktop application (`deskweb`, part of the `desk`
binary) that reads web pages. It shows the text, links, pictures and forms
of a page and nothing else: it has no JavaScript and no style sheets. Sites
that send their text in the HTML work (Wikipedia, Hacker News, text.npr.org,
lite.cnn.com, Project Gutenberg, FrogFind, most documentation). Sites that
build the page with scripts show little or nothing.

## Using it

Click the globe in the Dock, choose **Expedition** from the top-left menu,
or run `deskweb [ADDRESS or FILE]` from Terminal. Double-click a `.html` or
`.htm` file in Finder to read it in Expedition (in Finder, **Command-I >
Open with** can send web pages elsewhere instead, such as Text Viewer for
the HTML source). A classic Mac `TEXT` file with such a name opens as
text, like any other `TEXT` file. Type an address or some words in the address field and
press Return. A name without `http://` is tried over HTTPS first and then
over plain HTTP. Words that are not an address are searched for.

| action | keys | toolbar |
|---|---|---|
| go to the address field | Command-L | click the field |
| back, forward | Command-[, Command-] | **<**, **>** |
| reload | Command-R | **Reload** |
| stop loading | Command-. or Escape | **Stop** |
| home page | | **Home** |
| scroll | arrow keys, Space, Page Up, Page Down, Home, End, the wheel | scroll bar |
| next field of a form | Tab | click the field |
| copy the address or a field, paste | Command-C, Command-V | Edit menu |
| close | Command-W | close box |

The Dock's Expedition tile comes right after Terminal's. It starts
Expedition, or brings its front window forward; every Expedition window
belongs to it, whatever page it shows. Its menu opens a new window and
lists the open ones.

Click a link to follow it. The line at the bottom of the window shows where
a link leads while the pointer is over it, and what the network is doing
while a page loads. Forms with text fields, checkboxes, radio buttons, menus
and buttons can be filled in and sent. Back and Forward show the copy that
was read before, at the place where you left it.

## What it does and does not do

| | |
|---|---|
| Pages | HTML in UTF-8, Latin-1 or Windows-1252, and plain text. Characters outside MacRoman become their nearest ASCII form or `?`. |
| Text | Headings, paragraphs, bold, italic (slanted from the plain font), underline, strike-through, lists, block quotes, rules and preformatted text. One font in two sizes. |
| Tables | Not laid out as tables. Each row becomes a line and each cell follows the one before it. |
| Pictures | PNG, JPEG, GIF (first frame) and BMP, through [Preview](preview.md)'s decoders, dithered to the screen's colours. At most 64 a page. SVG, WebP and AVIF are not fetched; the picture's description is shown in a box. |
| Security | HTTPS with the certificates in `/etc/ssl/certs/ca-certificates.crt`. A server whose certificate cannot be checked is refused and no request is sent to it. There is no way to override this. |
| Cookies | Kept in `~/.config/expedition/cookies`. Delete the file to forget them. |
| Local files | `file:///path` in the address field, or a file's path after `deskweb`. A page from the network cannot open a `file:` link. |
| Not there | JavaScript, CSS, frames, video and sound, downloads, text selection in the page, bookmarks, tabs, printing, proxies. |

Searches go to [FrogFind](http://frogfind.com/), a service run by someone
else that returns results as plain HTML. It is reached over plain HTTP, so
the words you search for can be read on the way. The larger search engines
answered Expedition's requests with a test for robots that needs scripts.
`WEB_SEARCH` in `desktop/src/web.h` names the service.

## Memory

A page's text, layout and pictures may use a quarter of the memory that is
available when the window opens, at least 512 KB and at most 6 MB. A page
that needs more is cut off with a note at its end, and its later pictures
are left out. History keeps 24 pages and drops the stored copies of the
oldest first when the budget is short.

The network helper is a second process of about 820 KB on disk. It runs
only while a page or picture is being fetched.

## How it is built

| file | part |
|---|---|
| `desktop/src/web_url.c` | Addresses: resolving a link against its page, escaping, what was typed. |
| `desktop/src/web_html.c` | A tolerant one-pass HTML reader. It produces a flat list of items (words, breaks, pictures, controls) with a style and a link each, not a tree. |
| `desktop/src/web_layout.c` | Breaks the items into lines for a width, draws them and finds what is under the pointer. |
| `desktop/src/web.c` | The view: toolbar, address field, scrolling, history, forms. It has no file descriptors and no clock, so the host test drives it whole. |
| `desktop/src/web_fetch.c`, `web_app.c` | Starting the helper and reading its reply without blocking; the window and its event loop. |
| `tools/expedition/fetch.c` | `/usr/libexec/expedition-fetch`, the helper: one request with libcurl. |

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
redirects. Set `EXPEDITION_FETCH` to use another program in its place.

The helper runs as the session user with that user's rights. It is not in
a [sandbox](sandbox.md).

## Tests

`make -C desktop test` runs `test_web`: addresses, the reader on the pages
in `desktop/tests/web/`, layout at several widths, truncated and damaged
input (300 rounds), and the whole view with a stand-in for the network:
typing, the HTTPS-then-HTTP fallback, a failure, pictures, scrolling, an
anchor, a form, history, a timed redirect, the clipboard, a small window
and a 1-bit screen. It writes pictures of the window to `desktop/obj/shots`.

`python3 tools/expedition/qemu-test.py [--online]` boots the desktop on a
QEMU Quadra 800, starts Expedition from the menu and reads a page with a
picture from a server on the host. It checks that a server with a
self-signed certificate is refused before any request. `--online` also
reads https://example.com/ and a Wikipedia article. Results go to
`out/expedition`.

## Measured

On 23 December 2026, QEMU Quadra 800 with 64 MB, 640x480 in 256 colours:
all steps passed. `deskweb` used 1.6 MB of resident memory with the test
page and its picture and 5.4 MB with the Wikipedia article "Mac (computer)"
and its pictures. In the m68k `desk` the browser's code is about 45 KB.
QEMU is far faster than a real 68k Mac: these runs say nothing about how
long a TLS handshake or a JPEG takes on a 68030. Expedition has not been
run on a real Mac yet.
