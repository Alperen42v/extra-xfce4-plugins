/*
 * The saved VPN connections: reading them from NetworkManager (and reading
 * them again when they change), what they look like once read, and the VPN
 * the user marked as default. See vpn-private.h.
 */

#include "vpn/vpn-private.h"
#include <glib/gstdio.h>

/* Where the user's default VPN is remembered: a small key file next to
 * the panel's own settings. The VPN is identified by its UUID, which
 * stays the same when it is renamed (the D-Bus path would not). */
#define DEFAULT_CONFIG_GROUP "VPN"
#define DEFAULT_CONFIG_KEY   "DefaultUuid"

gboolean
vpn_is_vpn_type(const gchar *type)
{
    return g_strcmp0(type, "vpn") == 0 || g_strcmp0(type, "wireguard") == 0;
}

void
vpn_profile_free(gpointer data)
{
    VpnProfile *profile = data;

    g_free(profile->path);
    g_free(profile->id);
    g_free(profile->uuid);
    g_free(profile->type);
    g_free(profile->service);
    g_free(profile->server);
    g_free(profile);
}

/* A readable name for the kind of VPN, for the row's tooltip. */
gchar *
vpn_profile_kind(const VpnProfile *profile)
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

static gchar *
default_config_path(void)
{
    return g_build_filename(g_get_user_config_dir(), "xfce4", "panel", "extras-menu-vpn.conf", NULL);
}

/* The saved default VPN's UUID, or NULL if none was chosen. */
gchar *
vpn_default_load(void)
{
    gchar *path = default_config_path();
    GKeyFile *file = g_key_file_new();
    gchar *uuid = NULL;

    if (g_key_file_load_from_file(file, path, G_KEY_FILE_NONE, NULL))
        uuid = g_key_file_get_string(file, DEFAULT_CONFIG_GROUP, DEFAULT_CONFIG_KEY, NULL);

    if (uuid != NULL && uuid[0] == '\0')
        g_clear_pointer(&uuid, g_free);

    g_key_file_free(file);
    g_free(path);
    return uuid;
}

/* Saves the default VPN's UUID; NULL clears it. */
static void
default_save(const gchar *uuid)
{
    gchar *path = default_config_path();
    gchar *directory = g_path_get_dirname(path);
    GKeyFile *file = g_key_file_new();

    /* Keep whatever else the file may hold. */
    g_key_file_load_from_file(file, path, G_KEY_FILE_NONE, NULL);
    g_key_file_set_string(file, DEFAULT_CONFIG_GROUP, DEFAULT_CONFIG_KEY, uuid != NULL ? uuid : "");

    g_mkdir_with_parents(directory, 0700);
    if (!g_key_file_save_to_file(file, path, NULL))
        g_warning("extras-menu: couldn't save the default VPN to %s", path);

    g_key_file_free(file);
    g_free(directory);
    g_free(path);
}

gboolean
vpn_profile_is_default(const ExtrasMenuVpn *vpn, const VpnProfile *profile)
{
    return vpn->default_uuid != NULL && profile->uuid != NULL &&
           strcmp(vpn->default_uuid, profile->uuid) == 0;
}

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

/* Where a VPN connects to, from its settings: the "remote"/"gateway"/...
 * entry of a NetworkManager VPN plugin (every plugin names it differently),
 * or the endpoints of a WireGuard connection's peers. NULL if unknown. */
