#ifndef EXTRAS_MENU_NETWORK_H
#define EXTRAS_MENU_NETWORK_H

#include <glib.h>

G_BEGIN_DECLS

/*
 * Thin wrapper around NetworkManager's D-Bus API (org.freedesktop.NetworkManager,
 * system bus). Tracks the first Wi-Fi device found (for scanning and
 * connecting), plus NetworkManager's "primary connection" (for the
 * Wi-Fi/Ethernet pill; no separate Ethernet device is tracked), and
 * exposes:
 *   - which kind of connection (if any) is currently active: Wi-Fi or
 *     Ethernet -- used to decide what the "Wi-Fi"/"Ethernet" pill in
 *     the dropdown should say and do
 *   - for Wi-Fi: the list of currently visible access points (scan
 *     results), connecting to an open or password-protected network,
 *     and disconnecting
 *   - for Ethernet: just the connected interface's IP address, shown
 *     as a simple info readout rather than a list (there's nothing to
 *     "choose" on a wired connection)
 */

typedef struct _ExtrasMenuNetwork ExtrasMenuNetwork;

/* Which kind of connection is currently active, if any. Ethernet takes
 * priority over Wi-Fi when both happen to be active at once (matches
 * typical desktop behavior/expectations: a plugged-in cable is the
 * "real" connection, Wi-Fi is treated as a fallback in the UI even if
 * NM itself is happy to run both). */
typedef enum
{
    EXTRAS_MENU_NETWORK_KIND_NONE,
    EXTRAS_MENU_NETWORK_KIND_WIFI,
    EXTRAS_MENU_NETWORK_KIND_ETHERNET
} ExtrasMenuNetworkKind;

/* The security scheme an access point advertises, derived from
 * NetworkManager's Flags/WpaFlags/RsnFlags bitfields. Mixed modes get
 * their own values rather than being collapsed into the stronger one,
 * since "WPA2/WPA3" tells the user something different from plain
 * "WPA3" (namely that older clients can still connect). */
typedef enum
{
    EXTRAS_MENU_AP_SECURITY_UNKNOWN,
    EXTRAS_MENU_AP_SECURITY_OPEN,
    EXTRAS_MENU_AP_SECURITY_OWE,        /* Enhanced Open -- encrypted, no password */
    EXTRAS_MENU_AP_SECURITY_WEP,
    EXTRAS_MENU_AP_SECURITY_WPA,
    EXTRAS_MENU_AP_SECURITY_WPA2,
    EXTRAS_MENU_AP_SECURITY_WPA_WPA2,   /* transitional, both accepted */
    EXTRAS_MENU_AP_SECURITY_WPA3,
    EXTRAS_MENU_AP_SECURITY_WPA2_WPA3,  /* transitional, both accepted */
    EXTRAS_MENU_AP_SECURITY_ENTERPRISE  /* 802.1X, any generation */
} ExtrasMenuApSecurity;

/* One access point (a visible Wi-Fi network), as reported to the
 * network_list_changed callback below. Strings are owned by the
 * struct and only valid for the duration of that callback -- copy
 * anything you need to keep. */
typedef struct
{
    gchar *ssid;
    gint8 strength; /* 0-100 */
    /* TRUE if a password (or key) is required to connect. Derived from
     * the security scheme: FALSE for Open and Enhanced Open (OWE, which
     * is encrypted but passwordless), TRUE for WEP, WPA and later, and
     * Enterprise. */
    gboolean secured;
    gboolean is_active; /* TRUE if this is the network we're currently connected to */

    ExtrasMenuApSecurity security;
    gchar *bssid;         /* AP hardware address, e.g. "00:11:22:33:44:55" */
    guint32 frequency;    /* MHz, e.g. 2437 */
    guint32 max_bitrate;  /* kb/s as reported by NM, e.g. 270000 */
} ExtrasMenuAccessPoint;

/* Human-readable name for a security scheme ("WPA2", "WPA2/WPA3",
 * "Open", ...), suitable for showing directly in a UI. Returned string
 * is static and must not be freed. */
const gchar *extras_menu_ap_security_to_string(ExtrasMenuApSecurity security);

