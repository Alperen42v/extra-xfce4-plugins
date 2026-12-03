/*
 * The VPN pill (see vpn.h): reads the VPN connections NetworkManager has
 * saved and which of them are on, shows them in the pill and in the list
 * under the pill grid, and connects/disconnects them on request.
 *
 * Layout of this file:
 *   - data: what is known about a saved VPN and about a running one
 *   - the pill and the list
 *   - NetworkManager: reading the saved VPNs, reading the running ones,
 *     connecting, disconnecting, and the signals that say any of it changed
 *   - widget handlers and new()/free()
 */

#include "vpn.h"

#include "extras-menu.h"
#include "dropdown.h"
#include "popover.h"
#include "network/network-ui.h"
#include "bluetooth/bluetooth-ui.h"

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

/* The line under the pill's "VPN" ("Connected via ...") runs sideways when
 * it is longer than the room it has: it waits at the start, slides until
 * the end shows, waits again, slides back, and so on. */
#define MARQUEE_SPEED 40.0   /* pixels per second */
#define MARQUEE_PAUSE 1.8    /* seconds it waits at each end */

/* The line is a little see-through, so it reads as secondary to "VPN". */
#define SUBTITLE_OPACITY 0.8

/* --- data ----------------------------------------------------------------- */

/* A VPN connection NetworkManager has saved. */
typedef struct
{
    gchar *path;        /* the connection's D-Bus object */
    gchar *id;          /* the name the user gave it */
    gchar *type;        /* "vpn" (a NetworkManager VPN plugin) or "wireguard" */
    gchar *service;     /* for "vpn": the plugin's service name, e.g. "openvpn"; may be NULL */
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
     * build_subtitle()): a scrolled window with no scroll bars that clips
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
};

/* --- small helpers -------------------------------------------------------- */

static gboolean
was_cancelled(const GError *error)
{
    return error != NULL && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
}

static gboolean
is_vpn_type(const gchar *type)
{
    return g_strcmp0(type, "vpn") == 0 || g_strcmp0(type, "wireguard") == 0;
}

static void
profile_free(gpointer data)
{
    VpnProfile *profile = data;

    g_free(profile->path);
    g_free(profile->id);
    g_free(profile->type);
    g_free(profile->service);
    g_free(profile);
}

static void
active_free(gpointer data)
{
    VpnActive *active = data;

    g_free(active->path);
    g_free(active->profile_path);
    g_free(active);
}

static void
token_unref(gpointer data)
{
    VpnToken *token = data;

    if (g_atomic_int_dec_and_test(&token->ref_count))
        g_free(token);
}

/* A readable name for the kind of VPN, for the row's tooltip. */
static gchar *
profile_kind(const VpnProfile *profile)
{
    if (g_strcmp0(profile->type, "wireguard") == 0)
        return g_strdup("WireGuard");

    if (profile->service == NULL)
        return g_strdup("VPN");

    static const struct
    {
        const gchar *service;
        const gchar *name;
    } known[] = {
        { "openvpn",     "OpenVPN" },
        { "openconnect", "OpenConnect" },
        { "vpnc",        "Cisco (vpnc)" },
        { "pptp",        "PPTP" },
        { "l2tp",        "L2TP" },
        { "strongswan",  "strongSwan" },
        { "fortisslvpn", "Fortinet SSL VPN" },
        { "sstp",        "SSTP" },
        { "iodine",      "Iodine" },
    };

    for (guint i = 0; i < G_N_ELEMENTS(known); i++)
    {
        if (g_ascii_strcasecmp(profile->service, known[i].service) == 0)
            return g_strdup(known[i].name);
    }

    return g_strdup(profile->service);
}

static const gchar *
state_text(gint state)
{
    switch (state)
    {
    case ACTIVE_STATE_ACTIVATING:
        return "Connecting\xE2\x80\xA6"; /* "Connecting…" */
    case ACTIVE_STATE_ACTIVATED:
        return "Connected";
    case ACTIVE_STATE_DEACTIVATING:
        return "Disconnecting\xE2\x80\xA6"; /* "Disconnecting…" */
    default:
        return NULL;
    }
}

static VpnActive *
find_active_for_profile(ExtrasMenuVpn *vpn, const gchar *profile_path)
{
    GHashTableIter iter;
    gpointer value;

    g_hash_table_iter_init(&iter, vpn->active);
    while (g_hash_table_iter_next(&iter, NULL, &value))
    {
        VpnActive *active = value;

        if (g_strcmp0(active->profile_path, profile_path) == 0)
            return active;
    }

    return NULL;
}

/* --- the pill and the list ------------------------------------------------ */

static void
set_toggle_active(ExtrasMenuVpn *vpn, gboolean active)
{
    if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(vpn->toggle)) == active)
        return;

    vpn->updating_from_backend = TRUE;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(vpn->toggle), active);
    vpn->updating_from_backend = FALSE;
}

/* --- the line under "VPN" ------------------------------------------------- */

/* Moves the line along. Runs once per frame while the line is shown and
 * longer than the room it has; stops itself otherwise (marquee_sync()
 * starts it again when that changes). */
static gboolean
on_marquee_tick(GtkWidget *widget, GdkFrameClock *clock, gpointer user_data)
{
    (void) widget;

    ExtrasMenuVpn *vpn = user_data;
    GtkAdjustment *adjustment =
        gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(vpn->subtitle_scroller));
    gdouble overflow = gtk_adjustment_get_upper(adjustment) - gtk_adjustment_get_page_size(adjustment);

    if (overflow < 1.0)
    {
        gtk_adjustment_set_value(adjustment, 0.0);
        vpn->marquee_tick_id = 0;
        return G_SOURCE_REMOVE;
    }

    gint64 now = gdk_frame_clock_get_frame_time(clock);
    if (vpn->marquee_phase_start == 0)
        vpn->marquee_phase_start = now;
    gdouble elapsed = (now - vpn->marquee_phase_start) / 1000000.0;

    switch (vpn->marquee_phase)
    {
    case MARQUEE_WAIT_START:
        gtk_adjustment_set_value(adjustment, 0.0);
        if (elapsed >= MARQUEE_PAUSE)
        {
            vpn->marquee_phase = MARQUEE_FORWARD;
            vpn->marquee_phase_start = now;
        }
        break;

    case MARQUEE_FORWARD:
    {
        gdouble position = elapsed * MARQUEE_SPEED;

        if (position >= overflow)
        {
            position = overflow;
            vpn->marquee_phase = MARQUEE_WAIT_END;
            vpn->marquee_phase_start = now;
        }
        gtk_adjustment_set_value(adjustment, position);
        break;
    }

    case MARQUEE_WAIT_END:
        gtk_adjustment_set_value(adjustment, overflow);
        if (elapsed >= MARQUEE_PAUSE)
        {
            vpn->marquee_phase = MARQUEE_BACKWARD;
            vpn->marquee_phase_start = now;
        }
        break;

    case MARQUEE_BACKWARD:
    {
        gdouble position = overflow - elapsed * MARQUEE_SPEED;

        if (position <= 0.0)
        {
            position = 0.0;
            vpn->marquee_phase = MARQUEE_WAIT_START;
            vpn->marquee_phase_start = now;
        }
        gtk_adjustment_set_value(adjustment, position);
        break;
    }
    }

    return G_SOURCE_CONTINUE;
}

