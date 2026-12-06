PLUGIN_NAME = kdeconnect

# gettext domain: the .mo files are named after it
GETTEXT_PACKAGE = xfce4-kdeconnect-plugin

PKG_CONFIG = pkg-config
PKGS       = libxfce4panel-2.0 libxfce4util-1.0 libxfconf-0 gtk+-3.0 gio-2.0

# Not every libxfce4panel-2.0.pc defines a "datadir" variable (only
# "libdir" is guaranteed), so fall back to <prefix>/share when it's
# missing instead of silently producing a rootless "/xfce4/..." path.
XFCE_DATADIR := $(shell $(PKG_CONFIG) --variable=datadir libxfce4panel-2.0)
ifeq ($(XFCE_DATADIR),)
XFCE_DATADIR := $(shell $(PKG_CONFIG) --variable=prefix libxfce4panel-2.0)/share
endif

# Compiler warnings are hidden by default (-w). `make W=1` turns them
# back on (-Wall -Wextra), e.g. when you want to check your own code.
ifeq ($(W),1)
  WARNFLAGS = -Wall -Wextra -Wno-unused-parameter
else
  WARNFLAGS = -w
endif

CFLAGS += $(WARNFLAGS) -O2 $(shell $(PKG_CONFIG) --cflags $(PKGS))
LIBS   += $(shell $(PKG_CONFIG) --libs $(PKGS))

# Source layout: code lives in panel-plugin/, build artifacts go in build/
SRCDIR   = panel-plugin
BUILDDIR = build

# Quiet build: one "[n/total] Compiling file" line per source instead of
# the full compiler command. `make V=1` shows the full commands again.
ifeq ($(V),1)
  Q =
else
  Q = @
endif

# Progress bookkeeping (see progress-init below). One line is appended to
# PROGRESS_FILE per compiled source, so the count also works with make -j.
PROGRESS_FILE = $(BUILDDIR)/.progress
TOTAL_FILE    = $(BUILDDIR)/.total

# UID 0 means we're running as root (typically via sudo): install
# system-wide instead of into $(HOME). See the warning in the install
# target below.
UID := $(shell id -u)

ifeq ($(UID),0)
PLUGIN_LIBDIR = $(shell $(PKG_CONFIG) --variable=libdir libxfce4panel-2.0)/xfce4/panel/plugins
DESKTOP_DIR   = $(XFCE_DATADIR)/xfce4/panel/plugins
LOCALEDIR    ?= $(XFCE_DATADIR)/locale
else
# Per-user install paths (no sudo needed). Xfce 4.20+ uses
# "panel/plugins", not the older "panel-plugins".
PLUGIN_LIBDIR = $(HOME)/.local/lib/xfce4/panel/plugins
DESKTOP_DIR   = $(HOME)/.local/share/xfce4/panel/plugins
LOCALEDIR    ?= $(HOME)/.local/share/locale
endif

# The locale directory is compiled into the plugin (bindtextdomain).
CPPFLAGS += -DGETTEXT_PACKAGE=\"$(GETTEXT_PACKAGE)\" -DLOCALEDIR=\"$(LOCALEDIR)\"

DESKTOP_FILE = $(PLUGIN_NAME)-plugin.desktop

SRC    = $(SRCDIR)/plugin.c $(SRCDIR)/kdc-client.c $(SRCDIR)/share-window.c \
         $(SRCDIR)/preferences.c
OBJ    = $(patsubst $(SRCDIR)/%.c,$(BUILDDIR)/%.o,$(SRC))
TARGET = $(BUILDDIR)/lib$(PLUGIN_NAME).so

HEADERS = $(SRCDIR)/kdc-client.h $(SRCDIR)/share-window.h $(SRCDIR)/preferences.h

