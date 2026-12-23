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

- If the page marks its main part with `<main>` or `role="main"`, only
  that part is shown. A page with neither and exactly one `<article>`
  that is in no other has that as its main part. Several `<article>`s
  mark none: they are a list of pieces, or the comments under a text that
  is in none of them.
- Left out everywhere, also inside the main part: `<nav>`, `<aside>` and
  `<footer>`, the roles `navigation`, `complementary`, `contentinfo` and
  `search`, and elements that their class or id names as furniture (see
  below).
- If the page marks no main part, `<header>` and `role="banner"` are left
  out as well, and so is what turns out to be a list of links when its end
  is read: a list, table or cell with three links or more in which three
  quarters of the text is links, any other block with five, and a form
  with less than 300 characters of text. A table with a border, a caption
  or heading cells is a table of data: it and what is in it stay. So do a
  block of pictures without text, a block that holds a heading of the
  first three ranks (a linked title with a line of links under it), and a
  block that begins with the words of the page's `<title>` (a headline
  that is a link and no heading, as on Hacker News).

**Names.** The words of a class or an id are read one name at a time
(`desktop/src/web_reader.c` has the tables):

- A word that begins with navbar, navbox, navigat, sidebar, footer,
  newsletter, advert or sponsor marks furniture, and so do the words nav
  and navs and the names of a few sharing widgets.
- Menu, cookie, consent, banner, share, sharing, social, related and promo
  are as often what a text is about. One of them marks furniture only as a
  whole word, and only if the name ends in it or goes on with words that
  furniture is named with (bar, box, links, posts, notice and the like):
  `cookie-banner`, `related-posts`, `vector-menu` and `social-links` are
  furniture; `cookie-recipe`, `related-work`, `share-price`, `menu-item`,
  `shareholder` and `promotion` are not.
- A name that tells of furniture elsewhere marks none (`has-sidebar`,
  `no-banner`, `menu-open`), nor does one with hero in it, nor one that
  says what a text is filed under, as WordPress writes them
  (`category-cookies`, `tag-social-media`, `type-post`).
- An id counts only on `div`, lists, tables, cells and forms, and not
  where the class says `section`: there it is made from a heading
  (`<div class="section" id="cookies">`).
- A heading is never left out for its own name. Inside what is left out,
  the headings of the first three ranks in a `<header>` are shown, and so
  is an `<h1>` in an element left out for its name: that is where pages
  put their titles. Other text of a header (a tagline, a byline) goes
  with it.
- If one element left out for its name held three quarters of the page's
  text outside links, the name was wrong about it (a frame around the
  whole page called `container sidebar-left`, a text called
  `sponsored-content`): the page is read again with that element let be.

The pictures in what is kept and tables of data stay as they are. The
page's colours are kept: with a main part, those that `<body>` and the
elements around the main part give it reach into it. A form or a link
that begins outside the main part and encloses it still holds: the fields
in the main part are sent with the form's hidden fields, wherever those
are; its other fields outside the main part are not sent.

The view never reports a page it has emptied. Text that is left out is
counted, and so are pictures and fields. The page is read again with less
left out, and in the end whole, if

- less than 200 characters are kept;
- a marked main part holds less than a tenth of the page's text, or less
  than the text beside it that is neither links nor in a header or named
  furniture (a single `<article>` that is a teaser next to the real text);
- on a page without a main part, less than a quarter of the text is kept.

The status line then says that the reader view would leave too little.
Front pages that are lists of headlines (Hacker News, lite.cnn.com) are
shown whole for this reason. It is a set of rules and not a judgement:

- A list of links that belongs to the text (a "See also" list on a page
  without `<main>`) is left out with the menus, and Command-E brings it
  back.
- A name the tables do not know is no furniture, so a block called
  `recirculation` stays; a long footer or cookie notice on a page with
  little other text is taken for the page's text and stays too.
- In a thread of comments marked with `<footer>` inside each `<article>`
  (WordPress), the line with the commenter's name is left out.

The view is decided while the page is read, in the one pass that reads it;
there is no tree and no second copy. An element that is furniture is not
set at all, and a block that proves to be a list of links is taken off the
end of the item list again. A page that falls back is read up to four
times when it arrives; when it is read again for its style sheets, the
reading begins where the first one ended. On the host that builds
Expedition, at the first version of the view, reading a long article in
the reader view took as long as reading it whole (a Wikipedia article,
8 ms either way), a news article a seventh longer for a quarter of the
memory, and a front page that falls back a little more than twice as
long. That shows the cost relative to an ordinary reading; it is not a
measurement of a 68k Mac. Command-E does not fetch again the pictures
that have come.