/* Back to the beginning, waiting. */
static void
marquee_reset(ExtrasMenuVpn *vpn)
{
    vpn->marquee_phase = MARQUEE_WAIT_START;
    vpn->marquee_phase_start = 0;

    if (vpn->subtitle_scroller != NULL)
    {
        gtk_adjustment_set_value(
            gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(vpn->subtitle_scroller)), 0.0);
    }
}

/* Starts the marquee if the line is shown and doesn't fit; the tick stops
 * itself when it does fit. Called whenever the room or the text changes
 * (the adjustment's "changed" signal) and when the line appears. */
static void
marquee_sync(ExtrasMenuVpn *vpn)
{
    if (vpn->subtitle_scroller == NULL || vpn->marquee_tick_id != 0 ||
        !gtk_widget_get_mapped(vpn->subtitle_scroller))
        return;

    GtkAdjustment *adjustment =
        gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(vpn->subtitle_scroller));

    if (gtk_adjustment_get_upper(adjustment) - gtk_adjustment_get_page_size(adjustment) < 1.0)
        return;

    vpn->marquee_tick_id =
        gtk_widget_add_tick_callback(vpn->subtitle_scroller, on_marquee_tick, vpn, NULL);
}

static void
on_subtitle_adjustment_changed(GtkAdjustment *adjustment, ExtrasMenuVpn *vpn)
{
    (void) adjustment;
    marquee_sync(vpn);
}

/* Every time the dropdown opens it starts from the beginning again. */
static void
on_subtitle_mapped(GtkWidget *widget, ExtrasMenuVpn *vpn)
{
    (void) widget;

    marquee_reset(vpn);
    marquee_sync(vpn);
}

/* Shows `text` under "VPN", or hides the line if it is NULL. */
static void
set_subtitle(ExtrasMenuVpn *vpn, const gchar *text)
{
    if (vpn->subtitle_scroller == NULL)
        return;

    if (text == NULL)
    {
        /* Hidden, and back at the start for the next time. */
        marquee_reset(vpn);
        gtk_widget_hide(vpn->subtitle_scroller);
        return;
    }

    if (g_strcmp0(gtk_label_get_text(GTK_LABEL(vpn->subtitle_label)), text) != 0)
    {
        gtk_label_set_text(GTK_LABEL(vpn->subtitle_label), text);
        marquee_reset(vpn);
    }

    gtk_widget_show(vpn->subtitle_scroller);
}

/* Puts the line under the pill's label: the label is moved into a
 * vertical box with the line below it. Done here rather than in
 * popover.c so that the other pills, which are built by the same code,
 * stay exactly as they are. If the pill isn't built the way this expects,
 * there is simply no line. */
static void
build_subtitle(ExtrasMenuVpn *vpn)
{
    GtkWidget *main_box = gtk_widget_get_parent(vpn->label);

    if (main_box == NULL || !GTK_IS_BOX(main_box))
        return;

    /* The scrolled window and the viewport GTK puts inside it draw
     * nothing of their own here, and want no room around the text. The
     * provider has to go on each of them: a provider only reaches the
     * widget it is added to, not its children. */
    static GtkCssProvider *plain_provider = NULL;

    if (plain_provider == NULL)
    {
        plain_provider = gtk_css_provider_new();
        gtk_css_provider_load_from_data(plain_provider,
                                         ".extras-menu-vpn-subtitle {"
                                         "  background: none; border: none; box-shadow: none;"
                                         "  padding: 0; margin: 0; min-height: 0;"
                                         "}",
                                         -1, NULL);
    }

    GtkWidget *text_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_valign(text_box, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(text_box, TRUE);

    g_object_ref(vpn->label);
    gtk_container_remove(GTK_CONTAINER(main_box), vpn->label);
    gtk_box_pack_start(GTK_BOX(text_box), vpn->label, FALSE, FALSE, 0);
    g_object_unref(vpn->label);

    vpn->subtitle_scroller = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(vpn->subtitle_scroller),
                                   GTK_POLICY_EXTERNAL, GTK_POLICY_NEVER);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(vpn->subtitle_scroller), GTK_SHADOW_NONE);
    gtk_widget_set_opacity(vpn->subtitle_scroller, SUBTITLE_OPACITY);

    vpn->subtitle_label = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(vpn->subtitle_label), 0.0);

    PangoAttrList *attributes = pango_attr_list_new();
    pango_attr_list_insert(attributes, pango_attr_scale_new(PANGO_SCALE_SMALL));
    gtk_label_set_attributes(GTK_LABEL(vpn->subtitle_label), attributes);
    pango_attr_list_unref(attributes);

    gtk_container_add(GTK_CONTAINER(vpn->subtitle_scroller), vpn->subtitle_label);

    GtkStyleContext *context = gtk_widget_get_style_context(vpn->subtitle_scroller);
    gtk_style_context_add_class(context, "extras-menu-vpn-subtitle");
    gtk_style_context_add_provider(context, GTK_STYLE_PROVIDER(plain_provider),
                                    GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

    GtkWidget *viewport = gtk_bin_get_child(GTK_BIN(vpn->subtitle_scroller));
    if (viewport != NULL)
    {
        context = gtk_widget_get_style_context(viewport);
        gtk_style_context_add_class(context, "extras-menu-vpn-subtitle");
        gtk_style_context_add_provider(context, GTK_STYLE_PROVIDER(plain_provider),
                                        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    }

    gtk_box_pack_start(GTK_BOX(text_box), vpn->subtitle_scroller, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(main_box), text_box, TRUE, TRUE, 0);

    /* The line stays hidden until set_subtitle() has something to say;
     * no_show_all keeps a later show_all() from revealing it. */
    gtk_widget_show(vpn->subtitle_label);
    if (viewport != NULL)
        gtk_widget_show(viewport);
    gtk_widget_set_no_show_all(vpn->subtitle_scroller, TRUE);
    gtk_widget_show(text_box);

    g_signal_connect(gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(vpn->subtitle_scroller)),
                     "changed", G_CALLBACK(on_subtitle_adjustment_changed), vpn);
    g_signal_connect(vpn->subtitle_scroller, "map", G_CALLBACK(on_subtitle_mapped), vpn);
}

/* On top: running VPNs, then the rest by name. */
static gint
compare_profiles(gconstpointer a, gconstpointer b, gpointer user_data)
{
    ExtrasMenuVpn *vpn = user_data;
    const VpnProfile *pa = *(VpnProfile *const *) a;
    const VpnProfile *pb = *(VpnProfile *const *) b;

    gboolean a_running = find_active_for_profile(vpn, pa->path) != NULL;
    gboolean b_running = find_active_for_profile(vpn, pb->path) != NULL;

    if (a_running != b_running)
        return a_running ? -1 : 1;

    return g_utf8_collate(pa->id, pb->id);
}

