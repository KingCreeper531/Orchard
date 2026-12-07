# Security policy

## Supported versions

Security fixes target the latest stable Orchard release. Update before checking
whether an issue remains reproducible. Older versions do not have a separate
security maintenance branch. This policy does not imply a completed security
audit or guarantee that Orchard or its bundled components are free of vulnerabilities.

## Report a vulnerability privately

Use [Report a vulnerability](https://github.com/mxhm11cr/WSM/security/advisories/new)
in this repository's Security tab. Do not post exploit details or sensitive
information in public issues, pull requests or Discord messages.

Include the affected Orchard version, Windows version, relevant configuration,
reproduction steps, expected security boundary, potential impact and a minimal
proof of concept where appropriate. Test only systems you own or have permission
to assess. Reports involving the daemon, local APIs, shared files, guest/host
integration, updates or packaged components are relevant.

Never upload passwords, access tokens, Apple Account credentials, private SSH
keys, full runtime disks or unrelated personal files. Review diagnostic reports
and screenshots before sharing; automatic redaction may not remove everything.

Ordinary setup failures, app compatibility problems and feature requests belong
in the public issue forms, with appropriate non-sensitive diagnostics. For an
upstream component vulnerability, identify the component so we can coordinate
with its maintainers rather than disclosing it publicly prematurely.

## Response and disclosure

We aim to acknowledge private reports within seven days. This is a best-effort
target, not a guaranteed service level or fix deadline. We will investigate,
communicate progress when possible and coordinate disclosure after assessing
the report. Please allow time for reproduction, a fix and verification.

## Signed updates

Orchard checks a downloaded installer's size and the SHA-256 digest GitHub publishes for
it. That catches a damaged download, not a compromised release: whoever can publish
the installer can publish its digest. So the updater also:

- verifies the installer's Authenticode signature when it has one, and refuses one
  that is broken or not trusted (an unsigned installer is still accepted, as today's
  releases are not Authenticode-signed);
- in builds that pin an update key, installs only releases that carry
  `Orchard-Setup-<version>.exe.sig`, an ECDSA P-256 / SHA-256 signature by that key over
  the installer's name and digest (so an older signed installer can't be served as a
  newer version). Such builds also skip `winget upgrade`, whose download Orchard can't check.

Upstream WSM builds pin no key or publisher and behave as before. A fork that wants
signed updates:

1. creates a key pair once with `packaging\sign-update.ps1 -NewKey -KeyFile <path>`
   and keeps the key file offline (a password manager or a CI secret);
2. puts the printed public key into `kUpdatePublicKey` in
   `src/orchard-runtime/src/updater.cpp` (or builds with `/DORCHARD_UPDATE_PUBLIC_KEY="..."`;
   `ORCHARD_UPDATE_PUBLISHER` likewise pins an Authenticode publisher name);
3. signs every release with
   `packaging\sign-update.ps1 -Installer Orchard-Setup-<version>.exe -KeyFile <path>`
   and uploads the resulting `.sig` next to the installer.

Losing the key means users of builds that pin it can only update by reinstalling;
a leaked key should be replaced by shipping a build with a new one.

## Local API

`orchardd` serves Orchard's Manager and its programs over HTTP on `127.0.0.1:17421`. Listening
on loopback alone doesn't keep anyone out: a web page in any browser can send it
requests, DNS rebinding can make a site look same-origin with it, and macOS reaches the
host's loopback as `10.0.2.2`, so a Mac app's requests arrive from `127.0.0.1` too. So
every request must pass these checks (`src/orchard-runtime/include/orchard/api_auth.hpp`):

- `Host` is `127.0.0.1:17421` or `localhost:17421` (port optional), which refuses
  DNS-rebinding pages;
- `Origin`, if present, is Orchard's own (`null` and other sites are refused), and
  `Sec-Fetch-Site`, if present, is `same-origin` or `none`. There are no CORS headers;
- except for the static UI files (`/`, `/setup`, `/ui/*`, which hold no secrets),
  the request carries the API key in `X-Orchard-Token`, compared in constant time.

The key is 32 random bytes (`BCryptGenRandom`), new every time `orchardd` starts. It's
never stored in a file: `orchardd` keeps it in a named memory section (`Local\Orchard-ApiKey-17421`)
that only the signed-in Windows user can open, and not lower-integrity processes of that
user such as browser sandboxes. The Manager window adds it to its pages' requests to
`orchardd` from outside the page, so page scripts never see it; `orchardlaunch` (shortcuts,
Explorer installs, sign-in start) reads it for each request. macOS can't open Windows
kernel objects, and the key isn't in any file the Windows share could expose.

This keeps out web pages and macOS. It is not a boundary against other programs running
as the same Windows user, which can already read and change Orchard's files.
