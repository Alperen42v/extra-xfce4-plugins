#ifndef EXTRAS_MENU_VPN_PRIVATE_H
#define EXTRAS_MENU_VPN_PRIVATE_H

/*
 * Internals shared by the VPN module's source files. Nothing outside the
 * vpn/ folder includes this; the public API is vpn.h.
 *
 *   vpn.c            glue: bus connection, signals, widget handlers,
 *                    new/free
 *   vpn-profiles.c   the saved connections (reading them, settings
 *                    parsing) and the default VPN
 *   vpn-active.c     the running connections
 *   vpn-connect.c    connecting, disconnecting, failure messages
 *   vpn-ui.c         the pill and the list, and their rows
 *   vpn-subtitle.c   the line under "VPN" and its marquee
 *   vpn-menu.c       the right-click menu, and the settings editor
 *   vpn-details.c    the details dialog
 *   vpn-apps.c       the VPN providers' own apps (own header, vpn-apps.h)
 *
 * Functions shared between those files are not static and carry a vpn_
 * prefix, since they end up in the plugin's symbol table.
 */

#include "vpn/vpn.h"

#include "extras-menu.h"
#include "dropdown.h"
#include "popover.h"
#include "system-status.h"
#include "vpn/vpn-apps.h"

#include <gio/gio.h>
#include <string.h>

#define VPN_NM_BUS            "org.freedesktop.NetworkManager"
#define VPN_NM_PATH           "/org/freedesktop/NetworkManager"
#define VPN_NM_IFACE          "org.freedesktop.NetworkManager"
#define VPN_NM_ACTIVE_IFACE   "org.freedesktop.NetworkManager.Connection.Active"
#define VPN_NM_SETTINGS_PATH  "/org/freedesktop/NetworkManager/Settings"
#define VPN_NM_SETTINGS_IFACE "org.freedesktop.NetworkManager.Settings"
#define VPN_NM_CONN_IFACE     "org.freedesktop.NetworkManager.Settings.Connection"

/* NMActiveConnectionState */
#define ACTIVE_STATE_ACTIVATING   1
#define ACTIVE_STATE_ACTIVATED    2
#define ACTIVE_STATE_DEACTIVATING 3
#define ACTIVE_STATE_DEACTIVATED  4

/* NetworkManager announces changes in bursts; reading everything again once
 * per burst is enough. The saved connections change rarely and cost more
 * to read, so they wait a little longer. */
#define PROFILE_REFRESH_DELAY_MS 300
#define ACTIVE_REFRESH_DELAY_MS  100

#define ROW_PATH_KEY "extras-menu-vpn-path"

/* Carried by the list's "Add VPN..." row (which has no connection path). */
#define ROW_ADD_KEY  "extras-menu-vpn-add-row"

/* Carried by the rows that open a VPN provider's own app ("Open Proton
 * VPN"); the value is the ExtrasMenuVpnApp, which the row keeps a
 * reference to. */
#define ROW_APP_KEY  "extras-menu-vpn-app"

/* A VPN connection NetworkManager has saved. */
typedef struct
{
    gchar *path;        /* the connection's D-Bus object */
    gchar *id;          /* the name the user gave it */
    gchar *uuid;        /* stable identity; may be NULL if NetworkManager gave none */
    gchar *type;        /* "vpn" (a NetworkManager VPN plugin) or "wireguard" */
    gchar *service;     /* for "vpn": the plugin's service name, e.g. "openvpn"; may be NULL */
    gchar *server;      /* where it connects to (host[:port], or WireGuard endpoints); may be NULL */
    guint64 timestamp;  /* when it was last connected successfully (seconds since 1970; 0 = never) */
} VpnProfile;

/* A VPN connection NetworkManager is bringing up, has up or is taking down. */
typedef struct
{
    gchar *path;          /* the active connection's D-Bus object */
    gchar *profile_path;  /* the saved connection it comes from */
    gint state;           /* ACTIVE_STATE_* */
} VpnActive;

/* What the D-Bus signal subscriptions get as user data instead of the
 * module itself. A signal can already be on its way to the callback when
 * the subscription is cancelled, and by then the module may be gone;
 * free() sets `vpn` to NULL, so such a late call finds nothing to touch. */
typedef struct
{
    ExtrasMenuVpn *vpn;
    gint ref_count;
} VpnToken;

typedef enum
{
    MARQUEE_WAIT_START,   /* at the beginning, waiting */
    MARQUEE_FORWARD,      /* sliding to show the end */
    MARQUEE_WAIT_END,     /* at the end, waiting */
    MARQUEE_BACKWARD      /* sliding back to the beginning */
} MarqueePhase;

enum
{
    SUB_NM_PROPERTIES,
    SUB_ACTIVE_STATE,
    SUB_NEW_CONNECTION,
    SUB_REMOVED_CONNECTION,
    SUB_CONNECTION_UPDATED,
    SUB_NAME_OWNER,
    SUB_COUNT
};

struct _ExtrasMenuVpn
{
    ExtrasMenuPlugin *plugin;

    /* the pill's widgets (borrowed: they belong to the dropdown) */
    GtkWidget *pill;
    GtkWidget *toggle;
    GtkWidget *label;
    GtkWidget *expand_button;
    GtkWidget *chevron;
    GtkWidget *icon_stack;
    GtkWidget *spinner;
    GtkWidget *revealer;
    GtkWidget *list_box;