/* Fired whenever the visible access point list changes (initial scan
 * results, periodic rescans, a network appearing/disappearing, or the
 * active connection changing). aps is an array of count access
 * points, sorted by signal strength (strongest first) with duplicate
 * SSIDs collapsed to their strongest instance -- ready to display
 * directly as a list. wifi_available is FALSE if no Wi-Fi device was
 * found at all (no Wi-Fi hardware, or NetworkManager isn't managing
 * it), in which case aps/count are meaningless. */
typedef void (*ExtrasMenuNetworkListChangedFunc)(gboolean wifi_available,
                                                   const ExtrasMenuAccessPoint *aps,
                                                   guint count,
                                                   gpointer user_data);

/* Fired whenever the active connection kind or its details change:
 * NetworkManager reporting a different active connection (cable
 * plugged/unplugged, Wi-Fi connected/disconnected), or the IP address
 * of an active Ethernet connection changing. ip_address is NULL unless
 * kind is EXTRAS_MENU_NETWORK_KIND_ETHERNET and an address is known
 * yet (DHCP can take a moment after the cable is plugged in). */
typedef void (*ExtrasMenuNetworkStatusChangedFunc)(ExtrasMenuNetworkKind kind,
                                                     const gchar *ip_address,
                                                     gpointer user_data);

/* Fired after a connect attempt (extras_menu_network_connect below)
 * completes, successfully or not, so the UI can stop showing a
 * "connecting..." state and, on failure, tell the user why (e.g. wrong
 * password). error_message is NULL on success. */
typedef void (*ExtrasMenuNetworkConnectResultFunc)(gboolean success,
                                                     const gchar *error_message,
                                                     gpointer user_data);

/* Fired once we know the Wi-Fi radio's enabled state (shortly after
 * extras_menu_network_new() returns), and again whenever it changes --
 * whether we caused it via extras_menu_network_set_wifi_enabled() or
 * something else did (a hardware kill switch, another app, nmcli).
 * This tracks NetworkManager's global WirelessEnabled property, i.e.
 * the radio itself -- separate from whether we're actually connected
 * to a network. */
typedef void (*ExtrasMenuNetworkWifiEnabledChangedFunc)(gboolean enabled, gpointer user_data);

/* Fired when a scan asked for with extras_menu_network_rescan() is
 * running (NetworkManager accepted the request: scanning is TRUE) and
 * when it is over again (scanning is FALSE). The end is NetworkManager
 * reporting a finished scan, or -- in case it never does -- a time limit
 * of a few seconds, so a UI can safely show "Scanning..." for exactly as
 * long as this says so. A request NetworkManager refuses (it rate-limits
 * scans) never reports TRUE. */
typedef void (*ExtrasMenuNetworkScanStateChangedFunc)(gboolean scanning, gpointer user_data);

/* status_changed_callback, wifi_enabled_changed_callback and
 * scan_state_changed_callback may be NULL if the caller doesn't need
 * them (unlikely in practice, but kept optional for symmetry with the
 * other backends' constructors). */
ExtrasMenuNetwork *extras_menu_network_new(ExtrasMenuNetworkListChangedFunc list_changed_callback,
                                            ExtrasMenuNetworkStatusChangedFunc status_changed_callback,
                                            ExtrasMenuNetworkWifiEnabledChangedFunc wifi_enabled_changed_callback,
                                            ExtrasMenuNetworkScanStateChangedFunc scan_state_changed_callback,
                                            gpointer user_data);

/* Turns the Wi-Fi radio itself on/off (NetworkManager's
 * WirelessEnabled property) -- independent of any specific network
 * connection. Fire-and-forget: the resulting state comes back through
 * wifi_enabled_changed_callback. */
void extras_menu_network_set_wifi_enabled(ExtrasMenuNetwork *network, gboolean enabled);

/* Asks NetworkManager to rescan for networks. Fire-and-forget --
 * results (if any new networks are found) arrive through the normal
 * list_changed callback once the scan completes, and
 * scan_state_changed_callback says while the scan is running. Safe to
 * call frequently; NetworkManager rate-limits scans on its own. */
void extras_menu_network_rescan(ExtrasMenuNetwork *network);

