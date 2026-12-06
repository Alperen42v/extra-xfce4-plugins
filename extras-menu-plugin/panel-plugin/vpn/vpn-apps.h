#ifndef EXTRAS_MENU_VPN_APPS_H
#define EXTRAS_MENU_VPN_APPS_H

#include <gio/gio.h>

G_BEGIN_DECLS

/*
 * VPN apps installed on the system, for the "Open <app>" rows that the VPN
 * list shows above its "Add VPN..." row (see vpn-ui.c).
 *
 * A VPN provider's own app is found in one of two ways:
 *   - its graphical app: an installed application (a .desktop file, as in
 *     the application menu -- which also covers Flatpak and Snap) whose
 *     name or file name is the provider's;
 *   - its command-line tool: a program of a known name in $PATH.
 * If both are there the graphical app wins; a provider with neither is not
 * listed. Opening the graphical app starts it the way the application menu
 * does. Opening a command-line tool opens a terminal that runs
 * "<tool> --help" and then stays open as a shell, so the user can go on
 * typing commands.
 *
 * The providers that are looked for are a table at the top of vpn-apps.c;
 * adding one is a single line.
 */

typedef struct _ExtrasMenuVpnApp ExtrasMenuVpnApp;

/* The VPN apps found right now, as a GPtrArray of ExtrasMenuVpnApp* in the
 * order of the table. Never NULL, possibly empty. Free with
 * g_ptr_array_unref(). Cheap enough to call when a list opens (it reads
 * the list of installed applications and looks in $PATH). */
GPtrArray *extras_menu_vpn_apps_detect(void);

/* Reference counting: a list row keeps its app alive after the array it
 * came from has been replaced. */
ExtrasMenuVpnApp *extras_menu_vpn_app_ref(ExtrasMenuVpnApp *app);
void extras_menu_vpn_app_unref(ExtrasMenuVpnApp *app);

/* The provider's name, e.g. "Proton VPN". */
const gchar *extras_menu_vpn_app_get_name(const ExtrasMenuVpnApp *app);

/* TRUE if only the command-line tool was found (no graphical app). */
gboolean extras_menu_vpn_app_is_cli_only(const ExtrasMenuVpnApp *app);

/* The command-line tool's name ("protonvpn"), or NULL if the provider has
 * none or it isn't installed. */
const gchar *extras_menu_vpn_app_get_command(const ExtrasMenuVpnApp *app);

/* The graphical app's icon, or NULL for a command-line-only provider.
 * Owned by the app. */
GIcon *extras_menu_vpn_app_get_icon(const ExtrasMenuVpnApp *app);

/* Opens the app (see above). Returns FALSE and sets `error` if it could
 * not be started, e.g. when no terminal emulator is installed. */
gboolean extras_menu_vpn_app_launch(ExtrasMenuVpnApp *app, GError **error);

G_END_DECLS

#endif /* EXTRAS_MENU_VPN_APPS_H */