    /* The line of text under the pill's label (built here, see
     * vpn_build_subtitle()): a scrolled window with no scroll bars that clips
     * the label, so a long text never makes the pill ask for more width,
     * and that the marquee scrolls. NULL if it couldn't be built. */
    GtkWidget *subtitle_scroller;
    GtkWidget *subtitle_label;
    guint marquee_tick_id;          /* 0 = not running */
    MarqueePhase marquee_phase;
    gint64 marquee_phase_start;     /* frame time the phase began; 0 = at the next frame */

    /* Widgets of the dropdown this connected handlers to; kept here so
     * that free() doesn't depend on what the plugin struct holds by then. */
    GtkWidget *popover;
    GtkWidget *network_revealer;
    GtkWidget *bluetooth_revealer;

    GDBusConnection *bus;   /* NULL until connected */
    GCancellable *cancellable;
    VpnToken *token;
    guint subscriptions[SUB_COUNT];

    /* Saved connections: path -> VpnProfile, for the VPN ones only.
     * not_vpn remembers the paths of all the others (Wi-Fi networks, ...),
     * so that they are not asked about again on every refresh. */
    GHashTable *profiles;
    GHashTable *not_vpn;
    gboolean nm_available;

    /* Running connections: active connection path -> VpnActive. */
    GHashTable *active;

    /* Each read of the saved/running connections takes a number; a read
     * that is no longer the newest when it finishes is dropped, so that a
     * slow old answer can't overwrite a newer one. */
    guint profile_generation;
    guint active_generation;
    guint profile_refresh_source;
    guint active_refresh_source;

    guint calls_in_flight;      /* connect/disconnect requests not answered yet */
    guint activations_in_flight;/* ... of which are requests to connect */
    gchar *requested_path;      /* the VPN the last connect request is for */
    gboolean list_open;
    gboolean updating_from_backend; /* TRUE while the toggle is set from the state */
    gchar *list_signature;      /* what the list currently shows, to skip identical rebuilds */
    gchar *default_uuid;        /* the VPN the user marked as default; NULL = none */
    GPtrArray *apps;            /* ExtrasMenuVpnApp*: VPN providers' apps found on the system */
    gint64 apps_checked_at;     /* when `apps` was read (g_get_monotonic_time()) */
};

static inline gboolean
was_cancelled(const GError *error)
{
    return error != NULL && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
}

/* --- shared between the source files ---------------------------------------- */

/* --- defined in vpn-profiles.c: the saved connections and the default VPN --- */

gboolean
vpn_is_vpn_type(const gchar *type);

void
vpn_profile_free(gpointer data);

gchar *
vpn_profile_kind(const VpnProfile *profile);

gchar *
vpn_default_load(void);

gboolean
vpn_profile_is_default(const ExtrasMenuVpn *vpn, const VpnProfile *profile);

void
vpn_fetch_profiles(ExtrasMenuVpn *vpn);

void
vpn_schedule_profile_refresh(ExtrasMenuVpn *vpn);

const VpnProfile *
vpn_pick_default_profile(ExtrasMenuVpn *vpn);

void
vpn_set_default_profile(ExtrasMenuVpn *vpn, const VpnProfile *profile);

/* --- defined in vpn-active.c: the running connections --- */

void
vpn_active_free(gpointer data);

const gchar *
vpn_state_text(gint state);

VpnActive *
vpn_find_active_for_profile(ExtrasMenuVpn *vpn, const gchar *profile_path);

void
vpn_fetch_active(ExtrasMenuVpn *vpn);

void
vpn_schedule_active_refresh(ExtrasMenuVpn *vpn);

/* --- defined in vpn-connect.c: connecting and disconnecting --- */

void
vpn_deactivate_active(ExtrasMenuVpn *vpn, VpnActive *active);

void
vpn_deactivate_all(ExtrasMenuVpn *vpn);

void
vpn_activate_profile(ExtrasMenuVpn *vpn, const gchar *profile_path);

void
vpn_handle_active_state_changed(ExtrasMenuVpn *vpn, const gchar *path, guint32 state, guint32 reason);

/* --- defined in vpn-subtitle.c: the line under "VPN" --- */

void
vpn_set_subtitle(ExtrasMenuVpn *vpn, const gchar *text);

void
vpn_build_subtitle(ExtrasMenuVpn *vpn);

/* --- defined in vpn-ui.c: the pill and the list --- */

void
vpn_set_toggle_active(ExtrasMenuVpn *vpn, gboolean active);

void
vpn_update_ui(ExtrasMenuVpn *vpn);

void
vpn_set_list_open(ExtrasMenuVpn *vpn, gboolean open);

/* --- defined in vpn-details.c: the details dialog --- */

void
vpn_show_details(ExtrasMenuVpn *vpn, const gchar *path);

/* --- defined in vpn-menu.c: the right-click menu and the settings editor --- */

void
vpn_open_connection_editor(ExtrasMenuVpn *vpn, const gchar *arg1, const gchar *arg2);

gboolean
vpn_on_list_button_press(GtkWidget *list_box, GdkEventButton *event, ExtrasMenuVpn *vpn);

/* --- defined in vpn.c: the glue --- */

void
vpn_token_unref(gpointer data);

#endif /* EXTRAS_MENU_VPN_PRIVATE_H */
