PLUGIN_NAME = extras-menu

# User-local install target -- no root/sudo required.
PREFIX ?= $(HOME)/.local
PLUGIN_LIBDIR = $(PREFIX)/lib/xfce4/panel/plugins
DESKTOP_DIR = $(PREFIX)/share/xfce4/panel/plugins

PKG_CONFIG = pkg-config
PKGS = gtk+-3.0 libxfce4panel-2.0 libxfce4ui-2 libxfce4util-1.0 libxfconf-0 libpulse libpulse-mainloop-glib gio-2.0 x11 xrandr xext

CFLAGS += -Wall -Wextra -O2 $(shell $(PKG_CONFIG) --cflags $(PKGS))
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
	install -d $(PLUGIN_LIBDIR)
	install -d $(DESKTOP_DIR)
	install -m 755 $(TARGET) $(PLUGIN_LIBDIR)/lib$(PLUGIN_NAME).so
	install -m 644 $(DESKTOP_FILE) $(DESKTOP_DIR)/$(DESKTOP_FILE)
	@echo ""
	@echo "Installed. Restart the panel to pick it up:"
	@echo "  xfce4-panel -r"

uninstall:
	rm -f $(PLUGIN_LIBDIR)/lib$(PLUGIN_NAME).so
	rm -f $(DESKTOP_DIR)/$(DESKTOP_FILE)

clean:
	rm -rf $(BUILD_DIR)