/* Connects to the network with the given SSID. If a saved connection
 * profile for this SSID already exists, it's reactivated using its own
 * stored credentials when no password is given. If a password IS given
 * (the caller only has one after the stored credentials have already
 * failed), the profile's password is replaced with it first and the
 * profile is then activated -- everything else in the profile is left
 * as it was. If the new password can't be saved, the attempt fails via
 * result_callback without activating anything. Profiles that need more
 * than a password (enterprise/802.1X) are just activated as they are.
 * With no saved profile, behavior depends on requires_password:
 *   - FALSE (open network): a new profile is created and activated,
 *     password may be NULL.
 *   - TRUE (secured network): if password is NULL or empty, this
 *     fails immediately (via result_callback) with an explanatory
 *     error rather than creating a profile with no password, which
 *     would appear to succeed at the D-Bus level (profile created,
 *     activation "accepted") while never actually completing the
 *     WPA handshake -- silently going nowhere instead of surfacing an
 *     error. If password is non-empty, a new profile is created with
 *     it and activated normally.
 *
 * The kind of profile created follows the security scheme the network
 * advertised in the most recent scan (WPA2-PSK, WPA3-SAE, WEP, or
 * Enhanced Open); requires_password is only consulted for networks
 * that weren't in that scan. Enterprise (802.1X) networks can't be set
 * up from here, so a new profile for one fails with an explanatory
 * error (an already-saved profile still connects normally).
 *
 * If an attempt that created a new profile fails (typically a wrong
 * password), that profile is deleted again before result_callback
 * reports the failure, so a retry starts clean instead of silently
 * reusing the bad profile. Profiles that already existed are never
 * deleted.
 *
 * result_callback (optional) is invoked once the attempt finishes. It
 * is NOT invoked for attempts still in flight when
 * extras_menu_network_free() is called. */
void extras_menu_network_connect(ExtrasMenuNetwork *network,
                                  const gchar *ssid,
                                  const gchar *password,
                                  gboolean requires_password,
                                  ExtrasMenuNetworkConnectResultFunc result_callback,
                                  gpointer result_user_data);

/* Connects to a hidden network: one that doesn't broadcast its name, so
 * it never shows up in the scan list and has to be typed in. Works like
 * extras_menu_network_connect() (reuses a saved profile for the SSID,
 * deletes a profile this attempt created if it fails), except that:
 *   - a new profile is marked hidden, which is what makes NetworkManager
 *     actively probe for the network instead of waiting to see it;
 *   - the security scheme comes from the caller (one of OPEN, WPA2, WPA3
 *     or WEP) because there is no scan entry to read it from. If the
 *     network does turn out to be in the last scan, what the scan says
 *     wins over `security`;
 *   - nothing is prompted for afterwards: password is used as given. It
 *     is ignored for OPEN, and must not be empty for the other schemes
 *     (the attempt fails with an error otherwise).
 * result_callback behaves as for extras_menu_network_connect(). */
void extras_menu_network_connect_hidden(ExtrasMenuNetwork *network,
                                         const gchar *ssid,
                                         ExtrasMenuApSecurity security,
                                         const gchar *password,
                                         ExtrasMenuNetworkConnectResultFunc result_callback,
                                         gpointer result_user_data);

/* Disconnects the Wi-Fi device, if currently connected to anything. */
void extras_menu_network_disconnect(ExtrasMenuNetwork *network);

/* Deletes every saved connection profile matching this SSID, so
 * NetworkManager forgets its stored password and stops auto-connecting
 * to it. Deleting all matches rather than just the first is
 * deliberate: duplicate profiles for one SSID do accumulate in
 * practice (NM appends " 1", " 2", ... when a profile is recreated),
 * and leaving one behind would make "forget" appear not to have
 * worked. result_callback (optional) fires once, after the last
 * deletion finishes. */
void extras_menu_network_forget(ExtrasMenuNetwork *network,
                                 const gchar *ssid,
                                 ExtrasMenuNetworkConnectResultFunc result_callback,
                                 gpointer result_user_data);

void extras_menu_network_free(ExtrasMenuNetwork *network);

G_END_DECLS

#endif /* EXTRAS_MENU_NETWORK_H */