**Pages that need scripts.** Expedition runs none, so what a page puts in
`<noscript>` is shown as ordinary text. A page is taken to be built by
scripts only if it has `<script>` or `<noscript>`, and then if

- it has no form field, at most one picture, and words in `<noscript>`
  with fewer than 60 characters of text beside them; or
- it has fewer than 20 characters of text and no link, picture, heading
  or field (an empty page, "Loading..."); or
- it is shorter than 600 characters and names JavaScript with a word such
  as enable, require or disabled (English only).

A short answer with a script that counts readers ("Thank you. Your
message was sent.", a 404 page with a heading, a page with one picture) is
a page of its own. A page built by scripts gets a notice at its top with
the link **Read this page through FrogFind**, and the status line says
"Built by scripts: Shift-Command-E reads this page through FrogFind."
Shift-Command-E opens the page in view through FrogFind whatever it is.
The notice is part of the page as it is shown, so a page could print one
that looks the same with a link to somewhere else. The status line is not
the page's to write: it shows where a link leads while the button is held
down on it, and moving off the link before letting go follows nothing.

[FrogFind](http://frogfind.com/) is a service run by someone else. Its
reader fetches a page on its own server and sends back the text as plain
HTML. Expedition asks for `frogfind.com/read?a=` followed by the page's
address, escaped (checked against the links in FrogFind's own results on
23 December 2026; `read.php?a=` is sent on to it). What this means:

- FrogFind sees the full address of the page. An address can hold a
  search, a session or a name. Expedition therefore goes there only by a
  click on the notice or by Shift-Command-E, never by itself.
- A page that came over HTTPS is asked for at `https://frogfind.com/`, so
  that its address is not readable on the way there either; a page that
  came over plain HTTP at `http://frogfind.com/`. FrogFind answered both
  from the build host on 23 December 2026, the first over TLS 1.2
  (ECDHE-ECDSA with AES-256-GCM, a Let's Encrypt certificate). The HTTPS
  request costs one TLS handshake more, and it has not been tried with
  the helper's Mbed TLS on a Mac or in QEMU. Searches still go over plain
  HTTP (see below).
- A name and password in the address (`https://user:secret@host/`) are
  not sent.
- Nothing is offered or sent for an address FrogFind could not fetch: a
  file, a host that is a number (`192.168.1.1`), a name without a dot
  (`intranet`), or one that ends in local, localhost, localdomain, lan,
  internal, intranet, home, corp, arpa, test, invalid or example.
- The page's site sees FrogFind's server and not this computer. Cookies
  for the site are not sent, so a page behind a login does not come.
- A link from outside FrogFind gets a page that names the address and
  asks for one more click (**Continue >**). FrogFind says it keeps robots
  off that way; Expedition does not step over it.
- The notice is not shown on FrogFind's own pages.

**Pictures off** (Command-I). No picture is fetched; each shows its
description in a box with a frame twice as heavy as that of a picture
Expedition cannot show, or the word Picture if it has none. A click on
such a box fetches that one picture; if the picture is a link, the next
click follows the link. Command-I again fetches the ones that wait. The
choice is kept in `~/.config/expedition/prefs` as the line `pictures off`
or `pictures on`. Other lines in the file are passed over when it is
read. The file is written anew when the choice changes, with that one
line: what else was written in it by hand is not kept.

Whether pictures are on or off, a picture whose stated width or height is
three pixels or less is not fetched, nor is one that the `tracker_hosts`
and `tracker_names` tables of `desktop/src/web_reader.c` name: a picture
on one of a dozen hosts or a name under them (Google Analytics and Tag
Manager, DoubleClick, Google's ad server, `facebook.com/tr`, Scorecard
Research, Quantserve, WordPress.com statistics, Bing, Twitter and LinkedIn
counters), or a file called `pixel.gif`, `1x1.gif`, `__utm.gif`,
`piwik.php` or `matomo.php`. The tables are short on purpose. They are
not a blocker of advertising.

## What it does and does not do

| | |
|---|---|
| Pages | HTML in UTF-8, Latin-1 or Windows-1252, and plain text. Characters outside MacRoman become their nearest ASCII form or `?`. |
| Text | Headings, paragraphs, bold, italic (slanted from the plain font), underline, strike-through, lists, block quotes, rules and preformatted text. One font in two sizes. |
| Style sheets | See below. |
| Tables | Laid out in columns: each column as wide as its contents want, shared out when the window is narrower, with `colspan`, `width`, `cellpadding`, `border`, `align`, `valign`, `bgcolor` and captions, and tables in cells six deep. Not `rowspan`, nor CSS widths, borders or `display: table`. A table that cannot fit the window, or has more than 64 columns, has its cells set one after another. |
| Pictures | PNG, JPEG, GIF (first frame) and BMP, through [Preview](preview.md)'s decoders, dithered to the screen's colours. At most 64 a page. SVG, WebP and AVIF are not fetched; the picture's description is shown in a box. Command-I turns pictures off; counting pixels are never fetched (see Reading). |
| Security | HTTPS with the certificates in `/etc/ssl/certs/ca-certificates.crt`. A server whose certificate cannot be checked is refused and no request is sent to it. There is no way to override this. |
| Cookies | Kept in `~/.config/expedition/cookies`. Delete the file to forget them. Pictures and style sheets of another site than the page's are fetched without them: see Cookies below. |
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
site may set cookies and gets its own back, and so does a site that the
page's address redirects to, as in any browser. The page's pictures and
style sheets are fetched with the jar only if they are of the page's own
site. Those of another site are fetched with no jar at all, so that site
gets no cookie and can set none: it learns that the picture was asked
for, and from which address on the network, but not that this is the
reader it saw on another site.

The same holds where a picture or style sheet is redirected. The helper
follows a redirect of such a fetch only to the host it was asked for
(`-s`). One that leads to another host is handed back, and Expedition
asks afresh: with the jar if the new address is of the page's site too,
without it otherwise. So a page cannot have this reader's cookies for
another site sent by pointing a picture of its own at a redirect. Each
such redirect is one more run of the helper, at most five for one
picture.

Two addresses are of one site if their hosts end in the same registered
name. That is the last two labels (`www.example.com` and
`img.example.com`), or three when the last has two letters and the one
before it is `co`, `com`, `org`, `net`, `ac`, `gov`, `edu`, `or`, `ne`,
`go`, `me`, `ltd`, `plc`, `sch` or `id` (`news.example.co.uk`), or one
label more than a host that gives its users names: `github.io`,
`gitlab.io`, `blogspot.com`, `wordpress.com`, `tumblr.com`,
`amazonaws.com`, `s3.amazonaws.com`, `cloudfront.net`, `herokuapp.com`,
`netlify.app`, `vercel.app`, `pages.dev`, `workers.dev`, `web.app`,
`firebaseapp.com`, `appspot.com`, `azurewebsites.net` and `neocities.org`
(so `a.github.io` and `b.github.io` are two sites). A host that is a
number is a site by itself. This is an approximation: Expedition has no
list of public suffixes, so two sites under a suffix that is in neither
table (`a.k12.ca.us` and `b.k12.ca.us`, regional Amazon hosts) count as
one, and a picture of the one is fetched with the jar from a page of the
other. libcurl sends each cookie only to the hosts it was set for, so
that matters for cookies set on the shared suffix itself.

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
site's pictures and sheets), `-s` to follow redirects only to the host of
the address (for a page's own pictures and sheets) and `-a TYPES` for the
Accept header. It writes lines and then the body:

```
stage Looking for example.com...     any number, shown in the status line
status 200
url https://example.com/             after redirects (at most ten)
type text/html; charset=utf-8
                                     an empty line, then the body
```

or `error TEXT` in place of all that, or with `-s` the line `moved URL`
and an empty line for a redirect to another host, which it does not
fetch. It follows only `http:` and `https:` redirects. Set
`EXPEDITION_FETCH` to use another program in its place.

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
page, a typed field, also where the view shows fewer fields), the notice
on pages built by scripts, its link and the status line, short pages that
get no notice, that nothing goes to FrogFind without a click or the key,
FrogFind's address for pages over HTTP and HTTPS, with a name and
password, and for hosts it is not told of, pictures off with one fetched
by a click and a linked one, that Command-E fetches no picture again, the
prefs lines, which fetches may carry cookies and which hosts are one
site, tracking pictures left out, and the reader view on pages cut short
and damaged (200 rounds a page). Short pages in the test itself check the
rules that keep the view from losing the text: teasers and comments in
`<article>`, names with a topic in them, a frame named for its side bar,
titles in headers and linked headlines, a form and a link around the main
part, and the page's colours. It writes pictures of the window to
`desktop/obj/shots`.

The redirect rule of the helper is not in these tests: the helper needs
libcurl. It was tried on the build host (libcurl 8.7.1) against a local
server that redirects to the same and to another host and records the
`Cookie` headers it gets.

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
