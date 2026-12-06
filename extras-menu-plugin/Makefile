PLUGIN_NAME = extras-menu

PKG_CONFIG = pkg-config

# --- where `make install` puts the plugin -----------------------------------
#
#   make install            only for your own account: into ~/.local, no
#                           root needed
#   sudo make install       system-wide: into the panel's own plugin
#                           folders, so every user on the machine sees it
#   make install PREFIX=... (or PREFIX=... in the environment) puts it under
#                           that prefix instead, whoever runs it
#
# Not every libxfce4panel-2.0.pc defines a "datadir" variable (only
# "libdir" is guaranteed), so fall back to <prefix>/share when it's
# missing instead of silently producing a rootless "/xfce4/..." path.
XFCE_DATADIR := $(shell $(PKG_CONFIG) --variable=datadir libxfce4panel-2.0)
ifeq ($(XFCE_DATADIR),)
XFCE_DATADIR := $(shell $(PKG_CONFIG) --variable=prefix libxfce4panel-2.0)/share
endif

# 0 means we are root (typically through sudo).
INSTALL_UID := $(shell id -u)

ifneq ($(filter command line environment,$(origin PREFIX)),)
INSTALL_MODE  = prefix
PLUGIN_LIBDIR = $(PREFIX)/lib/xfce4/panel/plugins
DESKTOP_DIR   = $(PREFIX)/share/xfce4/panel/plugins
else ifeq ($(INSTALL_UID),0)
INSTALL_MODE  = system
PLUGIN_LIBDIR = $(shell $(PKG_CONFIG) --variable=libdir libxfce4panel-2.0)/xfce4/panel/plugins
DESKTOP_DIR   = $(XFCE_DATADIR)/xfce4/panel/plugins
else
INSTALL_MODE  = user
PLUGIN_LIBDIR = $(HOME)/.local/lib/xfce4/panel/plugins
DESKTOP_DIR   = $(HOME)/.local/share/xfce4/panel/plugins
endif
PKGS = gtk+-3.0 libxfce4panel-2.0 libxfce4ui-2 libxfce4util-1.0 libxfconf-0 libpulse libpulse-mainloop-glib gio-2.0 x11 xrandr xext

# Compiler warnings are hidden by default (-w). `make W=1` turns them
# back on (-Wall -Wextra), e.g. when you want to check your own code.
ifeq ($(W),1)
  WARNFLAGS = -Wall -Wextra
else
  WARNFLAGS = -w
endif

CFLAGS += $(WARNFLAGS) -O2 $(shell $(PKG_CONFIG) --cflags $(PKGS))
LIBS = $(shell $(PKG_CONFIG) --libs $(PKGS))

# Panel plugins are built as shared modules, loaded via GModule.
CFLAGS += -fPIC
LDFLAGS += -shared

SRC_DIR = panel-plugin
BUILD_DIR = build

# Quiet build: one "[n/total] Compiling file" line per source instead of
# the full compiler command. `make V=1` shows the full commands again.
ifeq ($(V),1)
  Q =
else
  Q = @
endif

# Progress bookkeeping (see progress-init below). One line is appended to
# PROGRESS_FILE per compiled source, so the count also works with make -j.
PROGRESS_FILE = $(BUILD_DIR)/.progress
TOTAL_FILE = $(BUILD_DIR)/.total

# Lets every source, also those in subfolders, include headers by their
# path from panel-plugin/ (e.g. "extras-menu.h", "network/network-ui.h").
CFLAGS += -I$(SRC_DIR)

SOURCES = $(SRC_DIR)/extras-menu.c $(SRC_DIR)/popover.c $(SRC_DIR)/audio.c $(SRC_DIR)/brightness.c $(SRC_DIR)/microphone.c \
          $(SRC_DIR)/quick-actions.c $(SRC_DIR)/battery.c \
          $(SRC_DIR)/dropdown.c $(SRC_DIR)/dropdown-style.c $(SRC_DIR)/system-status.c \
          $(SRC_DIR)/bluetooth/bluetooth.c \
          $(SRC_DIR)/bluetooth/bluetooth-adapter.c \
          $(SRC_DIR)/bluetooth/bluetooth-devices.c \
          $(SRC_DIR)/bluetooth/bluetooth-connect.c \
          $(SRC_DIR)/bluetooth/bluetooth-ui.c \
          $(SRC_DIR)/network/network.c \
          $(SRC_DIR)/network/network-ap.c \
          $(SRC_DIR)/network/network-status.c \
          $(SRC_DIR)/network/network-connect.c \
          $(SRC_DIR)/network/network-forget.c \
          $(SRC_DIR)/network/network-ui.c \
          $(SRC_DIR)/network/network-dialogs.c \
          $(SRC_DIR)/preferences/preferences.c \
          $(SRC_DIR)/preferences/home-page.c \
          $(SRC_DIR)/preferences/quick-actions-config.c \
          $(SRC_DIR)/preferences/quick-actions-page.c \
          $(SRC_DIR)/preferences/pill-layout-config.c \
          $(SRC_DIR)/preferences/pill-layout-page.c \
          $(SRC_DIR)/preferences/slider-layout-config.c \
          $(SRC_DIR)/preferences/slider-layout-page.c \
          $(SRC_DIR)/preferences/night-light-config.c \
          $(SRC_DIR)/preferences/night-light-page.c \
          $(SRC_DIR)/preferences/caffeine-config.c \
          $(SRC_DIR)/preferences/caffeine-page.c

