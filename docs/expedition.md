# Expedition: a small web browser for the native desktop

Expedition is a native desktop application (`deskweb`, part of the `desk`
binary) that reads web pages. It shows the text, links, pictures and forms
of a page, in the colours, sizes and alignment its style sheets ask for, and
hides what they hide. It has no JavaScript. Sites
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
| find in the page, find again (back) | Command-F, Command-G (Shift-Command-G), Return in the find field | |
| select text, copy it | drag across it (Shift-click extends), Command-A, Command-C | Edit menu |
| copy the address or a field, paste | Command-C, Command-V | Edit menu |
| bookmark the page, show the bookmarks | Command-D, Command-B | |
| the page's source, and back | Command-U | |
| save the page or file in Downloads | Command-S | |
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

Command-F puts a find field where the address is. What you type is
looked for at once, without regard to case, and selected where it is
found; Return or Command-G goes on to the next, Shift with either goes
back, and Esc puts the address back. A phrase is found only where the
page has it in one piece of text: not across a link or a change of
style. Copy takes at most what the clipboard holds, about 60 KB; the
rest of a longer selection is left out. Pressing a link ends the
selection, and so does the page being laid out again when its style
sheets come (the find field stays open: Return finds again).

Bookmarks are listed on the home page. Command-B shows them with a link
to remove each; those links work only from that list, so a page from
the network cannot remove a bookmark. They are kept in
`~/.config/expedition/bookmarks`, an address, a tab and a title on each
line, which can be edited by hand. A line without a title, as a page
without one is bookmarked, is listed by its address. A file larger than
256 KB is not written again when the bookmarks change, so that what
Expedition did not read is not lost.

Command-S saves what is in view, exactly as it came, in `~/Downloads`,
named after the last part of its address, with `.html` added to a page
without an ending and a number added if the name is taken. A file
Expedition cannot show (an archive, a PDF) is saved the same way, but
only if all of it came: one fetch may take at most half the page budget
(see Memory), so a large download is refused rather than kept in part.
`view-source:` before an address (Command-U) shows the page's HTML as
text; Command-S saves that source the same way, and not if it was cut
short.

## What it does and does not do

| | |
|---|---|
| Pages | HTML in UTF-8, Latin-1 or Windows-1252, and plain text. Characters outside MacRoman become their nearest ASCII form or `?`. |
| Text | Headings, paragraphs, bold, italic (slanted from the plain font), underline, strike-through, lists, block quotes, rules and preformatted text. One font in two sizes. |
| Style sheets | See below. |
| Tables | Laid out in columns: each column as wide as its contents want, shared out when the window is narrower, with `colspan`, `width`, `cellpadding`, `border`, `align`, `valign`, `bgcolor` and captions, and tables in cells six deep. Not `rowspan`, nor CSS widths, borders or `display: table`. A table that cannot fit the window, or has more than 64 columns, has its cells set one after another. |
| Pictures | PNG, JPEG, GIF (first frame) and BMP, through [Preview](preview.md)'s decoders, dithered to the screen's colours. At most 64 a page. SVG, WebP and AVIF are not fetched; the picture's description is shown in a box. |
| Security | HTTPS with the certificates in `/etc/ssl/certs/ca-certificates.crt`. A server whose certificate cannot be checked is refused and no request is sent to it. There is no way to override this. |
| Cookies | Kept in `~/.config/expedition/cookies`. Delete the file to forget them. |
| Local files | `file:///path` in the address field, a file's path after `deskweb`, or a bookmark. A page from the network cannot open a `file:` address, nor its `view-source:`, by a link or by a refresh. |
| Not there | JavaScript, CSS layout (columns, floats, flex, grid, positions), web fonts, frames, video and sound, large downloads, tabs, printing, proxies. |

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
| Rules | Specificity, order and `!important`. `@media` by width and type; when the window's width crosses a width the page's sheets or `media` attributes name, the page is read again, keeping what was typed and the pictures that came; `@supports`, `@layer` and `@container` are read as if they held. `var()` from custom properties on `:root`, `html`, `body` or `*`. |

The text colour is kept readable: if it is too close to the background it
becomes black or white, and a background close to the page's is not
painted. On a 1-bit screen the text is black or white on whatever is
behind it.

A sheet is parsed once and only the rules Expedition can use are kept
(Wikipedia's 206 KB sheet becomes about 67 KB). Ten sheets are kept between
pages; together they may use a quarter of the page budget. The page's own
`<style>` sheets share an eighth of it and are dropped once the page is
read. A sheet that
could not be fetched is remembered as failed for the session. A page from
the network never gets a sheet from a `file:` address, even one an earlier
local page left in the cache.

Matching is bounded, because a few hundred bytes of selectors can ask for
a great deal of work: each element may cost at most 20000 tests of a
compound selector against it or the elements around it, and a page about
4 million. A search through an attribute's text (`[a*=b]`, `[a~=b]`)
counts for more, by the length of the text. An element past its share
gets no more rules. Once a page has used its share, the rest of it gets
only the rules of a single compound selector (`.menu`, `p.note`, `#nav`),
which is what most rules that hide things are, and past twice the share
none (`style` attributes still count).

Two things keep ordinary pages well under the bound. Each element carries
a small filter of the tags, ids and classes of the elements enclosing it,
so a rule such as `.nav a` costs one test on a link that is not inside
`.nav`, however deep the link is. And with only descendant combinators
left in a selector, the nearest ancestor that fits decides. A page does
reach the bound when many rules with enclosing parts nearly match
thousands of deeply nested elements: 200 such rules on 4000 links nested
40 deep, for example.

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
| `desktop/src/web_css.c` | Style sheets: parsing to a compact rule list indexed by id, class and tag, matching against the reader's stack of open elements and their earlier siblings, and the cache of sheets. |
| `desktop/src/web_layout.c` | Breaks the items into lines for a width, sets tables in columns, draws them and finds what is under the pointer. A table's row is one line as tall as the row. |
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
input (300 rounds), style sheets on `style.html` (hiding, selectors,
`var()`, colours, `@media`, `@import`, a failed sheet, 300 rounds of
damaged CSS; then values at the edges of 32-bit arithmetic, selectors
written to make the matcher work, too many `<style>` sheets, a cached
`file:` sheet named by a network page, and the page read again as the
window's width crosses an `@media` width), tables on `table.html`
(columns, spans, a cell's wrapping, a table in a cell, too narrow, deep
and broken tables), and the whole view with a stand-in for the network:
typing, the HTTPS-then-HTTP fallback, a failure, pictures, scrolling, an
anchor, a form, history, a timed redirect, the clipboard, a small window
and a 1-bit screen; then finding (as typed, again, back, round the end),
selecting by dragging and Shift-click (the window must equal one drawn
afresh), Select All, copying with returns and tabs, the source of a page
in hand and of one fetched, bookmarks (added, listed, removed by their
own link only), and the names pages and files are saved under. Then
the edges: a copy longer than the clipboard, a page in one tall table
row and a view crowded with links (every piece of a selection drawn,
and a drag equal to a redraw), a pressed link in a selection, the find
field and the address drawn as keys move the caret, style sheets that
come after a find, bookmark files edited by hand, lists and titles that
grow when written as HTML, untitled pages, `file:` bookmarks, network
pages that try to reach a file, its source or the remove links, a
source asked for and then given up, and sources cut short. It writes
pictures of the window to `desktop/obj/shots`.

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