static GtkWidget *
make_profile_row(const VpnProfile *profile, gint state)
{
    GtkWidget *row_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(row_box), 6);

    GtkWidget *icon = gtk_image_new_from_icon_name("network-vpn-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_box_pack_start(GTK_BOX(row_box), icon, FALSE, FALSE, 0);

    GtkWidget *name = gtk_label_new(profile->id);
    gtk_label_set_xalign(GTK_LABEL(name), 0.0);
    gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(name, TRUE);
    gtk_box_pack_start(GTK_BOX(row_box), name, TRUE, TRUE, 0);

    const gchar *text = state_text(state);
    if (text != NULL)
    {
        GtkWidget *status = gtk_label_new(text);
        gtk_style_context_add_class(gtk_widget_get_style_context(status), "dim-label");
        gtk_box_pack_start(GTK_BOX(row_box), status, FALSE, FALSE, 0);
    }

    GtkWidget *row = gtk_list_box_row_new();
    gtk_container_add(GTK_CONTAINER(row), row_box);
    g_object_set_data_full(G_OBJECT(row), ROW_PATH_KEY, g_strdup(profile->path), g_free);

    /* The name may be cut to fit the list; the tooltip has all of it. */
    gchar *kind = profile_kind(profile);
    gchar *tooltip = g_strdup_printf("%s (%s)", profile->id, kind);
    gtk_widget_set_tooltip_text(row, tooltip);
    g_free(tooltip);
    g_free(kind);

    gtk_widget_show_all(row);
    return row;
}

/* The list's only row when there is nothing to choose from. */
static GtkWidget *
make_hint_row(const gchar *text, const gchar *tooltip)
{
    GtkWidget *label = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(label), 0.0);
    gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
    /* A label isn't a container, so the room around it is a margin. */
    gtk_widget_set_margin_top(label, 6);
    gtk_widget_set_margin_bottom(label, 6);
    gtk_widget_set_margin_start(label, 6);
    gtk_widget_set_margin_end(label, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(label), "dim-label");

    GtkWidget *row = gtk_list_box_row_new();
    gtk_container_add(GTK_CONTAINER(row), label);
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);
    gtk_widget_set_tooltip_text(row, tooltip);

    gtk_widget_show_all(row);
    return row;
}

static void
rebuild_list(ExtrasMenuVpn *vpn)
{
    GPtrArray *sorted = g_ptr_array_new();
    GHashTableIter iter;
    gpointer value;

    g_hash_table_iter_init(&iter, vpn->profiles);
    while (g_hash_table_iter_next(&iter, NULL, &value))
        g_ptr_array_add(sorted, value);
    g_ptr_array_sort_with_data(sorted, compare_profiles, vpn);

    /* What the list would show, as one string: the list is only rebuilt
     * when this differs from what it shows now, so a refresh that changed
     * nothing doesn't make the rows flicker under the pointer. */
    GString *signature = g_string_new(vpn->nm_available ? "up" : "down");
    for (guint i = 0; i < sorted->len; i++)
    {
        const VpnProfile *profile = g_ptr_array_index(sorted, i);
        VpnActive *active = find_active_for_profile(vpn, profile->path);

        g_string_append_printf(signature, "\x1f%s\x1e%s\x1e%s\x1e%d", profile->path, profile->id,
                               profile->type, active != NULL ? active->state : 0);
    }

    if (g_strcmp0(signature->str, vpn->list_signature) == 0)
    {
        g_string_free(signature, TRUE);
        g_ptr_array_free(sorted, TRUE);
        return;
    }

    g_free(vpn->list_signature);
    vpn->list_signature = g_string_free(signature, FALSE);

    GList *rows = gtk_container_get_children(GTK_CONTAINER(vpn->list_box));
    for (GList *l = rows; l != NULL; l = l->next)
        gtk_widget_destroy(GTK_WIDGET(l->data));
    g_list_free(rows);

    if (sorted->len == 0)
    {
        if (vpn->nm_available)
        {
            gtk_list_box_insert(GTK_LIST_BOX(vpn->list_box),
                                make_hint_row("No VPN connections",
                                              "Add one in the network settings "
                                              "(nm-connection-editor)"),
                                -1);
        }
        else
        {
            gtk_list_box_insert(GTK_LIST_BOX(vpn->list_box),
                                make_hint_row("NetworkManager isn't running", NULL), -1);
        }
    }

    for (guint i = 0; i < sorted->len; i++)
    {
        const VpnProfile *profile = g_ptr_array_index(sorted, i);
        VpnActive *active = find_active_for_profile(vpn, profile->path);

        gtk_list_box_insert(GTK_LIST_BOX(vpn->list_box),
                            make_profile_row(profile, active != NULL ? active->state : 0), -1);
    }

    g_ptr_array_free(sorted, TRUE);
}

/* Brings the pill (on/off, spinner, tooltip) and the list in line
 * with what is known. Called after anything changed. */
static void
update_ui(ExtrasMenuVpn *vpn)
{
    guint connecting = 0;
    guint connected = 0;
    const VpnProfile *shown = NULL;
    GHashTableIter iter;
    gpointer value;

    g_hash_table_iter_init(&iter, vpn->active);
    while (g_hash_table_iter_next(&iter, NULL, &value))
    {
        const VpnActive *active = value;
        const VpnProfile *profile = g_hash_table_lookup(vpn->profiles, active->profile_path);

        if (active->state == ACTIVE_STATE_ACTIVATING)
            connecting++;
        else if (active->state == ACTIVE_STATE_ACTIVATED)
            connected++;
        else
            continue;

        /* The pill names a connected VPN in preference to one that is
         * still connecting. */
        if (profile != NULL && (shown == NULL || active->state == ACTIVE_STATE_ACTIVATED))
            shown = profile;
    }

    /* A connect request that NetworkManager hasn't answered yet already
     * counts as connecting: otherwise the switch would flip back off until
     * the answer arrives, and the pill would still say "VPN". */
    if (vpn->activations_in_flight > 0)
    {
        connecting++;

        if (shown == NULL && vpn->requested_path != NULL)
            shown = g_hash_table_lookup(vpn->profiles, vpn->requested_path);
    }

    gboolean on = (connecting + connected) > 0;
    set_toggle_active(vpn, on);

    /* The label keeps saying "VPN" (see popover.c for why); which VPN is
     * on is told by the line under it, the tooltip and the list. */

    if (connecting > 0)
    {
        gtk_stack_set_visible_child_name(GTK_STACK(vpn->icon_stack), "spinner");
        gtk_spinner_start(GTK_SPINNER(vpn->spinner));
    }
    else
    {
        gtk_spinner_stop(GTK_SPINNER(vpn->spinner));
        gtk_stack_set_visible_child_name(GTK_STACK(vpn->icon_stack), "icon");
    }

    gchar *tooltip = NULL;
    gchar *subtitle = NULL;
    if (connected > 0 && shown != NULL)
    {
        tooltip = g_strdup_printf("Connected to %s", shown->id);
        subtitle = g_strdup_printf("Connected via %s", shown->id);
    }
    else if (connecting > 0 && shown != NULL)
    {
        tooltip = g_strdup_printf("Connecting to %s\xE2\x80\xA6", shown->id);
        subtitle = g_strdup_printf("Connecting to %s\xE2\x80\xA6", shown->id);
    }
    gtk_widget_set_tooltip_text(vpn->pill, tooltip);
    set_subtitle(vpn, subtitle);
    g_free(tooltip);
    g_free(subtitle);

    rebuild_list(vpn);
}

