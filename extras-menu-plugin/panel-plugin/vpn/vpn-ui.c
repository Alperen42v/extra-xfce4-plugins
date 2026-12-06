/*
 * The pill and the list under the pill grid: keeps both in step with what
 * is known about the saved and the running VPNs, and builds the list's
 * rows (the connections, the providers' own apps, "Add VPN..."). See
 * vpn-private.h.
 */

#include "vpn/vpn-private.h"
#include "network/network-ui.h"
#include "bluetooth/bluetooth-ui.h"

/* How long the list of installed VPN apps is trusted. It is read again
 * whenever the list is opened, so this only matters while it stays open. */
#define APPS_MAX_AGE (30 * G_USEC_PER_SEC)

void
vpn_set_toggle_active(ExtrasMenuVpn *vpn, gboolean active)
{
    if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(vpn->toggle)) == active)
        return;

    vpn->updating_from_backend = TRUE;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(vpn->toggle), active);
    vpn->updating_from_backend = FALSE;
}

/* On top: running VPNs, then the rest by name. */
static gint
compare_profiles(gconstpointer a, gconstpointer b, gpointer user_data)
{
    ExtrasMenuVpn *vpn = user_data;
    const VpnProfile *pa = *(VpnProfile *const *) a;
    const VpnProfile *pb = *(VpnProfile *const *) b;

    gboolean a_running = vpn_find_active_for_profile(vpn, pa->path) != NULL;
    gboolean b_running = vpn_find_active_for_profile(vpn, pb->path) != NULL;

    if (a_running != b_running)
        return a_running ? -1 : 1;

    return g_utf8_collate(pa->id, pb->id);
}

static GtkWidget *
make_profile_row(const VpnProfile *profile, gint state, gboolean is_default)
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

    if (is_default)
    {
        GtkWidget *star = gtk_image_new_from_icon_name("starred-symbolic", GTK_ICON_SIZE_MENU);
        gtk_box_pack_start(GTK_BOX(row_box), star, FALSE, FALSE, 0);
    }

    const gchar *text = vpn_state_text(state);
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
    gchar *kind = vpn_profile_kind(profile);
    gchar *tooltip = g_strdup_printf("%s (%s)%s", profile->id, kind,
                                     is_default ? "\nDefault VPN" : "");
    gtk_widget_set_tooltip_text(row, tooltip);
    g_free(tooltip);
    g_free(kind);

    gtk_widget_show_all(row);
    return row;
}

/* Looks for the VPN providers' own apps again, unless that was done a
 * moment ago (and `force` is not set). */
static void
refresh_apps(ExtrasMenuVpn *vpn, gboolean force)
{
    gint64 now = g_get_monotonic_time();

    if (!force && vpn->apps != NULL && now - vpn->apps_checked_at < APPS_MAX_AGE)
        return;

    if (vpn->apps != NULL)
        g_ptr_array_unref(vpn->apps);

    vpn->apps = extras_menu_vpn_apps_detect();
    vpn->apps_checked_at = now;
}

/* A row that opens a VPN provider's own app: its graphical app, or, when
 * only the command-line tool is installed, a terminal showing its help. */
static GtkWidget *
make_app_row(ExtrasMenuVpnApp *app)
{
    const gchar *name = extras_menu_vpn_app_get_name(app);
    gboolean cli_only = extras_menu_vpn_app_is_cli_only(app);

    GtkWidget *row_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(row_box), 6);

    GIcon *gicon = extras_menu_vpn_app_get_icon(app);
    GtkWidget *icon = gicon != NULL
                          ? gtk_image_new_from_gicon(gicon, GTK_ICON_SIZE_BUTTON)
                          : gtk_image_new_from_icon_name(cli_only ? "utilities-terminal-symbolic"
                                                                  : "network-vpn-symbolic",
                                                         GTK_ICON_SIZE_BUTTON);
    gtk_box_pack_start(GTK_BOX(row_box), icon, FALSE, FALSE, 0);

    gchar *text = g_strdup_printf(cli_only ? "Open %s CLI" : "Open %s", name);
    GtkWidget *label = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(label), 0.0);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start(GTK_BOX(row_box), label, TRUE, TRUE, 0);
    g_free(text);

    GtkWidget *row = gtk_list_box_row_new();
    gtk_container_add(GTK_CONTAINER(row), row_box);
    g_object_set_data_full(G_OBJECT(row), ROW_APP_KEY, extras_menu_vpn_app_ref(app),
                           (GDestroyNotify) extras_menu_vpn_app_unref);

    gchar *tooltip = cli_only
                         ? g_strdup_printf("Open a terminal with \"%s --help\"",
                                           extras_menu_vpn_app_get_command(app))
                         : g_strdup_printf("Open the %s app", name);
    gtk_widget_set_tooltip_text(row, tooltip);
    g_free(tooltip);

    gtk_widget_show_all(row);
    return row;
}

/* Puts a thin line above `row`, to set what follows apart from the VPN
 * connections above it. */
