# Custom HP LaserJet M1120 MFP driver for Apple Silicon Mac

A minimal, from-source print pipeline for the HP LaserJet M1120 MFP,
built to run natively on Apple Silicon. It bypasses HP's abandoned macOS
driver entirely.

## Why this exists

HP never updated the M1120 MFP's macOS support past the Intel era, and
Apple Silicon's stricter security model (System Integrity Protection,
signed system volumes) blocks the old HP background services from
running at all — no driver reinstall or compatibility mode fixes that.

This project reconstructs printing (and, via a separate Printer
Application, full "shows up in Printers & Scanners" integration) from
scratch, using:

- **[foo2zjs](http://foo2zjs.rkkda.com/)** (GPLv2+, by Rick Richardson)
  — an existing, already-reverse-engineered open-source encoder for the
  proprietary **XQX** wire protocol this printer family speaks
- **[PAPPL](https://www.msweet.org/pappl/)** (Apache 2.0, by Michael R
  Sweet) — the modern, officially-recommended framework for building
  CUPS Printer Applications, which is what replaces the old-style
  driver model that Apple's security model has made obsolete

Everything here was built and verified iteratively against real
hardware — see the commit history / troubleshooting notes throughout
this README for the actual bugs hit along the way (wrong USB
interface, resolution mismatches, etc.), in case you're adapting this
for a similar but not identical HP host-based printer.

## Made with Claude
The entirety of this project, including patches, debugging and this README,
was developed collaboratively with Claude, Anthropic's AI assistant.

## License

The original integration code in this repo (`xqx_usb_send.c`,
`printer_app/m1120-printer-app.c`, build scripts, this README) is MIT
licensed — see `LICENSE`. The bundled `foo2zjs_src/` directory is
GPLv2+ code from the foo2zjs project and keeps its original license
(see `foo2zjs_src/COPYING`) — if you redistribute a binary built from
it, GPL obligations apply to that binary specifically. PAPPL (fetched
separately, not included in this repo) is Apache 2.0.

## How it works

The M1120 is a "host-based" printer — it has almost no onboard
intelligence. All rasterization happens on your Mac, and the resulting
bitmap is encoded into HP's proprietary **XQX** wire protocol before
being sent to the printer.

```
your PDF/PS file
      │
      ▼
  Ghostscript          (rasterizes to a 1-bit monochrome bitmap)
      │
      ▼
   foo2xqx             (encodes the bitmap into XQX + PJL wrapper)
      │
      ▼
 xqx_usb_send           (writes the raw bytes to the printer's USB
      │                  bulk endpoint via libusb)
      ▼
   printer
```

Nothing here touches CUPS filters or PPDs, so it isn't blocked by SIP
or Apple's locked-down `/usr/libexec/cups/filter` directory.

## Confirmed working configuration

This has now been tested end-to-end on real M1120 hardware and **prints
successfully**. The working pipeline:

- Ghostscript rasterizes at **600x600 dpi** (the M1120's actual max
  resolution — 1200x600, borrowed from the related M1005 MFP's usage
  examples, causes the printer to silently accept USB data and do
  nothing)
- `foo2xqx -r600x600 -g5100x6600 -p1` encodes to XQX
- `xqx_usb_send` sends to **interface 1, endpoint 0x02** — the
  standard USB Printer Class interface. Interface 0 (vendor-specific
  class 0xff, endpoint 0x01) accepts bulk writes without any USB-level
  error but the printer never acts on them; it's apparently used for
  something other than the print job itself (status/diagnostics).

These are now the built-in defaults in both `xqx_usb_send.c` and
`m1120-print.sh` — you shouldn't need to pass `-i`/`-e` flags for this
printer. They're kept configurable in case you're adapting this for a
different but related HP host-based model, where the working
interface/endpoint may differ.

## USB identifiers

- Vendor ID: `0x03F0` (HP, Inc.)
- Product ID: `0x5617` (M1120 MFP, base non-networked model)

## Setup on your Mac

### 1. Install build dependencies

```bash
brew install ghostscript libusb
```

### 2. Build the XQX encoder

```bash
cd foo2zjs_src
make
./foo2xqx -V     # should print a version string, confirms it built OK
```

If this fails to compile, the error will almost certainly point at a
missing header or a glibc-ism I didn't catch in the Linux sandbox —
paste me the error and we'll patch it.

### 3. Build the USB sender

```bash
cd ..
clang -O2 -Wall -o xqx_usb_send xqx_usb_send.c \
    -I$(brew --prefix libusb)/include \
    -L$(brew --prefix libusb)/lib -lusb-1.0
```

### 4. Remove the printer from macOS's print system (recommended)

If the M1120 is added under Printers & Scanners, remove it first so
macOS's own print subsystem doesn't hold the interface.

### 5. Print a test page

```bash
chmod +x m1120-print.sh
./m1120-print.sh foo2zjs_src/testpage.ps
```

(Any PDF or PS file works too, not just `testpage.ps`.)

### 6. If it doesn't print on your unit

Firmware/USB descriptor layout can vary slightly between individual
M1120 units. Run `./xqx_usb_send -l` to see your printer's actual
interfaces and endpoints, and pass overrides if they differ from the
defaults:

```bash
./m1120-print.sh document.pdf   # uses defaults: -i 1 -e 0x02
# or manually:
gs ... | foo2zjs_src/foo2xqx ... | ./xqx_usb_send -i <N> -e 0x<XX>
```

## Known issues / things to explore next

- Only single-page PostScript has been tested so far — multi-page
  documents and A4 paper (`-p9` instead of `-p1`) haven't been
  verified yet.
- No duplex, tray selection, or density tuning has been tested beyond
  the defaults foo2xqx ships with.

---

# Part 2: Making it a real macOS printer (Printer Application)

The instructions above give you a command-line print pipeline. This
section covers `printer_app/`, which turns that pipeline into a proper
background service that macOS discovers automatically and lists in
**System Settings > Printers & Scanners**, so any app's normal Print
dialog works — no more running a shell script by hand.

## Why this approach

The traditional "PPD + CUPS filter" driver model doesn't work on
modern macOS: SIP locks down `/usr/libexec/cups/filter` and
`/usr/libexec/cups/backend`, which is exactly what broke HP's original
driver for this printer in the first place.

The current, correct replacement is a **CUPS Printer Application** —
a self-contained background program that speaks IPP, advertises
itself over Bonjour/mDNS, and gets discovered by macOS like any
AirPrint printer. It has no dependency on any protected system
directory. [PAPPL](https://www.msweet.org/pappl/) is the official
framework for building these, maintained by CUPS's original author.

`printer_app/m1120-printer-app.c` is built on PAPPL. Two things make
this simpler than you might expect:

- **PAPPL handles USB device discovery itself**, and its logic
  specifically looks for the *standard USB Printer Class* interface
  (class `0x07`, subclass `0x01`) — which, per our own hands-on
  testing, is exactly interface 1 on your M1120, the one that
  actually works. It will automatically skip interface 0 (the
  vendor-specific dead end). No custom libusb code needed.
- **PAPPL rasterizes PDFs itself** and hands the driver plain
  scanlines directly, so Ghostscript isn't needed inside this program
  either — `xqx_usb_send.c` from Part 1 is also no longer needed,
  PAPPL's own device layer replaces it.

The driver's job shrinks down to: accumulate each page's scanlines
into a standard PBM file, then at the end of the job hand that whole
file to the same `foo2xqx` binary from Part 1, and stream its output
to the printer via `papplDeviceWrite()`.

## What's been verified vs. not

**Verified:** The driver source compiles cleanly against real PAPPL
headers (checked by building PAPPL from source in a sandbox and
compiling this file against it — zero warnings). The architectural
approach (USB class-based interface selection, PBM header format
`foo2xqx` expects, PAPPL's raster callback structure) was confirmed
against PAPPL's and foo2xqx's actual source code, not guessed.

**NOT yet verified — this needs your hands-on testing, same as Part
1 did:**

1. **Bit polarity.** PBM format uses `1 = black`. Whether PAPPL's
   `PAPPL_RASTER_TYPE_BLACK_1` scanlines use the same convention is
   assumed, not confirmed. If a test print comes out **fully
   inverted** (mostly black instead of mostly white), that's the
   cause — the fix is a one-line change in `m1120_rwriteline()`
   (inverting each byte), already flagged with a comment in the code.
2. **Margins.** The values in `m1120_driver_cb()` are reasonable
   estimates, not measurements from your actual printer.
3. **Only Letter paper is wired up.** Selecting A4 in the print
   dialog won't currently change the `-g`/`-p` flags passed to
   `foo2xqx` — every job is encoded as Letter regardless. Small fix,
   just not done yet.
4. **Status reporting** (paper out, cover open, etc.) isn't
   implemented — the printer will just always show as "ready" in
   macOS. Cosmetic, not a blocker.

## Setup on your Mac

### 1. Install PAPPL

PAPPL doesn't have an official Homebrew formula, so install it from the
`shawnz/printing` tap instead:

```bash
brew tap shawnz/printing
brew install pappl
```

Then check what actually got installed, since PAPPL has a newer
v2.x branch with different internal library naming (`pappl2` instead
of `pappl`) that may or may not be what this tap ships:

```bash
pkg-config --list-all | grep -i pappl
brew info pappl
```

If it reports something other than plain `pappl`, edit
`printer_app/Makefile`'s `PAPPL_CFLAGS`/`PAPPL_LIBS` lines to use the
actual package name `pkg-config` found, and double check the
`#include <pappl/pappl.h>` line at the top of
`m1120-printer-app.c` matches where the headers actually landed
(`brew --prefix pappl` then look under `include/`).

### 2. Build

```bash
cd printer_app
make
```

This builds both `foo2xqx` (in `../foo2zjs_src/`) and
`m1120-printer-app`.

### 3. Test run in the foreground first

Before installing as a background service, run it directly so you can
see errors immediately:

```bash
./m1120-printer-app server
```

Leave this running, then in a browser go to `http://localhost:8000` —
PAPPL serves a built-in web interface where you should be able to see
the M1120 listed (assuming it's plugged in and `m1120_autoadd()`
correctly matched its device ID — see troubleshooting below if not).

### 4. Add the printer from macOS

With the server running, open **System Settings > Printers & Scanners
> Add Printer**. It should appear as an IPP/Bonjour-discovered
printer. Add it, then print a real test page from any app (TextEdit,
Preview, etc.) — this is the real end-to-end test.

### 5. Install as a persistent background service

Once step 4 actually produces a page:

```bash
sudo make install
cp org.m1120printerapp.server.plist ~/Library/LaunchAgents/
launchctl load ~/Library/LaunchAgents/org.m1120printerapp.server.plist
```

This makes the server start automatically at login. Logs go to
`/tmp/m1120-printer-app.log` and `.err` if anything needs debugging
later.

## If the printer doesn't show up at all

- Check `m1120_autoadd()` is actually matching — the M1120's USB
  device ID string needs to contain "M1120" in its `MDL`/`MODEL`
  field for the driver to claim it. Confirm what string your printer
  actually reports (PAPPL's web interface or `ioreg -p IOUSB -l` can
  show this) and adjust the `strstr()` check if it differs.
- Confirm nothing else (like the earlier `xqx_usb_send` testing, or
  macOS's own generic driver) still has the printer added under
  Printers & Scanners — remove any old entries first.

## If it shows up but the printed page is wrong

Work through the "NOT yet verified" list above in order — bit
polarity first (since an inverted page is the most obvious/visible
failure), then margins, then paper size.
