# Expedition: a small web browser for the native desktop

Expedition is a native desktop application (`deskweb`, part of the `desk`
binary) that reads web pages. It shows the text, links, pictures and forms
of a page, in the colours, sizes and alignment its style sheets ask for, and
hides what they hide. It has no JavaScript. Sites
that send their text in the HTML work (Wikipedia, Hacker News, text.npr.org,
lite.cnn.com, Project Gutenberg, FrogFind, most documentation). Sites that
build the page with scripts show little or nothing; for those Expedition
offers a link to read the page through FrogFind (see Reading).

## Using it

Choose **Expedition** from the top-left menu, or run `deskweb [ADDRESS]`
from Terminal. Type an address or some words in the address field and press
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
| reader view, on and off | Command-E | |
| the page in view through FrogFind | Shift-Command-E | |
| pictures off and on | Command-I | |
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

## Reading

**The reader view** (Command-E) shows the page again, from the copy in
hand, without its furniture. It belongs to the window and stays on for
every page that follows, by a link, Back or the address field, until
Command-E is pressed again. The address field shows the page's own
address, and the status line says that the view is on.

- If the page marks its main part with `<article>`, `<main>` or
  `role="main"`, only that part is shown (the first such element, and any
  after it that is not inside it).
- Left out everywhere, also inside the main part: `<nav>`, `<aside>` and
  `<footer>`, the roles `navigation`, `complementary`, `contentinfo` and
  `search`, and elements whose class or id has a word that begins with
  menu, navbar, navbox, navigat, sidebar, footer, cookie, consent, banner,
  share, sharing, social, related, promo, newsletter, advert or sponsor,
  or is the word nav. A name that tells of furniture elsewhere
  (`has-sidebar`, `no-banner`, `menu-open`) does not count, an id counts
  only on `div`, lists, tables, cells and forms (elsewhere it is often made
  from a heading), and a heading is never left out.
- If the page marks no main part, `<header>` and `role="banner"` are left
  out as well, and so is what turns out to be a list of links when its end
  is read: a list, table or cell with three links or more in which three
  quarters of the text is links, any other block with five, and a form
  with less than 300 characters of text. A table with a border, a caption
  or heading cells is a table of data: it and what is in it stay. A block
  of pictures without text stays.

Titles, headings, paragraphs, the pictures in what is kept and tables of
data stay as they are, in the page's own colours. The view never leaves a
page empty. Text that is left out is counted: if less than 200 characters
are kept, or less than a tenth of the text in a marked main part, or less
than a quarter on a page without one, the page is read once more with
less left out, and in the end whole. The status line then says that the
reader view would leave too little. Front pages that are lists of
headlines (Hacker News, lite.cnn.com) are shown whole for this reason. It
is a set of rules and not a judgement: a list of links that belongs to the
text (a "See also" list on a page without `<main>`) is left out with the
menus, and Command-E brings it back.

The view is decided while the page is read, in the one pass that reads it;
there is no tree and no second copy. An element that is furniture is not
set at all, and a block that proves to be a list of links is taken off the
end of the item list again. A page that falls back is read two or three
times. On the host that builds Expedition, reading a long article in the
reader view took as long as reading it whole (a Wikipedia article, 8 ms
either way), a news article a seventh longer for a quarter of the memory,
and a front page that falls back a little more than twice as long. That
shows the cost
relative to an ordinary reading; it is not a measurement of a 68k Mac.

**Pages that need scripts.** Expedition runs none, so what a page puts in
`<noscript>` is shown as ordinary text. A page is taken to be built by
scripts if it has `<script>` or `<noscript>` and fewer than 60 characters
of text outside `<noscript>`, at most one picture and no form field, or if
it is shorter than 600 characters and names JavaScript with a word such as
enable, require or disabled. Such a page gets a notice at its top with the
link **Read this page through FrogFind**. Shift-Command-E opens the page
in view through FrogFind whatever it is.

[FrogFind](http://frogfind.com/) is a service run by someone else. Its
reader fetches a page on its own server and sends back the text as plain
HTML. Expedition asks for `http://frogfind.com/read?a=` followed by the
page's address, escaped (checked against the links in FrogFind's own
results on 23 December 2026; `read.php?a=` is sent on to it). What this
means:

- FrogFind sees the full address of the page, and so can anyone on the
  network between, because FrogFind is reached over plain HTTP. An
  address can hold a search, a session or a name. Expedition therefore
  goes there only by a click on the notice or by Shift-Command-E, never by
  itself.
- The page's site sees FrogFind's server and not this computer. Cookies
  for the site are not sent, so a page behind a login does not come.
- A link from outside FrogFind gets a page that names the address and
  asks for one more click (**Continue >**). FrogFind says it keeps robots
  off that way; Expedition does not step over it.
- The notice is not shown on files (FrogFind cannot fetch them) nor on
  FrogFind's own pages.

**Pictures off** (Command-I). No picture is fetched; each shows its
description in a box, as a picture of a kind Expedition cannot show does,
or the word Picture if it has none. A click on a box fetches that one
picture; if the picture is a link, the next click follows the link.
Command-I again fetches the ones that wait. The choice is kept in
`~/.config/expedition/prefs` as the line `pictures off` or `pictures on`.
The file is written when the choice changes and can be edited by hand;
other lines are passed over.

Whether pictures are on or off, a picture whose stated width or height is
three pixels or less is not fetched, nor is one whose address has one of
the parts in the `trackers` table of `desktop/src/web_reader.c` (Google
Analytics and Tag Manager, DoubleClick, the Facebook pixel, Scorecard
Research, Quantserve, WordPress.com statistics, Bing, Twitter and LinkedIn
counters, Matomo, and names like `/pixel.gif`). The table is short on
purpose. It is not a blocker of advertising.