static gchar *
server_from_settings(GVariant *settings, const gchar *type)
{
    if (g_strcmp0(type, "wireguard") == 0)
    {
        GVariant *wireguard = g_variant_lookup_value(settings, "wireguard", G_VARIANT_TYPE("a{sv}"));
        if (wireguard == NULL)
            return NULL;

        GString *endpoints = g_string_new(NULL);
        GVariant *peers = g_variant_lookup_value(wireguard, "peers", G_VARIANT_TYPE("aa{sv}"));

        if (peers != NULL)
        {
            GVariantIter iter;
            GVariant *peer;

            g_variant_iter_init(&iter, peers);
            while ((peer = g_variant_iter_next_value(&iter)) != NULL)
            {
                const gchar *endpoint = NULL;

                if (g_variant_lookup(peer, "endpoint", "&s", &endpoint) && endpoint != NULL &&
                    endpoint[0] != '\0')
                {
                    if (endpoints->len > 0)
                        g_string_append(endpoints, ", ");
                    g_string_append(endpoints, endpoint);
                }
                g_variant_unref(peer);
            }
            g_variant_unref(peers);
        }

        g_variant_unref(wireguard);
        return g_string_free(endpoints, endpoints->len == 0);
    }

    GVariant *vpn_section = g_variant_lookup_value(settings, "vpn", G_VARIANT_TYPE("a{sv}"));
    if (vpn_section == NULL)
        return NULL;

    gchar *server = NULL;
    GVariant *data = g_variant_lookup_value(vpn_section, "data", G_VARIANT_TYPE("a{ss}"));

    if (data != NULL)
    {
        static const gchar *const keys[] = { "remote", "gateway", "IPSec gateway", "address", "server", NULL };

        for (guint i = 0; keys[i] != NULL && server == NULL; i++)
        {
            const gchar *value = NULL;

            if (g_variant_lookup(data, keys[i], "&s", &value) && value != NULL && value[0] != '\0')
                server = g_strdup(value);
        }
        g_variant_unref(data);
    }

    g_variant_unref(vpn_section);
    return server;
}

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
    const gchar *uuid = NULL;
    guint64 timestamp = 0;

    g_variant_lookup(connection, "type", "&s", &type);
    g_variant_lookup(connection, "id", "&s", &id);
    g_variant_lookup(connection, "uuid", "&s", &uuid);
    g_variant_lookup(connection, "timestamp", "t", &timestamp);

    VpnProfile *profile = NULL;

    if (vpn_is_vpn_type(type))
    {
        profile = g_new0(VpnProfile, 1);
        profile->path = g_strdup(path);
        profile->id = g_strdup(id != NULL ? id : "VPN");
        profile->uuid = g_strdup(uuid);
        profile->type = g_strdup(type);
        profile->server = server_from_settings(settings, type);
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
        vpn_update_ui(fetch->vpn);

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
            vpn_update_ui(vpn);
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
            vpn_update_ui(vpn);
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

void
vpn_fetch_profiles(ExtrasMenuVpn *vpn)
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
    vpn_fetch_profiles(vpn);
    return G_SOURCE_REMOVE;
}

void
vpn_schedule_profile_refresh(ExtrasMenuVpn *vpn)
{
    if (vpn->profile_refresh_source == 0)
    {
        vpn->profile_refresh_source =
            g_timeout_add(PROFILE_REFRESH_DELAY_MS, on_profile_refresh_timeout, vpn);
    }
}

/* The VPN the main button connects: the one the user marked as default,
 * else the only one there is, else the one used most recently. NULL when
 * there is none or no way to tell. */
const VpnProfile *
vpn_pick_default_profile(ExtrasMenuVpn *vpn)
{
    const VpnProfile *best = NULL;
    GHashTableIter iter;
    gpointer value;

    g_hash_table_iter_init(&iter, vpn->profiles);
    while (g_hash_table_iter_next(&iter, NULL, &value))
    {
        if (vpn_profile_is_default(vpn, value))
            return value;
    }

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

/* Makes `profile` the default VPN (what the main button connects), or
 * clears the choice when it is NULL. */
void
vpn_set_default_profile(ExtrasMenuVpn *vpn, const VpnProfile *profile)
{
    g_free(vpn->default_uuid);
    vpn->default_uuid = (profile != NULL && profile->uuid != NULL) ? g_strdup(profile->uuid) : NULL;
    default_save(vpn->default_uuid);

    vpn_update_ui(vpn); /* the list marks the default */
}