/* Opens or closes the list and keeps the chevron pointing the right way.
 * Opening it closes the Wi-Fi and Bluetooth lists: only one is open at a
 * time. (The other direction -- opening one of those closes this one --
 * is on_other_list_toggled().) */
static void
set_list_open(ExtrasMenuVpn *vpn, gboolean open)
{
    vpn->list_open = open;

    gtk_revealer_set_reveal_child(GTK_REVEALER(vpn->revealer), open);
    gtk_image_set_from_icon_name(GTK_IMAGE(vpn->chevron),
                                 open ? "pan-down-symbolic" : "pan-end-symbolic",
                                 GTK_ICON_SIZE_BUTTON);

    if (!open)
        return;

    ExtrasMenuPlugin *plugin = vpn->plugin;

    if (vpn->network_revealer != NULL &&
        gtk_revealer_get_reveal_child(GTK_REVEALER(vpn->network_revealer)))
        extras_menu_network_ui_set_list_open(plugin, FALSE);

    if (vpn->bluetooth_revealer != NULL &&
        gtk_revealer_get_reveal_child(GTK_REVEALER(vpn->bluetooth_revealer)))
        extras_menu_bluetooth_ui_set_list_open(plugin, FALSE);
}

/* --- NetworkManager: saved connections ------------------------------------ */

typedef struct
{
    ExtrasMenuVpn *vpn;   /* only valid while !aborted */
    guint generation;
    guint pending;        /* GetSettings requests not answered yet */
    gboolean aborted;     /* cancelled: the module is gone, so only free this */
} ProfileFetch;

typedef struct
{
    ProfileFetch *fetch;
    gchar *path;
} SettingsCall;

static void fetch_profiles(ExtrasMenuVpn *vpn);
static void fetch_active(ExtrasMenuVpn *vpn);

/* Reads what the settings of a connection (an a{sa{sv}}) say about it. NULL
 * if it is not a VPN. */
static VpnProfile *
profile_from_settings(const gchar *path, GVariant *settings)
{
    GVariant *connection = g_variant_lookup_value(settings, "connection", G_VARIANT_TYPE("a{sv}"));
    if (connection == NULL)
        return NULL;

    const gchar *type = NULL;
    const gchar *id = NULL;
    guint64 timestamp = 0;

    g_variant_lookup(connection, "type", "&s", &type);
    g_variant_lookup(connection, "id", "&s", &id);
    g_variant_lookup(connection, "timestamp", "t", &timestamp);

    VpnProfile *profile = NULL;

    if (is_vpn_type(type))
    {
        profile = g_new0(VpnProfile, 1);
        profile->path = g_strdup(path);
        profile->id = g_strdup(id != NULL ? id : "VPN");
        profile->type = g_strdup(type);
        profile->timestamp = timestamp;

        if (g_strcmp0(type, "vpn") == 0)
        {
            GVariant *vpn_section = g_variant_lookup_value(settings, "vpn", G_VARIANT_TYPE("a{sv}"));
            if (vpn_section != NULL)
            {
                const gchar *service = NULL;

                if (g_variant_lookup(vpn_section, "service-type", "&s", &service) && service != NULL)
                {
                    const gchar *dot = strrchr(service, '.');
                    profile->service = g_strdup(dot != NULL ? dot + 1 : service);
                }
                g_variant_unref(vpn_section);
            }
        }
    }

    g_variant_unref(connection);
    return profile;
}

static void
profile_fetch_one_done(ProfileFetch *fetch)
{
    if (--fetch->pending > 0)
        return;

    /* The last answer is in. If the module is gone, or a newer read has
     * started since, there is nothing to do with them. */
    if (!fetch->aborted && fetch->generation == fetch->vpn->profile_generation)
        update_ui(fetch->vpn);

    g_free(fetch);
}

static void
on_get_settings_finished(GObject *source, GAsyncResult *result, gpointer user_data)
{
    SettingsCall *call = user_data;
    ProfileFetch *fetch = call->fetch;
    GError *error = NULL;

    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    if (reply == NULL && was_cancelled(error))
        fetch->aborted = TRUE;

    if (!fetch->aborted)
    {
        ExtrasMenuVpn *vpn = fetch->vpn;

        if (reply != NULL)
        {
            GVariant *settings = NULL;
            g_variant_get(reply, "(@a{sa{sv}})", &settings);

            VpnProfile *profile = profile_from_settings(call->path, settings);
            if (profile != NULL)
                g_hash_table_replace(vpn->profiles, g_strdup(call->path), profile);
            else
                g_hash_table_add(vpn->not_vpn, g_strdup(call->path));

            g_variant_unref(settings);
        }
        /* An error here (the connection was deleted while we asked) is
         * dealt with by the ConnectionRemoved signal. */
    }

    if (reply != NULL)
        g_variant_unref(reply);
    g_clear_error(&error);

    g_free(call->path);
    g_free(call);
    profile_fetch_one_done(fetch);
}

static void
on_list_connections_finished(GObject *source, GAsyncResult *result, gpointer user_data)
{
    ProfileFetch *fetch = user_data;
    GError *error = NULL;

    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    if (reply == NULL && was_cancelled(error))
    {
        g_clear_error(&error);
        g_free(fetch);
        return;
    }

    ExtrasMenuVpn *vpn = fetch->vpn;

    if (reply == NULL)
    {
        /* NetworkManager isn't there (yet): nothing is known. The
         * NameOwnerChanged signal brings us back when it appears. */
        g_clear_error(&error);
        vpn->nm_available = FALSE;
        g_hash_table_remove_all(vpn->profiles);
        g_hash_table_remove_all(vpn->not_vpn);
        if (fetch->generation == vpn->profile_generation)
            update_ui(vpn);
        g_free(fetch);
        return;
    }

    vpn->nm_available = TRUE;

    GVariant *paths_variant = NULL;
    g_variant_get(reply, "(@ao)", &paths_variant);

    gsize n = g_variant_n_children(paths_variant);
    GHashTable *present = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    GPtrArray *to_read = g_ptr_array_new_with_free_func(g_free);

    for (gsize i = 0; i < n; i++)
    {
        GVariant *child = g_variant_get_child_value(paths_variant, i);
        gchar *path = g_variant_dup_string(child, NULL);

        g_hash_table_add(present, g_strdup(path));

        if (g_hash_table_contains(vpn->profiles, path) || g_hash_table_contains(vpn->not_vpn, path))
            g_free(path);
        else
            g_ptr_array_add(to_read, path);

        g_variant_unref(child);
    }

    /* Forget connections that no longer exist. */
    GHashTableIter iter;
    gpointer key;

    g_hash_table_iter_init(&iter, vpn->profiles);
    while (g_hash_table_iter_next(&iter, &key, NULL))
    {
        if (!g_hash_table_contains(present, key))
            g_hash_table_iter_remove(&iter);
    }

    g_hash_table_iter_init(&iter, vpn->not_vpn);
    while (g_hash_table_iter_next(&iter, &key, NULL))
    {
        if (!g_hash_table_contains(present, key))
            g_hash_table_iter_remove(&iter);
    }

    g_hash_table_unref(present);
    g_variant_unref(paths_variant);
    g_variant_unref(reply);

    if (to_read->len == 0)
    {
        if (fetch->generation == vpn->profile_generation)
            update_ui(vpn);
        g_ptr_array_free(to_read, TRUE);
        g_free(fetch);
        return;
    }

    /* The number of answers to wait for, set before the first call. */
    fetch->pending = to_read->len;

    for (guint i = 0; i < to_read->len; i++)
    {
        SettingsCall *call = g_new0(SettingsCall, 1);
        call->fetch = fetch;
        call->path = g_ptr_array_index(to_read, i);
        g_ptr_array_index(to_read, i) = NULL; /* now owned by the call */

        g_dbus_connection_call(vpn->bus, VPN_NM_BUS, call->path, VPN_NM_CONN_IFACE, "GetSettings",
                               NULL, G_VARIANT_TYPE("(a{sa{sv}})"), G_DBUS_CALL_FLAGS_NONE, -1,
                               vpn->cancellable, on_get_settings_finished, call);
    }

    g_ptr_array_free(to_read, TRUE);
}