## What it does and does not do

| | |
|---|---|
| Pages | HTML in UTF-8, Latin-1 or Windows-1252, and plain text. Characters outside MacRoman become their nearest ASCII form or `?`. |
| Text | Headings, paragraphs, bold, italic (slanted from the plain font), underline, strike-through, lists, block quotes, rules and preformatted text. One font in two sizes. |
| Style sheets | See below. |
| Tables | Laid out in columns: each column as wide as its contents want, shared out when the window is narrower, with `colspan`, `width`, `cellpadding`, `border`, `align`, `valign`, `bgcolor` and captions, and tables in cells six deep. Not `rowspan`, nor CSS widths, borders or `display: table`. A table that cannot fit the window, or has more than 64 columns, has its cells set one after another. |
| Pictures | PNG, JPEG, GIF (first frame) and BMP, through [Preview](preview.md)'s decoders, dithered to the screen's colours. At most 64 a page. SVG, WebP and AVIF are not fetched; the picture's description is shown in a box. Command-I turns pictures off; counting pixels are never fetched (see Reading). |
| Security | HTTPS with the certificates in `/etc/ssl/certs/ca-certificates.crt`. A server whose certificate cannot be checked is refused and no request is sent to it. There is no way to override this. |
| Cookies | Kept in `~/.config/expedition/cookies`. Delete the file to forget them. Only the site in view gets them: see Cookies below. |
| Local files | `file:///path` in the address field. A page from the network cannot open a `file:` link. |
| Not there | JavaScript (scripts are neither fetched nor run), CSS layout (columns, floats, flex, grid, positions), web fonts, frames, video and sound, large downloads, tabs, printing, proxies. Finder does not open `.html` files with it yet. |

Searches go to [FrogFind](http://frogfind.com/), a service run by someone
else that returns results as plain HTML. It is reached over plain HTTP, so
the words you search for can be read on the way. The larger search engines
answered Expedition's requests with a test for robots that needs scripts.
`WEB_SEARCH` in `desktop/src/web.h` names the service. FrogFind's results
lead to its own reader, not to the sites: what Reading says of that reader
holds for them too.

## Cookies

A page, and what a form on it sends, is fetched with the cookie jar: the
site may set cookies and gets its own back. The page's pictures and style
sheets are fetched with the jar only if they are of the page's own site.
Those of another site are fetched with no jar at all, so that site gets
no cookie and can set none: it learns that the picture was asked for, and
from which address on the network, but not that this is the reader it saw
on another site.

Two addresses are of one site if their hosts end in the same two labels
(`www.example.com` and `img.example.com`), or the same three when the
last has two letters and the one before it is `co`, `com`, `org`, `net`,
`ac`, `gov` or `edu` (`news.example.co.uk`). A host that is a number is a
site by itself. This is an approximation: Expedition has no list of
public suffixes, so two sites under a suffix it does not know
(`a.github.io` and `b.github.io`, `x.blogspot.com`) count as one and
share pictures with cookies. A picture of the page's own site that
redirects to another site takes the jar along, because one fetch is one
run of the helper.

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

The network helper is a second process of about 820 KB on disk. It runs
only while a page or picture is being fetched.

## How it is built

| file | part |
|---|---|
| `desktop/src/web_url.c` | Addresses: resolving a link against its page, escaping, what was typed. |
| `desktop/src/web_html.c` | A tolerant one-pass HTML reader. It produces a flat list of items (words, breaks, pictures, controls) with a style and a link each, not a tree. |
| `desktop/src/web_css.c` | Style sheets: parsing to a compact rule list indexed by id, class and tag, matching against the reader's stack of open elements and their earlier siblings, and the cache of sheets. |
| `desktop/src/web_reader.c` | The tables the reader view and lean fetching go by: the names that mark furniture, the words of a page that asks for scripts, the addresses of counting pictures, which hosts are one site, FrogFind's reader. |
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
from standard input, `-j FILE` for the cookie jar (left out for another
site's pictures and sheets) and `-a TYPES` for the Accept header. It
writes lines and then the body:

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
damaged CSS), tables on `table.html` (columns, spans, a cell's
wrapping, a table in a cell, too narrow, deep and broken tables), and
the whole view with a stand-in for the network:
typing, the HTTPS-then-HTTP fallback, a failure, pictures, scrolling, an
anchor, a form, history, a timed redirect, the clipboard, a small window
and a 1-bit screen; then finding (as typed, again, back, round the end),
selecting by dragging and Shift-click (the window must equal one drawn
afresh), Select All, copying with returns and tabs, the source of a page
in hand and of one fetched, bookmarks (added, listed, removed by their
own link only), and the names pages and files are saved under. For
reading, on `reader-article.html` (a page with `<main>`, an article and
furniture), `reader-plain.html` (no such marks, a table for its layout),
`reader-links.html` (all links) and `reader-script.html` (built by
scripts): what the reader view keeps and leaves out, its fall back to the
whole page, the view as a state of the window (a link, Back, the home
page, a typed field), the notice on pages built by scripts and its link,
that nothing goes to FrogFind without a click or the key, pictures off
with one fetched by a click and a linked one, the prefs lines, which
fetches may carry cookies and which hosts are one site, tracking pictures
left out, and the reader view on pages cut short and damaged (200 rounds a
page). It writes pictures of the window to `desktop/obj/shots`.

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
