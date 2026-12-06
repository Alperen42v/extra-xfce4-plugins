/*
 * Connecting and disconnecting a VPN, and telling the user why an attempt
 * failed. Only one VPN is kept on at a time: connecting one switches the
 * other off. See vpn-private.h.
 */

#include "vpn/vpn-private.h"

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
        vpn_schedule_active_refresh(vpn);
    }
    else
    {
        g_dbus_error_strip_remote_error(error);
        show_failure(vpn, ctx->profile_path, error != NULL ? error->message : "Unknown error.");
        g_clear_error(&error);
    }

    vpn_update_ui(vpn);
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
    vpn_schedule_active_refresh(vpn);

    request_ctx_free(ctx);
}

void
vpn_deactivate_active(ExtrasMenuVpn *vpn, VpnActive *active)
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

void
vpn_deactivate_all(ExtrasMenuVpn *vpn)
{
    GList *actives = g_hash_table_get_values(vpn->active);

    for (GList *l = actives; l != NULL; l = l->next)
    {
        VpnActive *active = l->data;

        if (active->state != ACTIVE_STATE_DEACTIVATING)
            vpn_deactivate_active(vpn, active);
    }

    g_list_free(actives);
    vpn_update_ui(vpn);
}

/* Connects to a saved VPN, first switching off any other one that is on:
 * the pill is a single switch, so one VPN at a time. */
void
vpn_activate_profile(ExtrasMenuVpn *vpn, const gchar *profile_path)
{
    if (vpn->bus == NULL)
        return;

    GList *actives = g_hash_table_get_values(vpn->active);
    for (GList *l = actives; l != NULL; l = l->next)
    {
        VpnActive *active = l->data;

        if (g_strcmp0(active->profile_path, profile_path) != 0 &&
            active->state != ACTIVE_STATE_DEACTIVATING)
            vpn_deactivate_active(vpn, active);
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

    vpn_update_ui(vpn);
}

void
vpn_handle_active_state_changed(ExtrasMenuVpn *vpn, const gchar *path, guint32 state, guint32 reason)
{
    VpnActive *active = g_hash_table_lookup(vpn->active, path);

    if (active == NULL)
    {
        /* Not one we know of: maybe a VPN started elsewhere (nmcli, the
         * other applet), maybe just a Wi-Fi connection. Looking costs
         * little. */
        vpn_schedule_active_refresh(vpn);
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

    vpn_update_ui(vpn);
    vpn_schedule_active_refresh(vpn);
}