# Every pill module lives in pills/; new ones are picked up automatically.
SOURCES += $(wildcard $(SRC_DIR)/pills/*.c)

# The VPN module is a folder of its own, like network/ and bluetooth/;
# its files are picked up automatically too.
SOURCES += $(wildcard $(SRC_DIR)/vpn/*.c)

OBJECTS = $(SOURCES:$(SRC_DIR)/%.c=$(BUILD_DIR)/%.o)

TARGET = $(BUILD_DIR)/lib$(PLUGIN_NAME).so
DESKTOP_FILE = $(PLUGIN_NAME).desktop

.PHONY: all clean install uninstall progress-init

all: $(TARGET)

$(BUILD_DIR):
	@mkdir -p $(BUILD_DIR)

# $(dir $@) because some sources live in subfolders (preferences/, network/, bluetooth/).
# -MMD -MP writes .d files so that editing a header rebuilds everything
# that includes it (struct layouts are shared between files here).
$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c | $(BUILD_DIR) progress-init
	@mkdir -p $(dir $@)
	@echo x >> $(PROGRESS_FILE)
	@n=$$(wc -l < $(PROGRESS_FILE)); t=$$(cat $(TOTAL_FILE)); \
	  printf '[%s/%s] Compiling %s\n' "$$n" "$$t" "$<"
	$(Q)$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

# Runs once per make invocation, before the first source is compiled:
# resets the counter and works out how many sources actually need
# compiling, by asking a dry-run copy of this makefile (COUNTING=1 keeps
# that copy from doing the same and recursing forever). Sources that are
# up to date are not counted, so the total is what you will see scroll by.
ifndef COUNTING
progress-init: | $(BUILD_DIR)
	@: > $(PROGRESS_FILE)
	@$(MAKE) --no-print-directory -n COUNTING=1 $(OBJECTS) 2>/dev/null | grep -c -e '-MMD' > $(TOTAL_FILE) || true
else
progress-init: ;
endif

-include $(OBJECTS:.o=.d)

$(TARGET): $(OBJECTS)
	@echo "Linking $@"
	$(Q)$(CC) $(OBJECTS) -o $@ $(LDFLAGS) $(LIBS)

install: all
ifeq ($(INSTALL_MODE),system)
	@echo "############################################################"
	@echo "# Running as root: installing SYSTEM-WIDE."
	@echo "#   Plugin:  $(DESTDIR)$(PLUGIN_LIBDIR)"
	@echo "#   Desktop: $(DESTDIR)$(DESKTOP_DIR)"
	@echo "# Every user on this machine can add the plugin to their"
	@echo "# panel; upgrading or removing it later needs root again."
	@echo "# For just your own account, run without sudo:  make install"
	@echo "############################################################"
endif
	install -d $(DESTDIR)$(PLUGIN_LIBDIR)
	install -d $(DESTDIR)$(DESKTOP_DIR)
	install -m 755 $(TARGET) $(DESTDIR)$(PLUGIN_LIBDIR)/lib$(PLUGIN_NAME).so
	install -m 644 $(DESKTOP_FILE) $(DESTDIR)$(DESKTOP_DIR)/$(DESKTOP_FILE)
	@# Run through sudo, make may just have built in build/ as root; hand
	@# the folder back, or a later plain `make` as you would fail on it.
	@if [ -n "$(SUDO_UID)" ] && [ -d "$(BUILD_DIR)" ]; then \
		chown -R "$(SUDO_UID):$(SUDO_GID)" "$(BUILD_DIR)"; \
	fi
	@# A copy installed for one account shadows the system-wide one for it.
	@if [ "$(INSTALL_MODE)" = system ] && [ -n "$(SUDO_USER)" ]; then \
		home=$$(getent passwd "$(SUDO_USER)" | cut -d: -f6); \
		if [ -n "$$home" ] && [ -e "$$home/.local/lib/xfce4/panel/plugins/lib$(PLUGIN_NAME).so" ]; then \
			echo ""; \
			echo "NOTE: $(SUDO_USER) also has a per-user copy in"; \
			echo "  $$home/.local/lib/xfce4/panel/plugins"; \
			echo "which may be used instead of this one. Remove it by running"; \
			echo "  make uninstall"; \
			echo "once as $(SUDO_USER) (without sudo)."; \
		fi; \
	fi
	@echo ""
ifeq ($(INSTALL_MODE),system)
	@echo "Installed. Each user restarts their own panel to pick it up"
	@echo "(run as that user, not as root):"
else
	@echo "Installed. Restart the panel to pick it up:"
endif
	@echo "  xfce4-panel -r"

# Removes the copy that `make install` would have put in the same place:
# plain `make uninstall` the per-user one, `sudo make uninstall` the
# system-wide one.
uninstall:
	rm -f $(DESTDIR)$(PLUGIN_LIBDIR)/lib$(PLUGIN_NAME).so
	rm -f $(DESTDIR)$(DESKTOP_DIR)/$(DESKTOP_FILE)

clean:
	rm -rf $(BUILD_DIR)