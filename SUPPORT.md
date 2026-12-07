# Getting help

Search [existing issues](https://github.com/mxhm11cr/WSM/issues) first. Add details
to a matching report instead of opening duplicates. Use the setup, runtime/app
or feature-request form that fits the problem.

For informal questions, community help and testing feedback, join the
[WSM Discord server](https://discord.gg/xYSAg4SfAJ). Use GitHub issue forms for
reproducible bugs so diagnostics and investigation remain in one place. Report
security vulnerabilities through the private channel in SECURITY.md.

## Setup diagnostics

Record the Orchard version, stage/percentage, elapsed time, Windows version, drive
type/free space and whether this is a fresh setup or a retry. Preserve evidence
before restarting or retrying where possible.

- Attach `<Orchard root>/logs/provision.log`, or explain if it could not be obtained.
- A matching PPM is optional but **strongly recommended**: for example
  `logs/installer-error-screen.ppm`, `logs/last-installer-screen.ppm`,
  `logs/last-signin-screen.ppm` or `cache/tmp/prov_screen.ppm`, when present.
  Names vary by stage/build; use the screen from the failed attempt, not an
  unrelated older image. ZIP a PPM if GitHub does not accept its extension.
- An exported Orchard diagnostic report and its accompanying screenshots also help.

## Orchard or Mac app problems

Use Orchard Settings → **Save diagnostic report** (or the diagnostic export offered
by setup). Attach the generated `Orchard-diagnostics-*.txt` report and relevant
accompanying image files. The report is usually saved to the Windows Desktop;
follow the actual saved path shown by Orchard. Include the app/version, exact
reproduction steps, expected/actual behavior and relevant scaling/device details.
If export does not work, state that and attach available relevant logs instead.

Review files before uploading. Do not post passwords, tokens, private SSH keys,
Apple Account information, full runtime disks or unrelated personal files.
Redaction is helpful but not a guarantee that every sensitive detail is removed.

## Uninstalling

[docs/UNINSTALL.md](docs/UNINSTALL.md) lists where Orchard stores files, settings and
shortcuts, what the uninstaller keeps or deletes, how to remove Orchard by hand and
what to do when a chosen storage drive is gone. If the uninstaller reports
leftovers, attach `%TEMP%\Orchard-uninstall.txt` to your report.

For vulnerabilities use [private reporting](SECURITY.md). Orchard is in active
development: reports need time to reproduce, investigate and test, and support
or compatibility cannot be guaranteed for every system or application.