static void
fetch_profiles(ExtrasMenuVpn *vpn)
{
    if (vpn->bus == NULL)
        return;

    ProfileFetch *fetch = g_new0(ProfileFetch, 1);
    fetch->vpn = vpn;
    fetch->generation = ++vpn->profile_generation;

    g_dbus_connection_call(vpn->bus, VPN_NM_BUS, VPN_NM_SETTINGS_PATH, VPN_NM_SETTINGS_IFACE,
                           "ListConnections", NULL, G_VARIANT_TYPE("(ao)"), G_DBUS_CALL_FLAGS_NONE,
                           -1, vpn->cancellable, on_list_connections_finished, fetch);
}

static gboolean
on_profile_refresh_timeout(gpointer user_data)
{
    ExtrasMenuVpn *vpn = user_data;

    vpn->profile_refresh_source = 0;
    fetch_profiles(vpn);
    return G_SOURCE_REMOVE;
}

static void
schedule_profile_refresh(ExtrasMenuVpn *vpn)
{
    if (vpn->profile_refresh_source == 0)
    {
        vpn->profile_refresh_source =
            g_timeout_add(PROFILE_REFRESH_DELAY_MS, on_profile_refresh_timeout, vpn);
    }
}

/* --- NetworkManager: running connections ---------------------------------- */

typedef struct
{
    ExtrasMenuVpn *vpn;   /* only valid while !aborted */
    guint generation;
    guint pending;
    gboolean aborted;
    GPtrArray *found;     /* VpnActive*, for the VPN ones among them */
} ActiveFetch;

static void
active_fetch_free(ActiveFetch *fetch)
{
    g_ptr_array_unref(fetch->found);
    g_free(fetch);
}

static void
active_fetch_one_done(ActiveFetch *fetch)
{
    if (--fetch->pending > 0)
        return;

    if (!fetch->aborted && fetch->generation == fetch->vpn->active_generation)
    {
        ExtrasMenuVpn *vpn = fetch->vpn;

        /* The table takes over the entries, so the array must no longer
         * free them. */
        g_ptr_array_set_free_func(fetch->found, NULL);

        g_hash_table_remove_all(vpn->active);
        for (guint i = 0; i < fetch->found->len; i++)
        {
            VpnActive *active = g_ptr_array_index(fetch->found, i);

            g_hash_table_replace(vpn->active, g_strdup(active->path), active);
        }

        update_ui(vpn);
    }

    active_fetch_free(fetch);
}

static void
on_active_props_finished(GObject *source, GAsyncResult *result, gpointer user_data)
{
    gpointer *data = user_data; /* { ActiveFetch*, path } */
    ActiveFetch *fetch = data[0];
    gchar *path = data[1];
    GError *error = NULL;

    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    if (reply == NULL && was_cancelled(error))
        fetch->aborted = TRUE;

    if (reply != NULL && !fetch->aborted)
    {
        GVariant *props = NULL;
        g_variant_get(reply, "(@a{sv})", &props);

        const gchar *type = NULL;
        const gchar *profile_path = NULL;
        guint32 state = 0;

        g_variant_lookup(props, "Type", "&s", &type);
        g_variant_lookup(props, "Connection", "&o", &profile_path);
        g_variant_lookup(props, "State", "u", &state);

        if (is_vpn_type(type) && profile_path != NULL)
        {
            VpnActive *active = g_new0(VpnActive, 1);
            active->path = g_strdup(path);
            active->profile_path = g_strdup(profile_path);
            active->state = (gint) state;
            g_ptr_array_add(fetch->found, active);
        }

        g_variant_unref(props);
    }

    if (reply != NULL)
        g_variant_unref(reply);
    g_clear_error(&error);

    g_free(path);
    g_free(data);
    active_fetch_one_done(fetch);
}

static void
on_active_list_finished(GObject *source, GAsyncResult *result, gpointer user_data)
{
    ActiveFetch *fetch = user_data;
    GError *error = NULL;

    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    if (reply == NULL && was_cancelled(error))
    {
        g_clear_error(&error);
        active_fetch_free(fetch);
        return;
    }

    ExtrasMenuVpn *vpn = fetch->vpn;

    if (reply == NULL)
    {
        g_clear_error(&error);
        if (fetch->generation == vpn->active_generation)
        {
            g_hash_table_remove_all(vpn->active);
            update_ui(vpn);
        }
        active_fetch_free(fetch);
        return;
    }

    GVariant *boxed = NULL;
    g_variant_get(reply, "(v)", &boxed);
    gchar **paths = g_variant_dup_objv(boxed, NULL);
    g_variant_unref(boxed);
    g_variant_unref(reply);

    guint n = g_strv_length(paths);

    if (n == 0)
    {
        if (fetch->generation == vpn->active_generation)
        {
            g_hash_table_remove_all(vpn->active);
            update_ui(vpn);
        }
        g_strfreev(paths);
        active_fetch_free(fetch);
        return;
    }

    fetch->pending = n; /* the number of answers to wait for, set before the first call */

    for (guint i = 0; i < n; i++)
    {
        gpointer *data = g_new0(gpointer, 2);
        data[0] = fetch;
        data[1] = g_strdup(paths[i]);

        g_dbus_connection_call(vpn->bus, VPN_NM_BUS, paths[i], "org.freedesktop.DBus.Properties",
                               "GetAll", g_variant_new("(s)", VPN_NM_ACTIVE_IFACE),
                               G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, -1,
                               vpn->cancellable, on_active_props_finished, data);
    }

    g_strfreev(paths);
}

static void
fetch_active(ExtrasMenuVpn *vpn)
{
    if (vpn->bus == NULL)
        return;

    ActiveFetch *fetch = g_new0(ActiveFetch, 1);
    fetch->vpn = vpn;
    fetch->generation = ++vpn->active_generation;
    fetch->found = g_ptr_array_new_with_free_func(active_free);

    g_dbus_connection_call(vpn->bus, VPN_NM_BUS, VPN_NM_PATH, "org.freedesktop.DBus.Properties",
                           "Get", g_variant_new("(ss)", VPN_NM_IFACE, "ActiveConnections"),
                           G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, -1, vpn->cancellable,
                           on_active_list_finished, fetch);
}

