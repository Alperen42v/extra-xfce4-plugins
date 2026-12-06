PLUGIN_NAME = nightlight
SRC_DIR = panel-plugin
SRC = $(SRC_DIR)/nightlight.c $(SRC_DIR)/nightlight-prefs.c
BUILD_DIR = build
OBJ = $(SRC:$(SRC_DIR)/%.c=$(BUILD_DIR)/%.o)
TARGET = $(BUILD_DIR)/lib$(PLUGIN_NAME).so

PKGS = gtk+-3.0 libxfce4panel-2.0 libxfce4util-1.0 x11 xrandr

# --- Translations (gettext) ---
# Needs the "gettext" package (msgfmt, xgettext, msgmerge).
# The languages to build/install are listed in panel-plugin/po/LINGUAS.
GETTEXT_PACKAGE = $(PLUGIN_NAME)
PO_DIR   = panel-plugin/po
LINGUAS := $(shell cat $(PO_DIR)/LINGUAS)
MO_FILES = $(foreach l,$(LINGUAS),$(BUILD_DIR)/locale/$(l)/LC_MESSAGES/$(GETTEXT_PACKAGE).mo)

# Compiler warnings are hidden by default (-w). `make W=1` turns them
# back on (-Wall), e.g. when you want to check your own code.
ifeq ($(W),1)
  WARNFLAGS = -Wall
else
  WARNFLAGS = -w
endif

CFLAGS += $(WARNFLAGS) -O2 -fPIC $(shell pkg-config --cflags $(PKGS))
CFLAGS += -DGETTEXT_PACKAGE=\"$(GETTEXT_PACKAGE)\" -DPACKAGE_LOCALE_DIR=\"/usr/share/locale\"
LIBS   += -lm $(shell pkg-config --libs $(PKGS))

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
TOTAL_FILE    = $(BUILD_DIR)/.total

# Install location is chosen automatically based on who runs "make install":
#   - normal user  -> installs only for that user, no root needed
#   - root / sudo  -> installs system-wide, available to every user
UID := $(shell id -u)

ifeq ($(UID),0)
LIB_DIR      = $(DESTDIR)/usr/lib/xfce4/panel/plugins
DESKTOP_DIR  = $(DESTDIR)/usr/share/xfce4/panel/plugins
LOCALE_DIR   = $(DESTDIR)/usr/share/locale
INSTALL_SCOPE = system-wide (all users)
else
LIB_DIR      = $(HOME)/.local/lib/xfce4/panel/plugins
DESKTOP_DIR  = $(HOME)/.local/share/xfce4/panel/plugins
LOCALE_DIR   = $(HOME)/.local/share/locale
INSTALL_SCOPE = current user only
endif

all: $(TARGET) $(MO_FILES)

$(BUILD_DIR):
	@mkdir -p $(BUILD_DIR)

# Each source is compiled on its own, so only changed files are rebuilt.
# -MMD -MP writes .d files so that editing a header rebuilds everything
# that includes it.
$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c | $(BUILD_DIR) progress-init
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
	@$(MAKE) --no-print-directory -n COUNTING=1 $(OBJ) 2>/dev/null | grep -c -e ' -c ' > $(TOTAL_FILE) || true
else
progress-init: ;
endif

-include $(OBJ:.o=.d)

$(TARGET): $(OBJ)
	@echo "Linking $@"
	$(Q)$(CC) $(CFLAGS) -shared -o $@ $(OBJ) $(LIBS)

# .po -> .mo  (--check-accelerators makes sure "_Close"-style mnemonics survive translation)
$(BUILD_DIR)/locale/%/LC_MESSAGES/$(GETTEXT_PACKAGE).mo: $(PO_DIR)/%.po
	@mkdir -p $(dir $@)
	@echo "Translating $<"
	$(Q)msgfmt --check --check-accelerators=_ -o $@ $<

# Regenerate the template from the source code (run after changing any _("...") string)
pot:
	xgettext --from-code=UTF-8 -k_ -kN_ -kC_:1c,2 --add-comments=TRANSLATORS: \
		--package-name=$(PLUGIN_NAME) --msgid-bugs-address="" \
		-o $(PO_DIR)/$(GETTEXT_PACKAGE).pot -f $(PO_DIR)/POTFILES.in

# Merge the new template into every existing .po (new strings show up untranslated)
update-po: pot
	for l in $(LINGUAS); do \
		msgmerge --update --backup=none $(PO_DIR)/$$l.po $(PO_DIR)/$(GETTEXT_PACKAGE).pot; \
	done

# Build first as a normal user ("make"), then either:
#   make install        -> installs for you only
#   sudo make install   -> installs for every user on the system
install: all
ifeq ($(UID),0)
	@echo "############################################################"
	@echo "# WARNING: running as root - installing SYSTEM-WIDE."
	@echo "#   Plugin:  $(LIB_DIR)/lib$(PLUGIN_NAME).so"
	@echo "#   Desktop: $(DESKTOP_DIR)/nightlight.desktop"
	@echo "#   Locale:  $(LOCALE_DIR)/<lang>/LC_MESSAGES/$(GETTEXT_PACKAGE).mo"
	@echo "# This makes the plugin available to every user on this"
	@echo "# machine, and requires root to uninstall/upgrade later."
	@echo "# For a normal single-user install instead, run without"
	@echo "# sudo/root:  make install"
	@echo "############################################################"
endif
	mkdir -p $(LIB_DIR)
	mkdir -p $(DESKTOP_DIR)
	install -m 755 $(TARGET) $(LIB_DIR)/lib$(PLUGIN_NAME).so
	install -m 644 nightlight.desktop $(DESKTOP_DIR)/nightlight.desktop
	for l in $(LINGUAS); do \
		install -d $(LOCALE_DIR)/$$l/LC_MESSAGES; \
		install -m 644 $(BUILD_DIR)/locale/$$l/LC_MESSAGES/$(GETTEXT_PACKAGE).mo \
			$(LOCALE_DIR)/$$l/LC_MESSAGES/$(GETTEXT_PACKAGE).mo; \
	done
	@echo ""
	@echo "Installed: $(INSTALL_SCOPE)"
	@echo "  Library:  $(LIB_DIR)/lib$(PLUGIN_NAME).so"
	@echo "  Desktop:  $(DESKTOP_DIR)/nightlight.desktop"
	@echo "  Locale:   $(LOCALE_DIR)/<lang>/LC_MESSAGES/$(GETTEXT_PACKAGE).mo ($(LINGUAS))"
	@echo "To add it to the panel: right-click the panel -> Panel -> Add New Items -> search 'Night Light'."
	@echo "To refresh the panel cache: xfce4-panel -r"

# Uninstalls from the same scope the current invocation resolves to
# (run plain "make uninstall" to remove the per-user copy, "sudo make uninstall"
# to remove the system-wide copy)
uninstall:
	rm -f $(LIB_DIR)/lib$(PLUGIN_NAME).so
	rm -f $(DESKTOP_DIR)/nightlight.desktop
	for l in $(LINGUAS); do rm -f $(LOCALE_DIR)/$$l/LC_MESSAGES/$(GETTEXT_PACKAGE).mo; done
	@echo "Uninstalled: $(INSTALL_SCOPE)"

clean:
	rm -rf $(BUILD_DIR)

.PHONY: all install uninstall clean pot update-po progress-init