#!/bin/bash
# m1120-print.sh
#
# Prints a PDF or PostScript file to the HP LaserJet M1120 MFP via the
# custom XQX pipeline: Ghostscript rasterizes -> foo2xqx encodes ->
# xqx_usb_send pushes raw bytes over USB.
#
# Usage:
#   ./m1120-print.sh document.pdf
#   ./m1120-print.sh document.ps
#
# Requires (macOS via Homebrew): ghostscript, libusb
#   brew install ghostscript libusb

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
FOO2XQX="$SCRIPT_DIR/foo2zjs_src/foo2xqx"
SENDER="$SCRIPT_DIR/xqx_usb_send"

if [ $# -ne 1 ]; then
    echo "Usage: $0 <file.pdf|file.ps>" >&2
    exit 1
fi

INPUT="$1"

if [ ! -x "$FOO2XQX" ]; then
    echo "Error: $FOO2XQX not found or not built. See README.md." >&2
    exit 1
fi
if [ ! -x "$SENDER" ]; then
    echo "Error: $SENDER not found or not built. See README.md." >&2
    exit 1
fi

# Resolution/geometry set to the HP LaserJet M1120's actual spec (max
# 600x600 dpi). The foo2xqx usage examples default to 1200x600, which is
# correct for the closely-related M1005 MFP but NOT the M1120 -- using it
# here caused the printer to silently drop jobs. -p1 = Letter paper code;
# change to -p9 for A4. Geometry is page size in pixels at 600dpi:
# 8.5in * 600 = 5100, 11in * 600 = 6600.
# Force exact pixel geometry (-g) instead of relying on -sPAPERSIZE, which
# converts through points and can round to a slightly different pixel width
# for PDFs vs PS files -- causing a row-length mismatch between what gs
# renders and what foo2xqx expects, which shows up as garbled thin-line
# output. -dPDFFitPage scales PDF content to this fixed size; -dAutoRotatePages
# disabled to stop gs from swapping width/height on landscape-detected PDFs.
gs -q -dBATCH -dSAFER -dQUIET -dNOPAUSE \
   -dFIXEDMEDIA -dPDFFitPage -dAutoRotatePages=/None \
   -g5100x6600 -r600x600 -sDEVICE=pbmraw \
   -sOutputFile=- "$INPUT" \
| "$FOO2XQX" -r600x600 -g5100x6600 -p1 \
| "$SENDER"