static gboolean
on_active_refresh_timeout(gpointer user_data)
{
    ExtrasMenuVpn *vpn = user_data;

    vpn->active_refresh_source = 0;
    fetch_active(vpn);
    return G_SOURCE_REMOVE;
}

static void
schedule_active_refresh(ExtrasMenuVpn *vpn)
{
    if (vpn->active_refresh_source == 0)
    {
        vpn->active_refresh_source =
            g_timeout_add(ACTIVE_REFRESH_DELAY_MS, on_active_refresh_timeout, vpn);
    }
}

/* --- connecting and disconnecting ----------------------------------------- */

/* Why a VPN went down while it was still coming up (NMActiveConnectionStateReason),
 * as a sentence for the user. NULL for the reasons that are not a failure:
 * the user's own disconnect, the connection being removed, and so on. */
static const gchar *
failure_text(guint32 reason)
{
    switch (reason)
    {
    case 3:
        return "The network connection was lost while connecting.";
    case 4:
        return "The VPN service stopped unexpectedly.";
    case 5:
        return "The VPN server sent a network configuration that can't be used.";
    case 6:
        return "The connection timed out.";
    case 7:
        return "The VPN service took too long to start.";
    case 8:
        return "The VPN service could not be started. Is its NetworkManager plugin installed?";
    case 9:
        return "The VPN needs a password, and nothing is running that can ask for it. "
               "Start a NetworkManager agent (such as nm-applet), or save the password "
               "in the connection's settings.";
    case 10:
        return "Login failed: wrong user name or password.";
    case 12:
        return "A connection this VPN depends on failed.";
    default:
        return NULL;
    }
}

static void
show_failure(ExtrasMenuVpn *vpn, const gchar *profile_path, const gchar *text)
{
    const VpnProfile *profile = g_hash_table_lookup(vpn->profiles, profile_path);
    gchar *secondary = g_strdup_printf("%s%s%s", profile != NULL ? profile->id : "",
                                       profile != NULL ? ": " : "", text);

    extras_menu_dropdown_show_message(vpn->plugin, GTK_MESSAGE_ERROR,
                                      "Couldn't connect to the VPN", secondary);
    g_free(secondary);
}

typedef struct
{
    ExtrasMenuVpn *vpn;
    gchar *profile_path;
} RequestCtx;

static void
request_ctx_free(RequestCtx *ctx)
{
    g_free(ctx->profile_path);
    g_free(ctx);
}

static void
on_activate_finished(GObject *source, GAsyncResult *result, gpointer user_data)
{
    RequestCtx *ctx = user_data;
    GError *error = NULL;

    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    if (reply == NULL && was_cancelled(error))
    {
        g_clear_error(&error);
        request_ctx_free(ctx);
        return;
    }

    ExtrasMenuVpn *vpn = ctx->vpn;
    vpn->calls_in_flight--;
    if (--vpn->activations_in_flight == 0)
        g_clear_pointer(&vpn->requested_path, g_free);

    if (reply != NULL)
    {
        /* Show "Connecting..." at once. Without it the pill would only
         * change when NetworkManager's own announcement is read back. */
        const gchar *active_path = NULL;
        g_variant_get(reply, "(&o)", &active_path);

        VpnActive *active = g_new0(VpnActive, 1);
        active->path = g_strdup(active_path);
        active->profile_path = g_strdup(ctx->profile_path);
        active->state = ACTIVE_STATE_ACTIVATING;
        g_hash_table_replace(vpn->active, g_strdup(active->path), active);

        /* Makes a read that started before this was known drop its result. */
        vpn->active_generation++;

        g_variant_unref(reply);
        schedule_active_refresh(vpn);
    }
    else
    {
        g_dbus_error_strip_remote_error(error);
        show_failure(vpn, ctx->profile_path, error != NULL ? error->message : "Unknown error.");
        g_clear_error(&error);
    }

    update_ui(vpn);
    request_ctx_free(ctx);
}

static void
on_deactivate_finished(GObject *source, GAsyncResult *result, gpointer user_data)
{
    RequestCtx *ctx = user_data;
    GError *error = NULL;

    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    if (reply == NULL && was_cancelled(error))
    {
        g_clear_error(&error);
        request_ctx_free(ctx);
        return;
    }

    ExtrasMenuVpn *vpn = ctx->vpn;
    vpn->calls_in_flight--;

    if (reply != NULL)
        g_variant_unref(reply);

    /* Whether it worked or not (it may have been gone already), what
     * NetworkManager says now is the truth. */
    g_clear_error(&error);
    schedule_active_refresh(vpn);

    request_ctx_free(ctx);
}

static void
deactivate_active(ExtrasMenuVpn *vpn, VpnActive *active)
{
    if (vpn->bus == NULL)
        return;

    RequestCtx *ctx = g_new0(RequestCtx, 1);
    ctx->vpn = vpn;
    ctx->profile_path = g_strdup(active->profile_path);

    active->state = ACTIVE_STATE_DEACTIVATING;
    vpn->calls_in_flight++;

    g_dbus_connection_call(vpn->bus, VPN_NM_BUS, VPN_NM_PATH, VPN_NM_IFACE, "DeactivateConnection",
                           g_variant_new("(o)", active->path), NULL, G_DBUS_CALL_FLAGS_NONE, -1,
                           vpn->cancellable, on_deactivate_finished, ctx);
}

static void
deactivate_all(ExtrasMenuVpn *vpn)
{
    GList *actives = g_hash_table_get_values(vpn->active);

    for (GList *l = actives; l != NULL; l = l->next)
    {
        VpnActive *active = l->data;

        if (active->state != ACTIVE_STATE_DEACTIVATING)
            deactivate_active(vpn, active);
    }

    g_list_free(actives);
    update_ui(vpn);
}

/* Connects to a saved VPN, first switching off any other one that is on:
 * the pill is a single switch, so one VPN at a time. */
static void
activate_profile(ExtrasMenuVpn *vpn, const gchar *profile_path)
{
    if (vpn->bus == NULL)
        return;

    GList *actives = g_hash_table_get_values(vpn->active);
    for (GList *l = actives; l != NULL; l = l->next)
    {
        VpnActive *active = l->data;

        if (g_strcmp0(active->profile_path, profile_path) != 0 &&
            active->state != ACTIVE_STATE_DEACTIVATING)
            deactivate_active(vpn, active);
    }
    g_list_free(actives);

    RequestCtx *ctx = g_new0(RequestCtx, 1);
    ctx->vpn = vpn;
    ctx->profile_path = g_strdup(profile_path);
    vpn->calls_in_flight++;
    vpn->activations_in_flight++;
    g_free(vpn->requested_path);
    vpn->requested_path = g_strdup(profile_path);

    /* "/" for the device and the access point: NetworkManager picks them. */
    g_dbus_connection_call(vpn->bus, VPN_NM_BUS, VPN_NM_PATH, VPN_NM_IFACE, "ActivateConnection",
                           g_variant_new("(ooo)", profile_path, "/", "/"), G_VARIANT_TYPE("(o)"),
                           G_DBUS_CALL_FLAGS_NONE, -1, vpn->cancellable, on_activate_finished, ctx);

    update_ui(vpn);
}

/* The VPN the main button connects: the only one, or else the one used
 * most recently. NULL when there is none or no way to tell. */
