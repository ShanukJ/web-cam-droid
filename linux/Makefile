CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra
# System-wide: sudo make install          Per user (no sudo): make install PREFIX=~/.local
PREFIX  ?= /usr/local

BINDIR   = $(DESTDIR)$(PREFIX)/bin
SHAREDIR = $(DESTDIR)$(PREFIX)/share
APP_ID   = com.webcamdroid.WebCamDroid

webcamdroid: webcamdroid.c jpeg.c jpeg.h
	$(CC) $(CFLAGS) -o $@ webcamdroid.c jpeg.c

install: webcamdroid
	install -Dm755 webcamdroid $(BINDIR)/webcamdroid
	install -Dm755 webcamdroid-gui $(BINDIR)/webcamdroid-gui
	install -Dm755 setup.sh $(SHAREDIR)/webcamdroid/setup.sh
	install -Dm644 data/icons/hicolor/scalable/apps/$(APP_ID).svg \
		$(SHAREDIR)/icons/hicolor/scalable/apps/$(APP_ID).svg
	install -Dm644 -t $(SHAREDIR)/icons/hicolor/scalable/status \
		data/icons/hicolor/scalable/status/$(APP_ID)-off-symbolic.svg \
		data/icons/hicolor/scalable/status/$(APP_ID)-live-symbolic.svg
	mkdir -p $(SHAREDIR)/applications
	sed 's|@BINDIR@|$(PREFIX)/bin|' data/$(APP_ID).desktop.in > $(SHAREDIR)/applications/$(APP_ID).desktop
	-gtk-update-icon-cache -q -t $(SHAREDIR)/icons/hicolor 2>/dev/null
	-update-desktop-database -q $(SHAREDIR)/applications 2>/dev/null

uninstall:
	rm -f $(BINDIR)/webcamdroid $(BINDIR)/webcamdroid-gui \
		$(SHAREDIR)/webcamdroid/setup.sh \
		$(SHAREDIR)/icons/hicolor/scalable/apps/$(APP_ID).svg \
		$(SHAREDIR)/icons/hicolor/scalable/status/$(APP_ID)-off-symbolic.svg \
		$(SHAREDIR)/icons/hicolor/scalable/status/$(APP_ID)-live-symbolic.svg \
		$(SHAREDIR)/applications/$(APP_ID).desktop
	-rmdir $(SHAREDIR)/webcamdroid 2>/dev/null
	# Refresh the icon index, or a stale one keeps pointing at the deleted icon.
	-gtk-update-icon-cache -q -t $(SHAREDIR)/icons/hicolor 2>/dev/null
	-update-desktop-database -q $(SHAREDIR)/applications 2>/dev/null

clean:
	rm -f webcamdroid

.PHONY: install uninstall clean
