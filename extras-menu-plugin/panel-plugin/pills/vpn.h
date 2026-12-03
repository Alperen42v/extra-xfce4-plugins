#ifndef EXTRAS_MENU_VPN_H
#define EXTRAS_MENU_VPN_H

#include <glib.h>

G_BEGIN_DECLS

/*
 * The VPN pill: a split pill like the Wi-Fi and Bluetooth ones. Its main
 * button switches a VPN on or off, its chevron opens a list (below the
 * pill grid) of the VPN connections NetworkManager has saved -- OpenVPN,
 * WireGuard, and every other kind NetworkManager has a plugin for --
 * where clicking one connects to it or, if it is already connected,
 * disconnects it.
 *
 * Everything about the pill lives in vpn.c: talking to NetworkManager,
 * the pill's look and the list. The only things outside it are the
 * pill's widgets (built in popover.c, like every pill's, and fetched with
 * extras_menu_popover_get_vpn()), one pointer in the plugin struct and
 * the two calls below.
 *
 * What the main button does:
 *   - a VPN is connected or connecting: it disconnects it;
 *   - nothing is: it connects the VPN used most recently, or the only one
 *     there is. With several that have never been used there is nothing
 *     sensible to pick, so it opens the list instead.
 * Only one VPN is kept on at a time: connecting one disconnects the one
 * that was on.
 *
 * The pill itself always says "VPN" (a long name would stretch the whole
 * dropdown). While a VPN is connected a small, slightly see-through line
 * under it says which ("Connected via Proton VPN"); a line that doesn't
 * fit slides back and forth so all of it can be read. The name is also in
 * the pill's tooltip and in the list, where the connected one comes
 * first.
 *
 * A VPN that asks for a password needs something to ask it: a
 * NetworkManager secret agent such as nm-applet. This module doesn't
 * implement one; without one the attempt fails and says so.
 */

typedef struct _ExtrasMenuVpn ExtrasMenuVpn;

/* extras-menu.h includes this header, so the plugin struct can only be
 * named here, not defined. */
struct _ExtrasMenuPlugin;

/* Finds the pill's widgets in the dropdown's content (plugin->popover must
 * hold it), connects to NetworkManager and keeps the pill and its list up
 * to date. Returns NULL if the dropdown has no VPN pill. Free with
 * extras_menu_vpn_free() before the dropdown is destroyed. */
ExtrasMenuVpn *extras_menu_vpn_new(struct _ExtrasMenuPlugin *plugin);

/* Stops everything; NULL is fine. Does not touch a VPN that is connected:
 * it stays connected, as it would if the panel had never been running. */
void extras_menu_vpn_free(ExtrasMenuVpn *vpn);

G_END_DECLS

#endif /* EXTRAS_MENU_VPN_H */