static const VpnProfile *
pick_default_profile(ExtrasMenuVpn *vpn)
{
    const VpnProfile *best = NULL;
    GHashTableIter iter;
    gpointer value;

    if (g_hash_table_size(vpn->profiles) == 1)
    {
        g_hash_table_iter_init(&iter, vpn->profiles);
        g_hash_table_iter_next(&iter, NULL, &value);
        return value;
    }

    g_hash_table_iter_init(&iter, vpn->profiles);
    while (g_hash_table_iter_next(&iter, NULL, &value))
    {
        const VpnProfile *profile = value;

        if (profile->timestamp == 0)
            continue;

        if (best == NULL || profile->timestamp > best->timestamp ||
            (profile->timestamp == best->timestamp && g_utf8_collate(profile->id, best->id) < 0))
            best = profile;
    }

    return best;
}

/* --- NetworkManager: change signals --------------------------------------- */

static void
handle_active_state_changed(ExtrasMenuVpn *vpn, const gchar *path, guint32 state, guint32 reason)
{
    VpnActive *active = g_hash_table_lookup(vpn->active, path);

    if (active == NULL)
    {
        /* Not one we know of: maybe a VPN started elsewhere (nmcli, the
         * other applet), maybe just a Wi-Fi connection. Looking costs
         * little. */
        schedule_active_refresh(vpn);
        return;
    }

    gint previous = active->state;
    active->state = (gint) state;

    if (state == ACTIVE_STATE_DEACTIVATED)
    {
        /* One that went down while still coming up failed; tell why. One
         * that was up and went down (or that the user switched off) is not
         * worth a dialog -- the pill just turns off. */
        const gchar *text = failure_text(reason);

        if (previous == ACTIVE_STATE_ACTIVATING && text != NULL)
        {
            gchar *profile_path = g_strdup(active->profile_path);
            show_failure(vpn, profile_path, text);
            g_free(profile_path);
        }

        g_hash_table_remove(vpn->active, path);
    }

    update_ui(vpn);
    schedule_active_refresh(vpn);
}

static void
on_nm_signal(GDBusConnection *connection, const gchar *sender_name, const gchar *object_path,
             const gchar *interface_name, const gchar *signal_name, GVariant *parameters,
             gpointer user_data)
{
    (void) connection;
    (void) sender_name;

    VpnToken *token = user_data;
    ExtrasMenuVpn *vpn = token->vpn;

    if (vpn == NULL)
        return; /* the module was freed while this was on its way */

    if (g_strcmp0(interface_name, "org.freedesktop.DBus.Properties") == 0)
    {
        /* Subscribed for NetworkManager's own properties only; the one
         * that matters is the list of running connections. */
        GVariant *changed = g_variant_get_child_value(parameters, 1);
        GVariant *value = g_variant_lookup_value(changed, "ActiveConnections", NULL);

        if (value != NULL)
        {
            schedule_active_refresh(vpn);
            g_variant_unref(value);
        }
        g_variant_unref(changed);
    }
    else if (g_strcmp0(interface_name, VPN_NM_ACTIVE_IFACE) == 0)
    {
        guint32 state = 0;
        guint32 reason = 0;

        g_variant_get(parameters, "(uu)", &state, &reason);
        handle_active_state_changed(vpn, object_path, state, reason);
    }
    else if (g_strcmp0(interface_name, VPN_NM_SETTINGS_IFACE) == 0)
    {
        if (g_strcmp0(signal_name, "ConnectionRemoved") == 0)
        {
            const gchar *removed = NULL;

            g_variant_get(parameters, "(&o)", &removed);
            g_hash_table_remove(vpn->profiles, removed);
            g_hash_table_remove(vpn->not_vpn, removed);
        }
        schedule_profile_refresh(vpn); /* a new one, or one fewer */
    }
    else if (g_strcmp0(interface_name, VPN_NM_CONN_IFACE) == 0)
    {
        /* A connection was edited (or just used: NetworkManager records
         * the time in it): read that one again. */
        g_hash_table_remove(vpn->profiles, object_path);
        g_hash_table_remove(vpn->not_vpn, object_path);
        schedule_profile_refresh(vpn);
    }
    else if (g_strcmp0(interface_name, "org.freedesktop.DBus") == 0)
    {
        /* NetworkManager started, stopped or restarted. */
        const gchar *name = NULL;
        const gchar *old_owner = NULL;
        const gchar *new_owner = NULL;

        g_variant_get(parameters, "(&s&s&s)", &name, &old_owner, &new_owner);

        if (new_owner[0] == '\0')
        {
            vpn->nm_available = FALSE;
            g_hash_table_remove_all(vpn->profiles);
            g_hash_table_remove_all(vpn->not_vpn);
            g_hash_table_remove_all(vpn->active);
            vpn->profile_generation++;
            vpn->active_generation++;
            update_ui(vpn);
        }
        else
        {
            schedule_profile_refresh(vpn);
            schedule_active_refresh(vpn);
        }
    }
}

static void
subscribe(ExtrasMenuVpn *vpn, guint slot, const gchar *sender, const gchar *interface_name,
          const gchar *member, const gchar *object_path, const gchar *arg0)
{
    g_atomic_int_inc(&vpn->token->ref_count);

    vpn->subscriptions[slot] = g_dbus_connection_signal_subscribe(
        vpn->bus, sender, interface_name, member, object_path, arg0, G_DBUS_SIGNAL_FLAGS_NONE,
        on_nm_signal, vpn->token, token_unref);
}

/* --- widget handlers ------------------------------------------------------ */

static void
on_toggle_toggled(GtkToggleButton *toggle, ExtrasMenuVpn *vpn)
{
    if (vpn->updating_from_backend)
        return;

    if (!gtk_toggle_button_get_active(toggle))
    {
        deactivate_all(vpn);
        return;
    }

    const VpnProfile *profile = pick_default_profile(vpn);

    if (profile != NULL)
    {
        activate_profile(vpn, profile->path);
        return;
    }

    /* Nothing to connect without asking: no VPN saved, or several and
     * none ever used. Put the switch back and let the user choose. */
    set_toggle_active(vpn, FALSE);
    set_list_open(vpn, TRUE);
}

static void
on_expand_clicked(GtkButton *button, ExtrasMenuVpn *vpn)
{
    (void) button;
    set_list_open(vpn, !vpn->list_open);
}

static void
on_row_activated(GtkListBox *list_box, GtkListBoxRow *row, ExtrasMenuVpn *vpn)
{
    (void) list_box;

    const gchar *path = g_object_get_data(G_OBJECT(row), ROW_PATH_KEY);
    if (path == NULL || vpn->calls_in_flight > 0)
        return;

    VpnActive *active = find_active_for_profile(vpn, path);

    if (active != NULL)
    {
        /* Connected or connecting: a click switches it off. */
        deactivate_all(vpn);
    }
    else
    {
        activate_profile(vpn, path);
    }
}

/* The Wi-Fi or Bluetooth list opened or closed. */
static void
on_other_list_toggled(GObject *revealer, GParamSpec *pspec, ExtrasMenuVpn *vpn)
{
    (void) pspec;

    if (vpn->list_open && gtk_revealer_get_reveal_child(GTK_REVEALER(revealer)))
        set_list_open(vpn, FALSE);
}