static void
start_section(GtkWidget *row)
{
    GtkWidget *separator = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);

    gtk_widget_show(separator);
    gtk_list_box_row_set_header(GTK_LIST_BOX_ROW(row), separator);
}

/* The last row of the list: opens the network settings to add a VPN. */
static GtkWidget *
make_add_row(void)
{
    GtkWidget *row_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(row_box), 6);

    GtkWidget *icon = gtk_image_new_from_icon_name("list-add-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_box_pack_start(GTK_BOX(row_box), icon, FALSE, FALSE, 0);

    GtkWidget *label = gtk_label_new("Add VPN\xE2\x80\xA6"); /* "Add VPN…" */
    gtk_label_set_xalign(GTK_LABEL(label), 0.0);
    gtk_box_pack_start(GTK_BOX(row_box), label, TRUE, TRUE, 0);

    GtkWidget *row = gtk_list_box_row_new();
    gtk_container_add(GTK_CONTAINER(row), row_box);
    g_object_set_data(G_OBJECT(row), ROW_ADD_KEY, GINT_TO_POINTER(1));
    gtk_widget_set_tooltip_text(row, "Add a VPN connection in the network settings");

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

    refresh_apps(vpn, FALSE);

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
        VpnActive *active = vpn_find_active_for_profile(vpn, profile->path);

        g_string_append_printf(signature, "\x1f%s\x1e%s\x1e%s\x1e%d\x1e%d", profile->path, profile->id,
                               profile->type, active != NULL ? active->state : 0,
                               vpn_profile_is_default(vpn, profile));
    }

    for (guint i = 0; i < vpn->apps->len; i++)
    {
        const ExtrasMenuVpnApp *app = g_ptr_array_index(vpn->apps, i);

        g_string_append_printf(signature, "\x1d%s\x1e%d", extras_menu_vpn_app_get_name(app),
                               extras_menu_vpn_app_is_cli_only(app));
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
                                              NULL),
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
        VpnActive *active = vpn_find_active_for_profile(vpn, profile->path);

        gtk_list_box_insert(GTK_LIST_BOX(vpn->list_box),
                            make_profile_row(profile, active != NULL ? active->state : 0,
                                             vpn_profile_is_default(vpn, profile)),
                            -1);
    }

    /* Below the connections: the providers' own apps, then "Add VPN...",
     * the first of them set apart by a line. */
    gboolean section_started = FALSE;

    for (guint i = 0; i < vpn->apps->len; i++)
    {
        GtkWidget *row = make_app_row(g_ptr_array_index(vpn->apps, i));

        if (!section_started)
            start_section(row);
        section_started = TRUE;

        gtk_list_box_insert(GTK_LIST_BOX(vpn->list_box), row, -1);
    }

    if (vpn->nm_available)
    {
        GtkWidget *row = make_add_row();

        if (!section_started)
            start_section(row);

        gtk_list_box_insert(GTK_LIST_BOX(vpn->list_box), row, -1);
    }

    g_ptr_array_free(sorted, TRUE);
}

/* Brings the pill (on/off, spinner, tooltip) and the list in line
 * with what is known. Called after anything changed. */
void
vpn_update_ui(ExtrasMenuVpn *vpn)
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
    vpn_set_toggle_active(vpn, on);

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
    vpn_set_subtitle(vpn, subtitle);
    g_free(tooltip);
    g_free(subtitle);

    /* The panel button shows a VPN icon while one is connected. */
    extras_menu_system_status_update_vpn_icon(vpn->plugin, connected > 0,
                                              (connected > 0 && shown != NULL) ? shown->id : NULL);

    rebuild_list(vpn);
}

/* Opens or closes the list and keeps the chevron pointing the right way.
 * Opening it closes the Wi-Fi and Bluetooth lists: only one is open at a
 * time. (The other direction -- opening one of those closes this one --
 * is on_other_list_toggled().) */
void
vpn_set_list_open(ExtrasMenuVpn *vpn, gboolean open)
{
    vpn->list_open = open;

    gtk_revealer_set_reveal_child(GTK_REVEALER(vpn->revealer), open);
    gtk_image_set_from_icon_name(GTK_IMAGE(vpn->chevron),
                                 open ? "pan-down-symbolic" : "pan-end-symbolic",
                                 GTK_ICON_SIZE_BUTTON);

    if (!open)
        return;

    /* A VPN app may have been installed (or removed) since the list was
     * last built. */
    refresh_apps(vpn, TRUE);
    rebuild_list(vpn);

    ExtrasMenuPlugin *plugin = vpn->plugin;

    if (vpn->network_revealer != NULL &&
        gtk_revealer_get_reveal_child(GTK_REVEALER(vpn->network_revealer)))
        extras_menu_network_ui_set_list_open(plugin, FALSE);

    if (vpn->bluetooth_revealer != NULL &&
        gtk_revealer_get_reveal_child(GTK_REVEALER(vpn->bluetooth_revealer)))
        extras_menu_bluetooth_ui_set_list_open(plugin, FALSE);
}
