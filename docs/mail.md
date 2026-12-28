# Mail with Mutt

Copland OS has a native text-mode mail client, [Mutt](http://www.mutt.org/)
2.2.16. It reads mail over IMAP (IMAPS or STARTTLS), POP3 and local mbox
files and sends through SMTP (SMTPS or STARTTLS), all from the desktop's
Terminal. Mutt is in the app catalog, not the boot image
([linux-apps.md](linux-apps.md)).

## Install

Serve the catalog from the build host (`python3 -m http.server 8080 --bind
127.0.0.1 --directory out/apps`, see [linux-apps.md](linux-apps.md)), then in
Terminal as your regular user:

```sh
copland-app install mutt
mutt -v
```

The download is 2.7 MiB and is checked against the digest in the boot image.
The image already holds `/etc/Muttrc` (the system defaults below), the CA
bundle `/etc/ssl/certs/ca-certificates.crt` and the terminfo entries Mutt
needs. Check the Mac's clock before connecting: TLS refuses a certificate
that is not yet valid.

## Set up an account

Create `~/.muttrc` with nano. This is an example for a provider that offers
IMAPS on port 993 and SMTPS on port 465. Replace the values. Many
providers require an app password, not your account password.

```
set realname  = "Your Name"
set from      = "you@example.org"
set imap_user = "you@example.org"
set imap_pass = "app-password"
set folder    = "imaps://imap.example.org:993/"
set spoolfile = "+INBOX"
set postponed = "+Drafts"
set record    = "+Sent"
set smtp_url  = "smtps://you@example.org:app-password@smtp.example.org:465"
```

* For SMTP on port 587 with STARTTLS use `smtp://...@smtp.example.org:587`;
  `/etc/Muttrc` sets `ssl_starttls` and `ssl_force_tls`, so Mutt never
  falls back to plain text.
* For POP3: `set pop_host = "pops://you:password@pop.example.org"` and
  `set spoolfile = "pops://..."`, then press `G` to fetch.
* Keep the password out of the file: `chmod 600 ~/.muttrc`, or leave
  `imap_pass` unset and Mutt asks once per session. (`source "gpg -d ..."`
  is not available, there is no GnuPG.)
* A server whose certificate is not signed by an authority in the bundle
  (self-signed, a private CA) makes Mutt ask. Press `a` to accept it
  always; it is saved in `~/.mutt_certificates`.

## Keys to get started

| Key | Does |
| --- | --- |
| Up, Down, Return | choose and open a message |
| Space, `-` | next, previous page of a message |
| `q` | back, or quit from the index |
| `c` | change folder (`?` lists them; `=INBOX`) |
| `m` | write a message (nano opens; Control-X, `y`, Return to finish) |
| `r` / `g` | reply / reply to all |
| `y` (compose screen) | send; `q` abandons |
| `d`, `u`, `$` | delete, undelete, apply deletions and flag changes |
| `s` | save to a folder |
| `/` | search; `l` limit the index to a pattern (`~f name`) |
| `a` (compose) | attach a file; `v` (message) lists attachments |
| `?` | help for the current screen |

## What `/etc/Muttrc` sets

* `charset = us-ascii`. The Terminal draws single-byte Mac Roman and maps
  UTF-8 to it, so characters outside ASCII in received mail show as `?`.
  Outgoing mail is sent as us-ascii, falling back to ISO-8859-1 or UTF-8
  if the text needs it. Mutt is built without wide-character display.
* `editor = nano`, `pager = builtin`, mailbox format mbox, threaded index,
  a 30 s timeout and 60 s mailbox check.
* The CA file: Mutt built with OpenSSL has no `ssl_ca_certificates_file`
  (that variable belongs to GnuTLS builds). `/etc/Muttrc` instead does
  `setenv SSL_CERT_FILE /etc/ssl/certs/ca-certificates.crt`, which OpenSSL
  reads.

## What is built in, and what is not

Built: IMAP, POP3, SMTP (authentication PLAIN, LOGIN, CRAM-MD5 through GNU
SASL), TLS 1.2 and 1.3 through OpenSSL, mbox/Maildir/MH, ncurses colours.
Not built: PGP/S-MIME/GnuPG, the header cache (message lists are fetched
again at each start), GSSAPI, IDN, translations. No mailcap file is installed. HTML
mail shows as source; there is no HTML renderer. Pass attachments to other
programs by saving them (`s` in the attachment list). Nothing sends mail from
your own host: you need a mail account on a server.

On a slow Mac a large mailbox is slow to open, because every header is
fetched. In QEMU (not a measurement of a real Mac) three messages
open in a few seconds. TLS handshakes on a 68030 take noticeably longer than
on a modern machine, since the OpenSSL build has no assembly.

## Licence

Mutt is GPL version 2 or later. The binary also contains OpenSSL 3.5 (Apache
License 2.0) and GNU SASL 2.2.5 (library: LGPL 2.1 or later). Apache 2.0
is compatible with GPL version 3 but not with GPL version 2 only, so the
combined `mutt` binary is distributable under GPL version 3 or later. Mutt's
"or later" permits this. The licence texts are in `/usr/share/doc/mutt`,
`/usr/share/doc/openssl` and `/usr/share/doc/gsasl`. Nothing from these
projects is copied into this repository; the build downloads the
release tarballs and checks their SHA-256 (`tools/linux-apps/mutt.sh`).

Mutt supports only OpenSSL and GnuTLS. OpenSSL was chosen over GnuTLS
because it builds with a plain cross compile for generic 32-bit
(`linux-generic32`, no assembly, no threads, no engines), whereas GnuTLS
needs nettle, gmp and libtasn1 and ships a larger binary. Mbed TLS, which
Git and Expedition use, is not supported by Mutt.

## Testing

`tools/linux-apps/mail-test-server.py` is a small IMAPS/SMTPS/STARTTLS
server with a self-signed certificate, and `tools/linux-apps/mutt-test.py
--terminal` boots the desktop in QEMU, installs Mutt with `copland-app`,
sends mail with `mutt -s` over SMTPS and STARTTLS, and in the desktop
Terminal lists a mailbox over IMAPS, reads a message and sends a reply.
Screenshots go to `out/mutt`. POP3, a server with a public certificate and
real hardware are not tested.