/* The dropdown closed, or the pill was taken out of the menu in the
 * preferences: an open list would have nothing to close it. */
static void
on_close_list(GtkWidget *widget, ExtrasMenuVpn *vpn)
{
    (void) widget;

    if (vpn->list_open)
        set_list_open(vpn, FALSE);
}

/* --- new / free ----------------------------------------------------------- */

static void
on_bus_ready(GObject *source, GAsyncResult *result, gpointer user_data)
{
    (void) source;

    ExtrasMenuVpn *vpn = user_data;
    GError *error = NULL;

    GDBusConnection *bus = g_bus_get_finish(result, &error);
    if (bus == NULL)
    {
        /* Cancelled (the module is gone: touch nothing), or no system
         * bus, in which case the list stays as it is. */
        g_clear_error(&error);
        return;
    }

    vpn->bus = bus;

    subscribe(vpn, SUB_NM_PROPERTIES, VPN_NM_BUS, "org.freedesktop.DBus.Properties",
              "PropertiesChanged", VPN_NM_PATH, VPN_NM_IFACE);
    subscribe(vpn, SUB_ACTIVE_STATE, VPN_NM_BUS, VPN_NM_ACTIVE_IFACE, "StateChanged", NULL, NULL);
    subscribe(vpn, SUB_NEW_CONNECTION, VPN_NM_BUS, VPN_NM_SETTINGS_IFACE, "NewConnection",
              VPN_NM_SETTINGS_PATH, NULL);
    subscribe(vpn, SUB_REMOVED_CONNECTION, VPN_NM_BUS, VPN_NM_SETTINGS_IFACE, "ConnectionRemoved",
              VPN_NM_SETTINGS_PATH, NULL);
    subscribe(vpn, SUB_CONNECTION_UPDATED, VPN_NM_BUS, VPN_NM_CONN_IFACE, "Updated", NULL, NULL);
    subscribe(vpn, SUB_NAME_OWNER, "org.freedesktop.DBus", "org.freedesktop.DBus",
              "NameOwnerChanged", "/org/freedesktop/DBus", VPN_NM_BUS);

    fetch_profiles(vpn);
    fetch_active(vpn);
}

ExtrasMenuVpn *
extras_menu_vpn_new(ExtrasMenuPlugin *plugin)
{
    if (plugin == NULL || plugin->popover == NULL)
        return NULL;

    GtkWidget *content = gtk_bin_get_child(GTK_BIN(plugin->popover));

    ExtrasMenuVpn *vpn = g_new0(ExtrasMenuVpn, 1);
    vpn->plugin = plugin;
    vpn->popover = plugin->popover;
    vpn->network_revealer = plugin->network_revealer;
    vpn->bluetooth_revealer = plugin->bluetooth_revealer;

    if (!extras_menu_popover_get_vpn(content, &vpn->pill, &vpn->toggle, &vpn->label,
                                     &vpn->expand_button, &vpn->chevron, &vpn->icon_stack,
                                     &vpn->spinner, &vpn->revealer, &vpn->list_box) ||
        vpn->pill == NULL || vpn->toggle == NULL || vpn->label == NULL ||
        vpn->expand_button == NULL || vpn->chevron == NULL || vpn->icon_stack == NULL ||
        vpn->spinner == NULL || vpn->revealer == NULL || vpn->list_box == NULL)
    {
        g_free(vpn);
        return NULL;
    }

    vpn->cancellable = g_cancellable_new();
    vpn->token = g_new0(VpnToken, 1);
    vpn->token->vpn = vpn;
    vpn->token->ref_count = 1;

    vpn->profiles = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, profile_free);
    vpn->not_vpn = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    vpn->active = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, active_free);
    vpn->nm_available = TRUE; /* until NetworkManager says otherwise */

    g_signal_connect(vpn->toggle, "toggled", G_CALLBACK(on_toggle_toggled), vpn);
    g_signal_connect(vpn->expand_button, "clicked", G_CALLBACK(on_expand_clicked), vpn);
    g_signal_connect(vpn->list_box, "row-activated", G_CALLBACK(on_row_activated), vpn);
    g_signal_connect(vpn->pill, "hide", G_CALLBACK(on_close_list), vpn);
    g_signal_connect(vpn->popover, "hide", G_CALLBACK(on_close_list), vpn);

    if (vpn->network_revealer != NULL)
        g_signal_connect(vpn->network_revealer, "notify::reveal-child",
                         G_CALLBACK(on_other_list_toggled), vpn);
    if (vpn->bluetooth_revealer != NULL)
        g_signal_connect(vpn->bluetooth_revealer, "notify::reveal-child",
                         G_CALLBACK(on_other_list_toggled), vpn);

    build_subtitle(vpn);
    update_ui(vpn);

    g_bus_get(G_BUS_TYPE_SYSTEM, vpn->cancellable, on_bus_ready, vpn);
    return vpn;
}

void
extras_menu_vpn_free(ExtrasMenuVpn *vpn)
{
    if (vpn == NULL)
        return;

    /* Every request still out comes back as "cancelled" and only frees
     * its own bookkeeping (see was_cancelled()). */
    g_cancellable_cancel(vpn->cancellable);

    /* Signals already queued for the callback find no module to touch. */
    vpn->token->vpn = NULL;

    for (guint i = 0; i < SUB_COUNT; i++)
    {
        if (vpn->subscriptions[i] != 0 && vpn->bus != NULL)
            g_dbus_connection_signal_unsubscribe(vpn->bus, vpn->subscriptions[i]);
    }

    if (vpn->profile_refresh_source != 0)
        g_source_remove(vpn->profile_refresh_source);
    if (vpn->active_refresh_source != 0)
        g_source_remove(vpn->active_refresh_source);

    if (vpn->marquee_tick_id != 0)
        gtk_widget_remove_tick_callback(vpn->subtitle_scroller, vpn->marquee_tick_id);

    /* The widgets belong to the dropdown and outlive this. */
    if (vpn->subtitle_scroller != NULL)
    {
        g_signal_handlers_disconnect_by_data(vpn->subtitle_scroller, vpn);
        g_signal_handlers_disconnect_by_data(
            gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(vpn->subtitle_scroller)), vpn);
    }
    g_signal_handlers_disconnect_by_data(vpn->toggle, vpn);
    g_signal_handlers_disconnect_by_data(vpn->expand_button, vpn);
    g_signal_handlers_disconnect_by_data(vpn->list_box, vpn);
    g_signal_handlers_disconnect_by_data(vpn->pill, vpn);
    g_signal_handlers_disconnect_by_data(vpn->popover, vpn);
    if (vpn->network_revealer != NULL)
        g_signal_handlers_disconnect_by_data(vpn->network_revealer, vpn);
    if (vpn->bluetooth_revealer != NULL)
        g_signal_handlers_disconnect_by_data(vpn->bluetooth_revealer, vpn);

    g_clear_object(&vpn->bus);
    g_object_unref(vpn->cancellable);
    token_unref(vpn->token);

    g_hash_table_unref(vpn->profiles);
    g_hash_table_unref(vpn->not_vpn);
    g_hash_table_unref(vpn->active);
    g_free(vpn->list_signature);
    g_free(vpn->requested_path);
    g_free(vpn);
}
