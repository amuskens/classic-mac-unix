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

Click the compass in the Dock, choose **Expedition** from the top-left menu,
or run `deskweb [ADDRESS]` or `deskweb FILE` from Terminal. Double-click a
`.html` or `.htm` file in Finder to read it in Expedition (in Finder,
**Command-I > Open with** can send web pages elsewhere instead, such as
Text Viewer for the HTML source). A classic Mac `TEXT` file with such a
name opens as text, like any other `TEXT` file. A file opened from Finder
or named after `deskweb` is the one file outside its own folders and
`/usr/share/doc` that Expedition can read in that window, with the files
beside it where [Local files](#local-files) says so. Type an address or
some words in the address field and press Return. A name without `http://`
is tried over HTTPS first and then over plain HTTP; a name that begins
with `ftp.` (`ftp.example.org/pub`) is opened over FTP. Words that are not
an address are searched for, and so is something that looks like a name
but names no server (`node.js`): the search is the answer, not a page that
says there is no such server. An address typed with its `http://` or
`https://` is never searched for.

The File menu has, while an Expedition window is in front:

| File menu | key | what it does |
|---|---|---|
| New Window | Command-N | opens another Expedition window (the desktop starts it) |
| Open Location... | Command-L | goes to the address field, its text chosen |
| Save | Command-S | saves the page or file in Downloads/Expedition |
| Save As... | Shift-Command-S | asks for a name in place of the address, then saves under it in Downloads/Expedition |
| Close Window | Command-W | |
| Quit | Command-Q | |

**About Expedition...** is at the top of the Apple menu while its window
is in front. It shows `about:expedition`: what Expedition is and does not
do, that it is confined, and the libraries its helper uses.

| action | keys | toolbar |
|---|---|---|
| go to the address field | Command-L | click the field |
| back, forward | Command-[, Command-] | blue left and right arrows |
| reload | Command-R | circular arrow |
| stop loading | Command-. or Escape | red stop sign (replaces Reload while loading) |
| home page | | blue-roofed house |
| scroll | arrow keys, Space, Page Up, Page Down, Home, End, the wheel | scroll bar |
| next field of a form | Tab (Shift-Tab: the one before) | click the field |
| find in the page, find again (back) | Command-F, Command-G (Shift-Command-G), Return in the find field | |
| select text, copy it | drag across it (Shift-click extends), Command-A, Command-C | Edit menu |
| copy the address or a field, paste | Command-C, Command-V | Edit menu |
| bookmark the page, show the bookmarks | Command-D, Command-B | |
| the page's source, and back | Command-U | |
| reader view, on and off | Command-E | |
| the page in view through FrogFind | Shift-Command-E | |
| pictures off and on | Command-I | |
| save the page or file in Downloads/Expedition, under another name | Command-S, Shift-Command-S | File menu |
| stop a download (when no page is loading) | Command-. or Escape | |
| close | Command-W | close box |

The Dock's Expedition tile comes right after Terminal's. It starts
Expedition, or brings its front window forward; every Expedition window
belongs to it, whatever page it shows. Its menu opens a new window and
lists the open ones.

The toolbar buttons have raised and pressed faces. Back and Forward are
dimmed when there is no history in that direction. Drag out of a pressed
button to cancel, or back into it before releasing to activate it.
One-bit displays use black-and-white symbols and dithered disabled states.
The native artwork follows the [button design sheet](branding/concepts/expedition-buttons-v1.md).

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

Command-S saves what is in view, exactly as it came, in
`~/Downloads/Expedition`, the one folder of yours that Expedition can read
and write (see [Confinement](#confinement)). The file is
named after the last part of its address, with `.html` added to a page
without an ending and a number added if the name is taken.

### FTP

`ftp://` addresses open FTP servers, the way the Info-Mac and other
archives of Mac software were reached. A folder is shown as a page: its
folders and files in the order the server lists them, each with its size
and date, and a link to the folder above. A file is downloaded (see
Downloads below), or shown if it is a page, plain text or a picture
Expedition can show. `ftp://ftp.example.org/pub` without the last `/`
opens the folder `pub` when there is no file of that name.

Expedition signs in as `anonymous`, as archives expect, unless the address
gives a name and a password (`ftp://name:password@host/`). FTP sends both,
and every file, as they are: anyone on the way can read them. There is no
FTP over TLS. Connections are passive only (the server waits for
Expedition, never the other way), which works through home routers; a
server that answers only active connections cannot be used. A listing is
read in the form Unix's `ls -l` writes and in the form Microsoft's servers
write; a line in another form is shown as it is, without a link. Names in
UTF-8 are shown as such, and other names as Latin-1. No cookies go to an
FTP server, and a page on one cannot send a form.

### Signing in

A server that answers 401 and asks for a name and a password (HTTP Basic
or Digest, as a router's settings page or a members' folder does) gets
Expedition's own page, **Sign in to HOST**. It names what the server said
it wanted (its realm, shown as text) and, over plain HTTP, warns that
anyone on the way can read what is sent. Type the name, Tab, the
password, and Return: the page is asked for again with them, and takes
the sign-in page's place in history. A server that refuses them again
gets the page again, saying so.

- The name and password are kept in memory until Expedition quits, for
  that scheme, host and port only, and sent to nothing else: not to
  another port of the host, not over https when given over http. Four
  servers are kept; a fifth makes Expedition forget the oldest.
- They go to the helper on its standard input (`-u`: the way, the
  name and the password, a line each, before any form's body), never in its arguments, where `ps` would show them, and never
  to an FTP server (FTP takes them in the address).
- The page is `about:signin`, made by Expedition, and its form is read
  by Expedition, never sent. A page from the network cannot make it or
  send a form to it.
- Basic sends the password as it is, Digest a hash of it. Expedition
  keeps the way the server asked for with the name and password, so
  that Basic goes with the first request and costs no extra round trip;
  Digest needs the server's challenge first and so takes two. Neither is
  a login form on a web page (that is an ordinary form with cookies),
  and neither is kept on disk.

### Downloads

A link to a file that Expedition cannot show (an archive, a disk image, a
PDF, a program for a Mac) downloads it into `~/Downloads/Expedition`, and so
does any reply the server marks as an attachment (`Content-Disposition:
attachment`), even a page. Expedition decides when the head of the reply
and its first kilobyte have come, from the type the server gives and from
those bytes: pages, plain text and the pictures it can show (PNG, JPEG,
GIF, BMP) are shown, everything else is kept. The page in view stays, and
you can go on reading and following links while the file comes. The
status line counts it, against its size when the server gives one:

    Downloading "MacsBug 6.6.3.sit": 120 K of 341 K. Command-. stops it.

The file is written as it arrives, as `NAME.part`, and takes its own name
when all of it is there: the name the server gives it, else the last part
of its address, with a number added if that name is taken. Letters a file
name should not have (`/`, control characters, letters outside ASCII)
become `_`, and a leading dot is dropped, so a download is never a hidden
file. A download that is stopped, that breaks off, or that the disk cannot
take leaves nothing behind: its `.part` file is removed, and the status
line says why. So does closing the window.

One download runs at a time; a second is refused while the first goes on,
and the status line says so. Command-. or Escape stops the download when
no page is loading (when one is, they stop the page first). A download
stops when the disk would have less than 8 MB left, because
`~/Downloads` is on the system's own disk (a disk that gives no size,
such as the ramfs of a Mac running from its initramfs, is not checked),
and at 1 GB, the largest file
Expedition may write (see [Limits](#limits)). The download's own memory is
a small buffer, whatever its size: the page budget (see Memory) holds only
for what is shown.

A file that is opened from Finder is opened by Finder's rules for its
ending, not Expedition's: see [What a page that took over can still
do](#what-a-page-that-took-over-can-still-do).

`view-source:` before an address (Command-U) shows the page's HTML as
text; Command-S saves that source the same way, and not if it was cut
short.

**Save As...** (Shift-Command-S) puts a name field where the address is,
like the find field, holding the name Save would use. Return saves under
the name typed, Esc puts the address back. It saves in
`~/Downloads/Expedition` too, and only there: the confined process can
write nowhere else, and its restricted connection gets no file dialog
from the desktop (see [Confinement](#confinement)), so there is no
folder to choose. A name may not be empty, have a `/` in it or begin
with a dot. A name that is already in the folder is not written over:
the status line says so and the field stays open for another name (move
or remove the old file in Finder to use its name).

The menus come from Expedition as an ordinary application menu titled
File, which the desktop merges into its own File menu, with About marked
for the Apple menu ([sdk.md](sdk.md#menus)). New Window is the desktop's
own: Expedition cannot start a program, and is not asked to. The keys
work the same from the address field. Under a desktop that does not take
Expedition's menus the same keys still work in the window.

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

A frame is counted with neither the text nor the pictures, so one more
rule covers it: a view that would show no text, no picture and no field
at all, where it left any element out, is not shown either, and the page
is read again in the same way. Only a page with nothing in it comes out
empty.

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
measurement of a 68k Mac. Command-E does not fetch again a picture that
both views show. A picture in what the reader view leaves out (a logo in
the header, a picture in the footer) is let go when the view is turned
on, and fetched again when it is turned off.

**Pages that need scripts.** Expedition runs none, so what a page puts in
`<noscript>` is shown as ordinary text. A page is taken to be built by
scripts only if it has `<script>` or `<noscript>`, and then if

- it has no form field, at most one picture, and words in `<noscript>`
  with fewer than 60 characters of text beside them; or
- it has fewer than 20 characters of text and no link, picture, heading
  or field (an empty page, "Loading..."); or
- it is shorter than 600 characters and asks for JavaScript in so many
  words (English only): the name, and in the same sentence no more than
  14 characters before it enable, enabling, require, need, turn on,
  switch on, activate or without, or no more than 14 after it disabled,
  enabled, required, needed, not available, unavailable, turned off or
  switched off ("Please enable cookies and JavaScript", "JavaScript must
  be enabled"). The two words somewhere on the page are not enough: "You
  need a text editor to write JavaScript" asks for nothing.

What a tag manager or a counter leaves in `<noscript>` is none of the
page's words. A frame there, as anywhere, is shown as the link
**[Frame]** only if there is something in it to see: not one that the
page hides, one whose stated width or height is three pixels or less, or
one whose address the tracker tables name (Google Tag Manager's
`ns.html`). The word [Frame] is Expedition's and is not counted as text
in `<noscript>`, and a counting picture there is left out like any other.
So a short answer with a script that counts readers ("Thank you. Your
message was sent.", a 404 page with a heading, a page with one picture)
is a page of its own, with or without such lines. The rules still go by
what a page looks like: a page under 60 characters whose `<noscript>`
holds any words of its own gets the notice, whatever the words say, and
so does a short page that tells how to enable JavaScript elsewhere. A
page built by scripts gets a notice at its top with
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
  request costs one TLS handshake more. The helper's Mbed TLS made it in
  QEMU on the same day, alone and from the confined browser (see Tests);
  it has not been tried on a Mac, where that handshake is the slow part.
  Searches still go over plain HTTP (see below).
- A name and password in the address (`https://user:secret@host/`), or
  given on the sign-in page, are not sent.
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
line: what else was written in it by hand is not kept. Like the bookmarks
it is read only once Expedition has confined itself, and neither read nor
written when Expedition should be confined and is not
([If Expedition cannot confine itself](#if-expedition-cannot-confine-itself)).

Whether pictures are on or off, a picture whose stated width or height is
three pixels or less is not fetched, nor is one that the `tracker_hosts`
and `tracker_names` tables of `desktop/src/web_reader.c` name (a frame
with such an address gets no [Frame] link either): a picture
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
| Text | Headings, paragraphs, bold, italic (slanted from the upright face), underline, strike-through, lists, block quotes, rules and preformatted text. Three families in two sizes, regular and bold: see [Fonts](#fonts). |
| Style sheets | See below. |
| Tables | Laid out in columns: each column as wide as its contents want, shared out when the window is narrower, with `colspan`, `width`, `cellpadding`, `border`, `align`, `valign`, `bgcolor` and captions, and tables in cells six deep. Not `rowspan`, nor CSS widths, borders or `display: table`. A table that cannot fit the window, or has more than 64 columns, has its cells set one after another. |
| Pictures | PNG, JPEG, GIF (first frame) and BMP, through [Preview](preview.md)'s decoders, dithered to the screen's colours. At most 64 a page. SVG, WebP and AVIF are not fetched; the picture's description is shown in a box. Command-I turns pictures off; counting pixels are never fetched (see Reading). |
| Security | HTTPS with the certificates in `/etc/ssl/certs/ca-certificates.crt`. A server whose certificate cannot be checked is refused and no request is sent to it. There is no way to override this. |
| Confinement | Expedition shuts itself in before it reads a page: it can reach one folder of its own and no programs, only its helper reaches the network, and the desktop takes one window and little else from it. See [Confinement](#confinement). |
| Cookies | Kept in `~/.config/expedition-cookies/cookies`, a folder of their own that only the helper can reach. Delete the file to forget them. Pictures and style sheets of another site than the page's are fetched without them: see Cookies below. A jar an earlier Expedition kept in `~/.config/expedition/cookies` is moved there by the first start that makes the folder. |
| Local files | `file:///path` or a path in the address field, or a bookmark, for files in `~/Downloads/Expedition` and `/usr/share/doc`; a double-click in Finder or `deskweb FILE` for a file elsewhere, but no hidden file ([Local files](#local-files)). A page from the network cannot open a `file:` address, nor its `view-source:`, by a link or by a refresh. |
| This computer | Addresses of this computer itself (`127.0.0.1`, `localhost`, `::1`) and link-local ones are refused, so that a page cannot reach programs that listen only here. Start Expedition with `EXPEDITION_LOCAL=1` to open pages you serve on this computer ([Where the helper connects](#where-the-helper-connects)). |
| Pasting | Command-V pastes while Expedition's window is in front. Expedition copies and pastes plain text only. |
| Not there | JavaScript (scripts are neither fetched nor run), CSS layout (columns, floats, flex, grid, positions), fonts that pages download (`@font-face`: pages get the bundled faces instead, see [Fonts](#fonts)), frames, video and sound, more than one download at a time, tabs, printing, proxies. |

Searches go to [FrogFind](http://frogfind.com/), a service run by someone
else that returns results as plain HTML. It is reached over plain HTTP, so
the words you search for can be read on the way. The larger search engines
answered Expedition's requests with a test for robots that needs scripts.
`WEB_SEARCH` in `desktop/src/web.h` names the service. FrogFind's results
lead to its own reader, not to the sites: what Reading says of that reader
holds for them too.

Some servers will not wait for a slow computer. Cloudflare's, in front of
a large part of the web (example.com among them), close the connection
when the client's last handshake message comes more than about 15
seconds after the connection was opened. Before that message a 68k Mac
has to agree a key with the server and check two or three signatures on
its certificates. How long that takes on a real Mac has not been
measured. The helper then answers
`error The server hung up before it answered (HOST)`,
and Expedition's page for it carries a link, "Read it through FrogFind",
to FrogFind's reader for that address. FrogFind fetches the page on a fast
computer and sends its text. The link is only offered: nothing goes to
FrogFind until it is clicked, and then FrogFind learns the address.
Servers that wait longer (Hacker News, CNN Lite, NPR's text site,
Gutenberg and FrogFind itself) are reached directly.

## Fonts

Pages are drawn in three families, each regular and bold, at a body size
and at a big size (headings, and text at 150% or more):

| family | body | big | for |
|---|---|---|---|
| Sans | the desktop's font: Geneva 9 from the Quadra ROM, or Desk Sans | Expedition Sans, 24 pixels | Arial, Helvetica, Verdana, Tahoma, `system-ui`, `sans-serif`, and pages that name no family |
| Serif | Expedition Serif, 13 pixels | Expedition Serif, 24 pixels | Times, Times New Roman, Georgia, Garamond, Palatino, Book Antiqua, Cambria, `serif` |
| Mono | Expedition Mono, 12 pixels (7 wide) | Expedition Mono, 24 pixels | Courier, Courier New, Consolas, Menlo, Monaco, Lucida Console, `monospace`, `ui-monospace` |

The Expedition faces are one-bit glyphs made from the Liberation fonts
2.1.5, which have the widths of Arial, Times New Roman and Courier New, by
[mkwebfont.py](../desktop/tools/mkwebfont.py) and kept in `desk`
(`desktop/src/web_font_data.h`; [licence](../rootfs/usr/share/licenses/web-fonts.txt)).
They cover MacRoman 32 to 255 and take 63 KB of the program: `desk` grows by 64 KB, about 4%, and the pages are shared by every desktop client like the rest of its text.
Nothing is rendered from outlines on the Mac. Italic is the upright face
slanted, as before.

A family comes from `font-family`, the `font` shorthand and `<font
face>`: the first name in the list that Expedition knows wins, and a name
not in its list goes by what it says of itself (Fira Code is Mono, Noto
Serif is Serif, Source Sans Pro is Sans). A list with no name it knows
changes nothing. `<pre>`, `<code>`, `<kbd>`, `<samp>`, `<tt>`,
`<listing>`, `<xmp>`, `<plaintext>`, plain-text pages and page sources are
in Mono; `<var>` stays slanted.

Body text in Sans stays in the desktop's font: Geneva 9 from the ROM is
drawn for that size and is crisper than any reduction of an outline font.
Big Sans text was the desktop's font drawn twice as large, in blocks of
four pixels; Expedition Sans at 24 pixels reads better and matches the
big Serif and Mono, so headings use it. Every face has whole-pixel
advances, read into a table for each face once per layout, so a line is
measured and drawn with the same widths. Text kept as written
(`white-space: pre`) is set in its own family and cut at the window's edge
character by character; `<pre>` lines up in columns because Mono is of
one width.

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

Confined, `deskweb` cannot read the jar and never names it to the
starter: it worked out the jar's place before it confined itself, to
hand it to the starter as that was made, and Landlock gives it no rule
for that folder. With each fetch it tells the starter which of the three
it is: with the
jar (a page, a form), with the jar for one host only (`-s`: a picture or
sheet of the page's site), or without it. The starter adds `-j` with the
jar's place, and `-s`, itself, and starts no helper for a request that
names anything else. This rule keeps a page's pictures from carrying
cookies to other sites. It is no wall against a page that has taken
`deskweb` over: that can ask for any address with the jar
([What a page that took over can still do](#what-a-page-that-took-over-can-still-do)).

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
| Look | `color`, `background-color` (painted behind the text), `font-weight`, `font-style`, `text-decoration`, `font-size` in two steps, `font-family` (see [Fonts](#fonts)), the `font` shorthand's style, weight, size and family, `text-align`, `text-transform`, `white-space: pre`, `list-style: none`, and `display` block, inline or list-item. Margins and padding of lists and block quotes become their indent. |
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

The network helper is a separate program of about 840 KB on disk. It runs
only while a page, a picture or a download is being fetched; during a
download there can be two. The starter that runs it
(see [Confinement](#confinement)) is a copy of `deskweb` made before
anything is loaded; it stays for as long as the window does and shares
almost all of its memory with it.

## How it is built

| file | part |
|---|---|
| `desktop/src/web_url.c` | Addresses: resolving a link against its page, escaping, what was typed; whether a reply is a download, and its name. |
| `desktop/src/web_ftp.c` | An FTP server's listing of a folder, as a page of escaped links. |
| `desktop/src/web_html.c` | A tolerant one-pass HTML reader. It produces a flat list of items (words, breaks, pictures, controls) with a style and a link each, not a tree. |
| `desktop/src/web_css.c` | Style sheets: parsing to a compact rule list indexed by id, class and tag, matching against the reader's stack of open elements and their earlier siblings, and the cache of sheets. |
| `desktop/src/web_reader.c` | The tables the reader view and lean fetching go by: the names that mark furniture, the words of a page that asks for scripts, the addresses of counting pictures, which hosts are one site, FrogFind's reader. |
| `desktop/src/web_layout.c` | Breaks the items into lines for a width, sets tables in columns, draws them and finds what is under the pointer. A table's row is one line as tall as the row. |
| `desktop/src/web_font.c`, `web_font_data.h` | The bundled faces ([Fonts](#fonts)): their advances and drawing their glyphs. `desktop/tools/mkwebfont.py` makes the header from the Liberation fonts. |
| `desktop/src/web.c` | The view: toolbar, address field, scrolling, history, forms. It has no file descriptors and no clock, so the host test drives it whole. |
| `desktop/src/web_fetch.c`, `web_app.c` | Asking for a fetch and reading the reply without blocking, into memory or, for a download, into a file; the window, its event loop and the download under way. |
| `desktop/src/web_confine.c`, `web_policy.h`, `web_local.h` | What `deskweb` and its starter give up, the starter itself, and the self-test. The list of system calls the helper needs and the addresses it does not connect to, shared with the helper. |
| `desktop/src/restrict.h` | What the desktop still takes from Expedition's connection ([desktop.md](desktop.md), "Restricted clients"). |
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
from standard input, `-j FILE` for the cookie jar (left out for another
site's pictures and sheets), `-s` to follow redirects only to the host of
the address (for a page's own pictures and sheets) and `-a TYPES` for the
Accept header. It writes lines and then the body:

```
stage Looking for example.com...     any number, shown in the status line
status 200
url https://example.com/             after redirects (at most ten)
type text/html; charset=utf-8
length 3480                          if the server gave a Content-Length
disposition attachment; filename=x   if it gave a Content-Disposition
                                     an empty line, then the body
```

or `error TEXT` in place of all that, or with `-s` the line `moved URL`
and an empty line for a redirect to another host, which it does not
fetch. It follows only `http:` and `https:` redirects. For an `ftp:`
address the status is 200 and the type is `text/x-ftp-listing` for a
folder (which `web_ftp.c` makes a page) and none for a file; a folder
asked for without its `/` is fetched again with it. Set
`EXPEDITION_FETCH` to use another program in its place; it must be a
static program that lives with the helper's confinement and knows `-s`,
or `EXPEDITION_NOSANDBOX=1` must be set too.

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
| `deskweb` | The window. Reads pages, style sheets and pictures. | After it has connected to the desktop, restricted that connection, made its window and found the file named on its command line; before it reads a page, a local file, the bookmarks or the preferences. |
| the starter (`expedition-run` in `ps`) | A copy of `deskweb`, forked first of all. Starts one helper for each fetch and ends it: at most two at a time, one for the page and its parts and one for a download. | Before it takes its first request. |
| the helper (`expedition-fetch`) | One request with libcurl. | First thing in `main`, before it looks at its arguments. |

The starter is there because both mechanisms are inherited by every
program a process starts: a helper started by a confined `deskweb` could
make no socket either. The starter is forked while there is nothing to
inherit and takes requests from `deskweb` over a socket pair: an address,
an Accept header, whether a form's body follows, which use of the cookie
jar the fetch has ([Cookies](#cookies)), and the pipes for the body and
the reply. It does not trust them. The address must begin with `http://`,
`https://` or `ftp://` and hold no control characters, the use of the jar must be
one of the three numbers the starter knows, and `deskweb` chooses neither
the program that is run nor where the cookie jar is nor the helper's
options nor the environment. A request names one of two slots, the page's
or the download's, and ends the helper that was in that slot. When a page
turns out to be a file to keep, `deskweb` asks the starter to move the
page's helper to the download slot, ending the download that was there
(`deskweb` itself never asks for that while one is under way). Where a helper answers `moved URL`, it is
`deskweb` that asks the starter again for that address, which is checked
like any other. `deskweb` itself then needs no fork, no exec, no signal and
no new socket at all. The starter waits two seconds for a helper that has
closed its pipe and then kills it.

Each process also sets `NO_NEW_PRIVS`: no set-id program could give it
more rights, if it could run one.

Before any of this `deskweb` lets go of the terminal it may have been
started from. Standard input becomes `/dev/null`. Standard output and
error do too if they are a terminal or can be read; a file or a pipe that
can only be written is kept, and `EXPEDITION_DEBUG=1` keeps whatever they
were. Every other descriptor that the program which started it left open
is closed (Finder starts Expedition for a page that is double-clicked,
and a shell can be told to pass files on): a descriptor keeps the rights
it was opened with, whatever Landlock refuses later. The starter's input
and output are `/dev/null`, and each helper gets `/dev/null` or the
form's body as input and the reply's pipe as output.

### The desktop's connection

`deskweb` keeps its connection to the desktop, and the desktop runs as
root and does a good deal for its clients. So `deskweb` restricts the
connection with `DESK_RESTRICT` right after it connects, before it opens
its window ([desktop.md](desktop.md), "Restricted clients"). From then on
the desktop takes from this connection:

- one window in its lifetime, with a frame and a title bar. No frameless
  or raw-input window (what an app Mac has), no desktop or Finder window,
  no second window that comes to the front by itself;
- drawing in that window, its title, its Edit menu state, closing it;
- the window's own menus (its File items and About Expedition), shown
  only while the window is in front, with picks going back to it alone.
  File > New Window is the desktop's: Expedition cannot ask for a
  program to be started;
- the clipboard, only while the window is in front and the user has
  pressed a key or a mouse button in it since it came there: reading it
  (which is what Command-V does) and setting it, as plain text only.
  Setting it is also taken for five seconds after such a window lost the
  front, if nobody has set the clipboard since: a copy made just before
  a click on another window arrives a little late (the rule a Mac has,
  [desktop.md](desktop.md), "Clipboard"). Reading has no such grace.

Every other message is refused, including those the protocol gets later:
opening a document or an application, the MacBox settings, the Dock and
panels, the file dialogs, coming to the front, direct drawing. The desktop
decides this on the message's type before it looks at the rest.

Expedition's own code sends none of those. After eight of them the
desktop closes the connection, which closes the window and ends
`deskweb`: each refusal is a line in the desktop's log, which is kept in
memory, and a page that took `deskweb` over must not be able to fill it.
A refused look at the clipboard does not count, because a slow answer to
Command-V can meet one; those are logged ever more rarely instead.

### Files and the network (Landlock)

Every right on files that the kernel's Landlock knows is refused except
where a rule allows it. Landlock version 6 or later is needed (the kernel
here has 7). With an older one Expedition counts as not confined, because
such a kernel cannot refuse signals, TCP or the truncating of a file that
may only be read.

| | `deskweb` | starter | helper |
|---|---|---|---|
| Read files | `/usr/share/doc`; the file Expedition was started with (from Finder or the command line), and where that is in a folder of the user's own, that folder and all below it ([Local files](#local-files)) | the helper's program, the files in `/etc`, `/dev/urandom` | `/etc/ssl/certs/ca-certificates.crt`, `/etc/resolv.conf`, `/etc/hosts`, `/dev/urandom` |
| Read, make, write, replace and remove plain files | `~/Downloads/Expedition`, `~/.config/expedition` (the bookmarks and the preferences) | `~/.config/expedition-cookies` | `~/.config/expedition-cookies` |
| List a folder | no | no | no |
| Run a program | none | the helper | none |
| Make a folder, a link, a device, a socket or a pipe by name; move a file to another folder | no | no | no |
| Connect by TCP | no | yes | yes |
| Listen on a TCP port | no | no | no |
| Signal a process outside, or reach its abstract Unix socket | no | no (its helpers are inside) | no |

A rule covers a folder and all beneath it. The rules for the user's
folders are made without following symbolic links, as in
[sandbox.md](sandbox.md) (B1): a `~/Downloads` that is a link gets no rule
and cannot be reached. A folder that is not there when Expedition starts
gets none either, so Expedition makes `~/Downloads/Expedition`,
`~/.config/expedition` and `~/.config/expedition-cookies` at its start.

`deskweb` has a folder of its own in `~/Downloads` and not the whole of
it, and none of `~/Documents`, `~/Desktop` or `~/Public`. What other
programs and Macs put in `~/Downloads` it can neither read nor replace,
and the `.finf` and `.rsrc` folders in which a Mac keeps a file's type,
creator and resource fork there are out of its reach. Such folders inside
`~/Downloads/Expedition` would be within it: they come to be only if a
Mac or Finder writes Mac files into that folder.

One window is the exception, by the user's choice: an Expedition that was
started with a file in `~/Documents`, `~/Downloads`, `~/Desktop`,
`~/Public` or a folder within one of them (a double-click in Finder, or
`deskweb FILE`) can read the folder that file is in and all below it for
its run, hidden folders and the `.finf` and `.rsrc` folders included
([Local files](#local-files)). It can write none of it.

The starter may read the files in `/etc` rather than three of them: a rule
belongs to the file that is there when it is made, and `/etc/resolv.conf`
may only be written once the network is up. Each helper makes its own
rules for the three files as they are then. What only root can read
(`/etc/shadow`) stays unreadable.

The cookie jar is in a folder of its own, beside the folder with the
bookmarks and not in it, so that `deskweb` cannot read the file and the
helper cannot write the bookmarks. The helper's rules are made before it
looks at its arguments: a jar named with `-j` somewhere else can be
neither read nor written. A jar that an earlier Expedition kept beside the
bookmarks is moved only by the start that makes the cookie folder: later
a file there could be one that a page left.

That `deskweb` cannot read the file does not keep the cookies from a page
that has taken it over. It can still ask for any address, the helper
sends that site's cookies with the request, and `deskweb` reads the
reply: it can act as the user on every site the user is signed in to.

### Where the helper connects

The helper connects to no address of this computer itself or of its own
link: `127.0.0.0/8`, `0.0.0.0/8`, `169.254.0.0/16`, `::1`, `::`,
`fe80::/10`, and those IPv4 addresses written as IPv6 (`web_local.h`). It
checks the address of every socket libcurl is about to make, so a name
that resolves there and a redirection that leads there are refused too,
and no socket is made: a page learns nothing about which ports are open
here. The page shown says so. `EXPEDITION_LOCAL=1` in the environment
Expedition is started with allows these addresses, for someone who serves
pages on this computer; a page cannot set it, because the starter keeps
the environment it began with.

Private networks (`10.0.0.0/8`, `172.16.0.0/12`, `192.168.0.0/16`,
`fc00::/7`) are not refused. The user's router and file server are there,
and the helper cannot tell an address the user typed from one a page
asked for. The name server is asked by the C library, not through this
check, and may be local.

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
| `lseek`, `_llseek`, `fstat64`, `stat64`, `lstat64`, `fstatat64`, `statx` | files | all |
| `fstatfs`, `fstatfs64` | the room left on the disk a download is written to | `deskweb` |
| `fcntl`, `fcntl64`, for `F_GETFD`, `F_SETFD`, `F_GETFL`, `F_SETFL` and `F_DUPFD_CLOEXEC` only | a descriptor's flags. Not `F_SETOWN` and `F_SETSIG`, with which the kernel would send a chosen signal to a chosen process, and not locks. | all |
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
`accept`, `socketpair`, `setuid` and its kin, `setrlimit` and `prlimit64`,
`bpf`, `io_uring`, namespaces, and every call that is added to Linux
later.

The filter must know where the kernel keeps a call's arguments, which on
m68k is one place further than elsewhere. Each process finds out with a
first, small filter that stays on it and makes `getppid` fail; nothing
here asks for its parent.

The lists were written from the code and then corrected from runs in QEMU
with every refusal logged. A page that leads Expedition down a path those
runs did not take could meet a call that is not listed: that request then
fails, and the line on standard error names the call. To see the line,
start `deskweb` from Terminal with `EXPEDITION_DEBUG=1`, or with standard
error sent to a file.

### Limits

Set before each process confines itself, and inherited by the helper from
the starter:

| | `deskweb` | starter and helper |
|---|---|---|
| Address space (`RLIMIT_AS`) | what it has mapped when it confines itself, plus four times the page budget (see [Memory](#memory)) and 4 MB | what the starter has mapped, plus 16 MB |
| One file's size (`RLIMIT_FSIZE`) | 1 GB (a download) | 4 MB (the cookie jar) |
| Core file | none | none |

A write past the file limit fails; the process is not killed for it.
All three also set their `oom_score_adj` to 1000, so that when memory
runs out the kernel ends Expedition before the desktop or a Mac. On a
12 MB Mac the address-space limit is more than the memory that is free,
so it is that setting, not the limit, that protects the other programs
there.

Not limited: processor time (a browser stays open for days), and the
number of files, so `~/Downloads/Expedition` can still be filled until
the disk is full. There are no quotas ([sandbox.md](sandbox.md) 2.5).

### Local files

A `file:` address, or a path typed in the address field, opens only in
`~/Downloads/Expedition` (where Expedition saves) and `/usr/share/doc`.
For a file elsewhere Expedition says: "Expedition may open files only in
the folder Expedition in your Downloads and in /usr/share/doc. This file
is somewhere else, or you may not read it. A file elsewhere that is not
hidden opens if Expedition is started with it: double-click it in Finder,
or deskweb FILE in Terminal."

A file elsewhere that the user can read opens when Expedition is started
with it: Finder does that for a `.html` or `.htm` file that is
double-clicked (it runs `deskweb FILE`), and `deskweb FILE` in Terminal
is the same. The name is resolved before Expedition confines itself, and
the file is allowed for that run. The folder it is in is allowed too,
with everything in it and below it (the pictures and style sheets beside
the file, but also every folder within that one, hidden ones included: a
Landlock rule covers a folder and all beneath it), if all of this holds:

- the folder is not the home folder or one above it (`/home`, `/`);
- it belongs to the user, and neither the group nor others may write in
  it (so not `/tmp`);
- it is not the top of a mounted volume;
- no part of the name as given is a symbolic link that an ordinary user
  made (root's links are the system's layout).

Otherwise only the file itself is allowed. The second test means
something only for an ordinary user, as the session's user is (the one
`/etc/autologin` names): root owns `/etc`, so `deskweb /etc/motd` typed
in a root shell would allow all of `/etc`. A hidden file is not opened at
all: if any part of its resolved path begins with a dot, no rule is made,
whether it was named directly or through a link. That keeps
`deskweb ~/.config/expedition-cookies/cookies` and a link in a
downloaded archive that leads to `~/.ssh` from opening anything.

For the places a web page is usually kept that comes to:

| the file is | that window can read |
|---|---|
| in a folder of yours below the home folder (`~/Documents`, `~/Documents/site`, `~/Downloads`) | the file, and the folder it is in with all below it (opened in `~/Documents`, that is all of `~/Documents`) |
| in the home folder itself | the file alone: its pictures and style sheets do not show, and a link to a page beside it is refused with the text above |
| in `/tmp`, in a folder others may write in or that is not yours (a CD-ROM, a shared disk), at the top of a volume, or reached through a link you made | the file alone |
| hidden or in a hidden folder, the Trash (`~/.Trash`) among them | nothing: the window shows the text above. Move the file out first. |

Opening a file is the user's choice and a page cannot make it, but it
holds for the whole run: pages read later in that window can reach that
file, and that folder if it was allowed, too. With Finder the choice is
one double-click, and the file that is opened is itself read by
Expedition: a page that somebody else wrote and that lies in
`~/Documents` or `~/Downloads` is read by a `deskweb` that can read that
folder, and send what it reads to any server. Every window is a process
of its own, so a window opened from the Dock or the menu has none of
this.

### If Expedition cannot confine itself

A kernel without Landlock (not built, left out of `lsm=`, or older than
version 6) or without seccomp filters cannot confine Expedition, and
neither can a failure on the way (no starter, no rule for the helper).
Then Expedition fetches nothing from the network. The home page and the
status line say so, with the reason, and an `http:` or `https:` address
is answered with the same text. Files on the computer still open.
`deskweb` then applies whichever of the two layers the kernel does have
(on a kernel without Landlock, its list of system calls), restricts its
connection to the desktop as always, and neither reads nor writes the
bookmarks or the preferences: a page that took over an earlier, confined
run could have written those files. Command-I still turns pictures off
until Expedition quits.
The helper decides for itself in the same way: started on such a kernel
it fetches nothing and answers `error The part of Expedition that reaches
the network could not confine itself (...)`.

`EXPEDITION_NOSANDBOX=1` in the environment runs Expedition and the helper
unconfined, as before: there is no starter and `deskweb` starts the helper
itself. The home page then says that Expedition is not confined. The
connection to the desktop is still restricted, and the helper still
refuses this computer's own addresses.

The lists of system calls are written for m68k. A build for another
processor on Linux (PowerPC) has no confinement and switches the network
off in the same way unless `EXPEDITION_NOSANDBOX=1` is set; that image has
no helper in any case, and keeps no bookmarks. A build for a system that
is not Linux (the host tests on macOS) leaves all of this out.

### What a page that took over can still do

If a page takes over `deskweb` it can:

- read and change the files in `~/Downloads/Expedition` (what the user
  saved with Command-S or downloaded), the bookmarks (a bookmark could then lead to
  a look-alike of the site it names) and the preferences (pictures on or
  off), read `/usr/share/doc`, and read
  the file the window was opened with (from Finder or the command line)
  and, where that was allowed, its folder;
- read the names and passwords given on the sign-in page since
  Expedition started (they are in its memory), and send them to any
  server;
- leave files in `~/Downloads/Expedition`. None can be a program for
  Linux (no execute bit, no folder, no link). But Finder acts on a file's
  ending when it is double-clicked (an archive is expanded, a disk image
  mounted, a `.macapp` shortcut followed), and Preview, Finder and the
  Macs that would open such a file are not confined like this;
- ask the starter for any `http:`, `https:` or `ftp:` address, with any form body for the first two,
  on the Internet and on the local network, and read the reply. That
  sends out anything it could read, and it carries the user's cookies:
  the page can act as the user on every site the user is signed in to.
  Addresses of this computer itself are refused;
- learn whether a path exists and its size and dates (`stat` is not
  Landlock's to refuse), but not read it;
- draw what it likes in its one window and title it as it likes, and
  while the user is working in that window read the clipboard and replace
  it with text of its own. What the user pastes elsewhere afterwards is
  then the page's text. Terminal does not run it: it turns every control
  character in pasted text into a blank, line ends among them
  (`terminal.c`), so the text stands on the command line until the user
  presses Return;
- use memory up to its limit and all the processor time it is given, and
  fill the disk through `~/Downloads/Expedition`.

A page that has not taken over can still start a download, as in other
browsers: by a link, a form, or by sending the reader on (a "your download
will start shortly" page). The file goes to `~/Downloads/Expedition` only,
one at a time, under a name that cannot be hidden or lead elsewhere, and
nothing in it is run until the user opens it.

It cannot read the cookie jar, `~/.ssh`, the rest of `~/.config`, dot
files in the home folder, `/etc` or another user's files, nor
`~/Documents` or the rest of `~/Downloads`, unless the user started that
window with a file there, which lets it read the folder that file is in
and all below it ([Local files](#local-files)); cannot write outside its
two folders; cannot
start a program, signal or trace a process, or make a socket; cannot
read the clipboard from the background, nor set it there later than five
seconds after the user left its window (and not over a newer copy);
cannot open a second window,
come to the front, open a document or an application through the
desktop, or draw outside its window; and cannot read keys from, or write
to, the terminal it was started from.

If a server takes over the helper (through libcurl or Mbed TLS) it can:

- connect by TCP and send UDP to any address the user can reach,
  including services on this computer (the check on addresses is the
  helper's own code), and bind UDP ports. It cannot listen for TCP;
- read and rewrite the whole cookie jar, so every site's cookies, and send
  them anywhere;
- read the certificates, `/etc/resolv.conf` and `/etc/hosts`;
- hand `deskweb` any reply it likes for that one request, which `deskweb`
  reads as it reads any page;
- use memory up to its limit and processor time until the starter ends
  it: when the page is stopped or closed, or two seconds after it closes
  its pipe.

It cannot read or write any other file of the user, start a program, or
signal anything.

The starter reads only fixed-size messages from `deskweb` and nothing from
the network. Whoever took it over as well could read the files in `/etc`
that the user can read, run the helper, write the cookie folder and reach
the network.

Not done: a limit on processor time or on disk space; refusing private
network addresses; confining Preview, Finder's Quick Look and the
programs that expand archives, which open what Expedition saved.

### Testing it

`deskweb --confine-test` and `/usr/libexec/expedition-fetch
--confine-test`, run as an ordinary user, apply the real confinement in
child processes and then try what must fail (writing a dot file in the
home folder, reading `~/.ssh`, `~/Documents`, another download in
`~/Downloads` and `/etc/shadow`, a socket, `execve` of `/bin/sh`, a
signal to the parent, `ptrace`, `fcntl(F_SETOWN)`, raising a limit, a
link or a program in `~/Downloads/Expedition`, an address on this
computer) and what must work (a file in `~/Downloads/Expedition`, the
bookmarks, the cookie jar, a helper started through the starter that
reaches the network with `EXPEDITION_LOCAL=1`). Each prints one `PASS` or
`FAIL` line a test and ends with status 0 only if all passed. With
`landlock` or `seccomp` after the option only that layer is applied,
which shows that each refuses its part alone. The tests make a few files
named `confine-test` and remove them.

`deskweb --confine-test desk` needs the desktop running. It connects as
Expedition does, restricts the connection, and sends what a page that
took Expedition over would: a frameless raw-input window, the desktop's
and Finder's windows, `DESK_OPEN`, the MacBox settings, every other
message type as a bare header, the clipboard from the background and
from a window the user has not touched, a second window, and another
after closing the first. Each must be refused. Then it sends eight
refused messages on one connection, after which the desktop must have
closed it, and sixteen refused looks at the clipboard on another, which
must still get its window. The test spreads its questions over several
connections so that none is closed before its turn. A small window opens
for a moment.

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
source asked for and then given up, and sources cut short. Downloads:
which replies are kept (attachments, archives, pictures it cannot show)
and which shown, the names they are kept under (a server's name, escaped
and UTF-8 names, paths and hidden names that must not come through, long
names that keep their ending), and with a shell script for a helper a
reply of 300 KB written to a file as it came past a page limit of 4 KB,
a short reply that is not paused, and a file that cannot be written. For
reading, on `reader-article.html` (a page with `<main>`, an article and
furniture), `reader-plain.html` (no such marks, a table for its layout),
`reader-links.html` (all links) and `reader-script.html` (built by
scripts): what the reader view keeps and leaves out, its fall back to the
whole page, the view as a state of the window (a link, Back, the home
page, a typed field, also where the view shows fewer fields), the notice
on pages built by scripts, its link and the status line, short pages that
get no notice (with a tag manager's hidden frame or a counting picture in
`<noscript>`, and with sentences that only mention JavaScript), frames
that get no link, that nothing goes to FrogFind without a click or the key,
FrogFind's address for pages over HTTP and HTTPS, with a name and
password, and for hosts it is not told of, pictures off with one fetched
by a click and a linked one, that Command-E fetches no picture again, the
prefs lines, which fetches may carry cookies and which hosts are one
site, tracking pictures left out, and the reader view on pages cut short
and damaged (200 rounds a page). Short pages in the test itself check the
rules that keep the view from losing the text: teasers and comments in
`<article>`, names with a topic in them, a frame named for its side bar,
titles in headers and linked headlines, a form and a link around the main
part, the page's colours, and pages of which the view would show nothing
(a frame in a menu, beside an empty main part). Last, both views
together with the rest: finding, Select All and copying, a field typed in
while the window's width crosses an `@media` width, a `file:` link, the
source and the way back, saving, bookmarks and their remove links, and
pictures off through another width. Then the order the application
starts in: the home page is made with the window, before the bookmarks
are read and before a failed confinement is known, and must be made
again with both (in its place in history, and not while a page named on
the command line is on its way). Last, the faces on `fonts.html`: font
lists as `font-family`, the `font` shorthand and `<font face>` give them,
the elements in Mono, plain text in Mono, every fragment as wide as its
characters' advances and drawing it moving the pen as far, `<pre>` in
columns, and each bundled face of one width where it is Mono, with ink
for every character but the blanks and inside its line. It writes
pictures of the window to `desktop/obj/shots` (`web-20-fonts`,
`web-21-fonts-end` for the faces).

The redirect rule of the helper is not in these tests: the helper needs
libcurl. It was tried on the build host (libcurl 8.7.1) against a local
server that redirects to the same and to another host and records the
`Cookie` headers it gets, and the QEMU test below does the same with the
m68k helper, through the starter.

Nothing is confined in that test. `test_confine` builds the seccomp filter
for each list shape and runs it in a small interpreter: both byte orders,
arguments at either place (the m68k kernel shifts them by one), every
number from 0 to 599, masks and error answers. It also checks which
addresses the helper refuses, and, in a home folder made for the test,
how much `deskweb FILE` opens for files in the home folder, in a folder
of it, in hidden and shared folders, and behind links, and that the
descriptors a launcher left open are closed. `test_clip` checks the
clipboard's rules for a restricted connection, the list of messages and
window flags such a connection may send, and after how many refused
messages it is closed.

`python3 tools/expedition/qemu-test.py [--online]` boots the desktop on a
QEMU Quadra 800. It checks that the kernel has Landlock and seccomp, runs
both self-tests as the logged-in user (whole, and each layer alone) and
the desktop's side (`--confine-test desk`), starts Expedition from the
menu, and checks that it and its starter are confined, have their limits
and hold no terminal, and that the desktop logged the restricted
connection. It reads a page with a picture from a server on the host,
and checks that a cookie jar in the old place is moved and still sent,
that Command-V in the address field pastes what another program copied
and Command-C there sets the clipboard, that a server with a self-signed
certificate is refused before any request, and that no system call was
refused. It clicks the Dock's Expedition tile: with no Expedition open
that starts one, and with Terminal in front of Expedition's window it
brings the window forward (the address typed next is fetched) and starts
no second one, which shows that the restricted connection may still mark
its window as Expedition's. Then it starts Expedition from a shell with
two descriptors too many, which must be closed, keeps a bookmark, saves
a page in `~/Downloads/Expedition`, and checks that a jar left beside
the bookmarks by then is not taken. It opens a file in `/usr/share/doc` and the page it
saved; is refused a file in `~/Documents`, another download in
`~/Downloads`, `/etc/passwd`, and an address on this computer where a
program listens (which must receive nothing, and which the helper
reaches with `EXPEDITION_LOCAL=1`). Then it opens a file named on the
command line in a folder of the user's (with the file beside it), one
given by its whole path as Finder gives it, with a `#`, a blank and a
`%` in its name, one in `/tmp` (without the file beside it), and is
refused the cookie jar named the same way. Started with nothing, its
first home page must list the bookmark kept before (the test saves that
page and reads the file). Then reading, with three
names for the host computer in the guest's `/etc/hosts` that make two
sites of it, and a cookie of each in the jar: a page whose pictures and
style sheet are sent on to the same host, to another host of the page's
site, to another site, and from there back. The test's server records
the `Cookie` header of each request: the cookies must go along within
the host, the site's cookie alone to the site's other host, and nothing
to the other site (whose own cookie is in the jar) nor back from it; the
helper run by hand with `-s` must answer `moved` and ask the other host
nothing; counting pictures must not be asked for. Command-E must fetch
nothing, the next page must come in the reader view (the picture in its
main part is fetched, the one in its menu only when the view is turned
off), Command-I must write `pictures off` to the prefs file and the next
page's picture must wait, and an Expedition started afterwards must read
that choice once it is confined. Last it reads the desktop's
log: the desktop must have refused the self-test's messages and closed
the connection that kept sending them, and must have refused nothing,
the clipboard included, to any of the Expeditions that were run.
`--online` also reads https://example.com/ (with the helper alone and in
the confined browser) and a Wikipedia article, and asks FrogFind's reader
for https://example.com/ over HTTPS: with the helper alone, and with
Shift-Command-E in the confined browser, where the page saved afterwards
must be FrogFind's answer for that address. That sends two requests to
FrogFind, a service of someone else, each time the test is run. Results go to
`out/expedition`. Finder itself is not driven: the test starts `deskweb`
with a path as Finder does.

`--no-landlock` boots the same kernel with `lsm=capability` instead, and
checks that the helper and Expedition fetch nothing and say why, that
`deskweb` still filters its system calls and keeps neither a bookmark nor
a preference, and that `EXPEDITION_NOSANDBOX=1` brings the network back
(where `deskweb` itself starts the helper, with `-s` for the page's
picture). Results go to
`out/expedition-no-landlock`.

## Measured

On 23 December 2026, QEMU Quadra 800 with 64 MB, 640x480 in 256 colours,
Linux 6.18.68 with Landlock version 7: all 76 steps passed with
`--online`, and all 11 with `--no-landlock`. The self-tests passed whole
(70 lines for `deskweb`, 35 for the helper), with each layer alone, and
against the desktop (41 lines). No system call was refused while
browsing, and the desktop refused nothing to the nine Expeditions the
test ran. `deskweb` used 1.8 MB of resident memory with the test page and
its picture and 5.7 MB with the Wikipedia article "Mac (computer)" and
its pictures; the starter showed 0.7 MB, nearly all of it pages it shares
with `deskweb`. With the page budget of this machine `deskweb` had 2.9 MB
mapped and an address space limit of 30.9 MB; the starter 2.6 MB and
18.6 MB. In the m68k `desk` the browser's code is about 131 KB, of which
the confinement and its self-tests are 24 KB and the reader view's tables
4 KB; the helper is 838 KB.

In that run the cookie rules held through the starter: of the twelve
requests for the pictures and the style sheet of the test's page, the
six on the page's own host carried its cookies, the one on the site's
other host the site's cookie alone, and the five that went to the other
site, or back from it, carried none, though the jar held a cookie for
that site. FrogFind's reader answered the m68k helper's Mbed TLS over
HTTPS, alone and from the confined browser, with its page that asks for
one more click.

On 29 December 2026 Cloudflare's limit was measured from a fast computer,
with curl through a relay that held back the client's records: example.com
answered when the client's Finished came 12 or 13 s after the connection
was opened, and closed the connection at about 15 s when it came at 20 s
(curl's error 56, the read that finds the connection closed) or when the
ClientHello came at 30 s. A request held back 60 s after the handshake
was still answered. The same day, in QEMU on a host so loaded (load
average about 250) that a handshake took 26 to 105 s, the m68k helper
reached Hacker News, CNN Lite, NPR's text site, Gutenberg, FrogFind,
example.org and IANA, and was cut off by example.com (three times),
www.cloudflare.com and 68k.news, all behind Cloudflare. On 23 December,
on a quiet host, example.com had answered in the same emulator. With the
guest held to about the speed of a 25 MHz 68040 (`-icount 6`), the helper
was cut off by example.com after 25 s, with the message above, and
reached www.cloudflare.com (38 s), Hacker News (50 s) and NPR's text
site (10 s); Expedition showed the failure page with its FrogFind link
for www.cloudflare.com, which cut it off that time. A Mac at about that
speed is near Cloudflare's limit: some tries pass and some do not. These
are emulator times, not a measurement of a real Mac.

What confining costs, in QEMU only: `deskweb` and its starter confined
themselves in 11 ms and the helper in 2 ms; ten fetches of the test page
by the helper took 0.25 s confined and 0.18 s with
`EXPEDITION_NOSANDBOX=1`, one run each (a run of the same code an hour
earlier gave 15 ms, 2 ms, 0.16 s and 0.14 s: the emulator's clock is
coarse). Every system call of a confined process also runs its filter, or is answered from the kernel's cache for
calls that are simply allowed ([sandbox.md](sandbox.md) 2.3); that cost
was not measured apart.

QEMU is far faster than a real 68k Mac: these runs say nothing about how
long confining, a TLS handshake or a JPEG takes on a 68030. Expedition
has not been run on a real Mac yet, confined or not.