# Translations: every panel-plugin/po/<lang>.po is picked up automatically.
PODIR   = $(SRCDIR)/po
POTFILE = $(PODIR)/$(GETTEXT_PACKAGE).pot
POFILES = $(wildcard $(PODIR)/*.po)
LANGS   = $(patsubst $(PODIR)/%.po,%,$(POFILES))
MOFILES = $(patsubst $(PODIR)/%.po,$(BUILDDIR)/locale/%/LC_MESSAGES/$(GETTEXT_PACKAGE).mo,$(POFILES))

# Without this, a missing file only shows up as the cryptic
#   "No rule to make target 'build/plugin.o'".
MISSING := $(filter-out $(wildcard $(SRC) $(HEADERS)),$(SRC) $(HEADERS))
ifneq ($(MISSING),)
ifneq ($(filter-out clean uninstall,$(or $(MAKECMDGOALS),all)),)
$(error Missing source file(s): $(MISSING) -- every source file must be inside $(SRCDIR)/, next to the folder that contains this Makefile)
endif
endif

all: $(TARGET) $(MOFILES)

$(TARGET): $(OBJ)
	@echo "Linking $@"
	$(Q)$(CC) -shared -o $@ $(OBJ) $(LIBS)

$(BUILDDIR)/%.o: $(SRCDIR)/%.c $(HEADERS) $(BUILDDIR)/.localedir | $(BUILDDIR) check-deps progress-init
	@echo x >> $(PROGRESS_FILE)
	@n=$$(wc -l < $(PROGRESS_FILE)); t=$$(cat $(TOTAL_FILE)); \
	  printf '[%s/%s] Compiling %s\n' "$$n" "$$t" "$<"
	$(Q)$(CC) $(CPPFLAGS) $(CFLAGS) -fPIC -c $< -o $@

$(BUILDDIR):
	@mkdir -p $(BUILDDIR)

# Rewritten only when the locale directory changes (e.g. built as a user,
# installed with sudo), which then recompiles the objects with the right path.
# (The counting dry-run below must not see this as always out of date, or it
# would count every source, so there it is a plain, recipe-less target.)
ifndef COUNTING
$(BUILDDIR)/.localedir: FORCE | $(BUILDDIR)
	@echo '$(GETTEXT_PACKAGE) $(LOCALEDIR)' | cmp -s - $@ || echo '$(GETTEXT_PACKAGE) $(LOCALEDIR)' > $@
else
$(BUILDDIR)/.localedir: ;
endif

# Runs once per make invocation, before the first source is compiled:
# resets the counter and works out how many sources actually need
# compiling, by asking a dry-run copy of this makefile (COUNTING=1 keeps
# that copy from doing the same and recursing forever). Sources that are
# up to date are not counted, so the total is what you will see scroll by.
ifndef COUNTING
progress-init: $(BUILDDIR)/.localedir | $(BUILDDIR)
	@: > $(PROGRESS_FILE)
	@$(MAKE) --no-print-directory -n COUNTING=1 $(OBJ) 2>/dev/null | grep -c -e ' -c ' > $(TOTAL_FILE) || true
else
progress-init: ;
endif

$(BUILDDIR)/locale/%/LC_MESSAGES/$(GETTEXT_PACKAGE).mo: $(PODIR)/%.po
	@command -v msgfmt >/dev/null 2>&1 || { \
		echo "ERROR: msgfmt not found. On Arch: sudo pacman -S --needed gettext"; exit 1; }
	@mkdir -p $(dir $@)
	@echo "Translating $<"
	$(Q)msgfmt --check --statistics -o $@ $<

# Maintainers: extract the strings from the sources into the template ...
pot:
	xgettext --from-code=UTF-8 --language=C --keyword=_ --keyword=N_ \
		--add-comments=TRANSLATORS --package-name=$(GETTEXT_PACKAGE) \
		--msgid-bugs-address=https://github.com/Alperen42v/extra-xfce4-plugins/issues \
		-o $(POTFILE) $(SRC)

# ... and merge the new template into every language file.
update-po: pot
	@for po in $(POFILES); do \
		echo "msgmerge $$po"; \
		msgmerge --update --backup=none --quiet $$po $(POTFILE) || exit 1; \
	done

# Friendly error instead of a wall of "gtk/gtk.h: No such file" messages.
check-deps:
	@$(PKG_CONFIG) --exists $(PKGS) || { \
		echo "ERROR: missing development files for: $(PKGS)"; \
		echo "On Arch: sudo pacman -S --needed base-devel gettext pkgconf gtk3 xfce4-panel libxfce4util xfconf"; \
		exit 1; }

install: all
ifeq ($(UID),0)
	@echo "############################################################"
	@echo "# WARNING: running as root - installing SYSTEM-WIDE."
	@echo "#   Plugin:  $(DESTDIR)$(PLUGIN_LIBDIR)"
	@echo "#   Desktop: $(DESTDIR)$(DESKTOP_DIR)"
	@echo "#   Locale:  $(DESTDIR)$(LOCALEDIR)"
	@echo "# This makes the plugin available to every user on this"
	@echo "# machine, and requires root to uninstall/upgrade later."
	@echo "# For a normal single-user install instead, run without"
	@echo "# sudo/root:  make install"
	@echo "############################################################"
endif
	install -d $(DESTDIR)$(PLUGIN_LIBDIR)
	install -m 755 $(TARGET) $(DESTDIR)$(PLUGIN_LIBDIR)/
	install -d $(DESTDIR)$(DESKTOP_DIR)
	sed 's|^X-XFCE-Module-Path=.*|X-XFCE-Module-Path=$(PLUGIN_LIBDIR)|' $(DESKTOP_FILE) \
		> $(DESTDIR)$(DESKTOP_DIR)/$(DESKTOP_FILE)
	chmod 644 $(DESTDIR)$(DESKTOP_DIR)/$(DESKTOP_FILE)
	@for l in $(LANGS); do \
		install -d $(DESTDIR)$(LOCALEDIR)/$$l/LC_MESSAGES; \
		install -m 644 $(BUILDDIR)/locale/$$l/LC_MESSAGES/$(GETTEXT_PACKAGE).mo \
			$(DESTDIR)$(LOCALEDIR)/$$l/LC_MESSAGES/; \
	done
	@echo "Installed. Restart the panel with:  xfce4-panel -r"

uninstall:
	rm -f $(DESTDIR)$(PLUGIN_LIBDIR)/lib$(PLUGIN_NAME).so
	rm -f $(DESTDIR)$(DESKTOP_DIR)/$(DESKTOP_FILE)
	@for l in $(LANGS); do \
		rm -f $(DESTDIR)$(LOCALEDIR)/$$l/LC_MESSAGES/$(GETTEXT_PACKAGE).mo; \
	done
	@echo "Removed. Restart the panel with:  xfce4-panel -r"

clean:
	rm -rf $(BUILDDIR)

.PHONY: all check-deps install uninstall clean pot update-po progress-init FORCE

FORCE: