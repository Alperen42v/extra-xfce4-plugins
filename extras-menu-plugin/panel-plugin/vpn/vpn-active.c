/*
 * The running VPN connections: which VPNs NetworkManager has up, is
 * bringing up or is taking down, read from its active connections (and
 * read again when they change). See vpn-private.h.
 */

#include "vpn/vpn-private.h"

void
vpn_active_free(gpointer data)
{
    VpnActive *active = data;

    g_free(active->path);
    g_free(active->profile_path);
    g_free(active);
}

const gchar *
vpn_state_text(gint state)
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

VpnActive *
vpn_find_active_for_profile(ExtrasMenuVpn *vpn, const gchar *profile_path)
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

        vpn_update_ui(vpn);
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

        if (vpn_is_vpn_type(type) && profile_path != NULL)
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
            vpn_update_ui(vpn);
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
            vpn_update_ui(vpn);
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

void
vpn_fetch_active(ExtrasMenuVpn *vpn)
{
    if (vpn->bus == NULL)
        return;

    ActiveFetch *fetch = g_new0(ActiveFetch, 1);
    fetch->vpn = vpn;
    fetch->generation = ++vpn->active_generation;
    fetch->found = g_ptr_array_new_with_free_func(vpn_active_free);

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
    vpn_fetch_active(vpn);
    return G_SOURCE_REMOVE;
}

void
vpn_schedule_active_refresh(ExtrasMenuVpn *vpn)
{
    if (vpn->active_refresh_source == 0)
    {
        vpn->active_refresh_source =
            g_timeout_add(ACTIVE_REFRESH_DELAY_MS, on_active_refresh_timeout, vpn);
    }
}
