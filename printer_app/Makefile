# Makefile for the M1120 CUPS Printer Application.
#
# Prerequisites (macOS via Homebrew):
#   brew install pappl libusb ghostscript
#
# Usage:
#   make                 # build foo2xqx and m1120-printer-app
#   sudo make install    # install both to /usr/local
#   make run             # run the server in the foreground (for testing)

PREFIX ?= /usr/local
LIBEXEC_DIR = $(PREFIX)/libexec/m1120-printer-app
BIN_DIR = $(PREFIX)/bin

CC ?= cc
PAPPL_CFLAGS = $(shell pkg-config --cflags pappl)
PAPPL_LIBS = $(shell pkg-config --libs pappl)

# FOO2XQX_PATH is baked into the binary so it knows where to find the
# encoder at runtime, regardless of $PATH (launchd services get a very
# minimal environment).
CFLAGS = -O2 -Wall -DFOO2XQX_PATH=\"$(LIBEXEC_DIR)/foo2xqx\" $(PAPPL_CFLAGS)

all: m1120-printer-app foo2xqx-build

m1120-printer-app: m1120-printer-app.c
	$(CC) $(CFLAGS) -o $@ $< $(PAPPL_LIBS)

foo2xqx-build:
	$(MAKE) -C ../foo2zjs_src

install: all
	install -d $(BIN_DIR)
	install -d $(LIBEXEC_DIR)
	install -m 755 m1120-printer-app $(BIN_DIR)/
	install -m 755 ../foo2zjs_src/foo2xqx $(LIBEXEC_DIR)/
	@echo ""
	@echo "Installed. Next steps:"
	@echo "  1. Copy org.m1120printerapp.server.plist to ~/Library/LaunchAgents/"
	@echo "  2. launchctl load ~/Library/LaunchAgents/org.m1120printerapp.server.plist"
	@echo "  3. Open http://localhost:8000 to confirm the server is running,"
	@echo "     then add the printer from System Settings > Printers & Scanners."
	@echo "  See README.md for full details."

run: all
	./m1120-printer-app server

clean:
	rm -f m1120-printer-app
	$(MAKE) -C ../foo2zjs_src clean

.PHONY: all install run clean foo2xqx-build
