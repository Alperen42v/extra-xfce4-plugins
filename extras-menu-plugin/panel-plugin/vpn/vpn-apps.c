/*
 * VPN apps installed on the system. See vpn-apps.h.
 */

#include "vpn/vpn-apps.h"

#include <gtk/gtk.h>
#include <string.h>

/* --- the providers that are looked for -------------------------------------
 *
 * name         what the list shows
 * name_matches lower-case pieces of an installed application's name
 * id_matches   lower-case pieces of its .desktop file name (this is what
 *              catches Flatpak ids such as "com.protonvpn.www.desktop")
 * cli_command  the command-line tool, or NULL if there is none
 *
 * An application matches when any of its name pieces is in its name or any
 * of its id pieces in its file name. Keep the pieces specific: "mullvad
 * vpn", not "mullvad", or the Mullvad Browser would match too. */
typedef struct
{
    const gchar *name;
    const gchar *name_matches[4];
    const gchar *id_matches[4];
    const gchar *cli_command;
} KnownVpn;

static const KnownVpn known_vpns[] = {
    { "Proton VPN",              { "proton vpn", "protonvpn", NULL }, { "protonvpn", NULL },                           "protonvpn" },
    { "Mullvad VPN",             { "mullvad vpn", NULL },             { "mullvad-vpn", NULL },                         "mullvad" },
    { "NordVPN",                 { "nordvpn", NULL },                 { "nordvpn", NULL },                             "nordvpn" },
    { "ExpressVPN",              { "expressvpn", NULL },              { "expressvpn", NULL },                          "expressvpnctl" },
    { "Surfshark",               { "surfshark", NULL },               { "surfshark", NULL },                           NULL },
    { "Private Internet Access", { "private internet access", NULL }, { "piavpn", "private-internet-access", NULL },   "piactl" },
    { "Windscribe",              { "windscribe", NULL },              { "windscribe", NULL },                          "windscribe-cli" },
    { "IVPN",                    { "ivpn", NULL },                    { "ivpn", NULL },                                "ivpn" },
    { "CyberGhost",              { "cyberghost", NULL },              { "cyberghost", NULL },                          "cyberghostvpn" },
};

/* --- the app ------------------------------------------------------------------ */

struct _ExtrasMenuVpnApp
{
    gint ref_count;
    const KnownVpn *known;  /* a row of the table above */
    GAppInfo *info;         /* the graphical app; NULL = command-line tool only */
};

ExtrasMenuVpnApp *
extras_menu_vpn_app_ref(ExtrasMenuVpnApp *app)
{
    g_atomic_int_inc(&app->ref_count);
    return app;
}

void
extras_menu_vpn_app_unref(ExtrasMenuVpnApp *app)
{
    if (!g_atomic_int_dec_and_test(&app->ref_count))
        return;

    g_clear_object(&app->info);
    g_free(app);
}

const gchar *
extras_menu_vpn_app_get_name(const ExtrasMenuVpnApp *app)
{
    return app->known->name;
}

gboolean
extras_menu_vpn_app_is_cli_only(const ExtrasMenuVpnApp *app)
{
    return app->info == NULL;
}

const gchar *
extras_menu_vpn_app_get_command(const ExtrasMenuVpnApp *app)
{
    return app->known->cli_command;
}

GIcon *
extras_menu_vpn_app_get_icon(const ExtrasMenuVpnApp *app)
{
    return app->info != NULL ? g_app_info_get_icon(app->info) : NULL;
}

/* --- finding them --------------------------------------------------------------- */

static gboolean
matches_any(const gchar *text, const gchar *const *pieces)
{
    for (guint i = 0; pieces[i] != NULL; i++)
    {
        if (strstr(text, pieces[i]) != NULL)
            return TRUE;
    }

    return FALSE;
}

/* The installed graphical app of this provider, or NULL. Not a new reference. */
static GAppInfo *
find_installed_app(const KnownVpn *known, GList *installed)
{
    GAppInfo *found = NULL;

    for (GList *l = installed; l != NULL && found == NULL; l = l->next)
    {
        GAppInfo *info = l->data;

        if (!g_app_info_should_show(info))
            continue;

        const gchar *name = g_app_info_get_name(info);
        const gchar *id = g_app_info_get_id(info);
        gchar *name_lower = g_utf8_strdown(name != NULL ? name : "", -1);
        gchar *id_lower = g_ascii_strdown(id != NULL ? id : "", -1);

        if (matches_any(name_lower, known->name_matches) || matches_any(id_lower, known->id_matches))
            found = info;

        g_free(name_lower);
        g_free(id_lower);
    }

    return found;
}

GPtrArray *
extras_menu_vpn_apps_detect(void)
{
    GPtrArray *found = g_ptr_array_new_with_free_func((GDestroyNotify) extras_menu_vpn_app_unref);
    GList *installed = g_app_info_get_all();

    for (guint i = 0; i < G_N_ELEMENTS(known_vpns); i++)
    {
        const KnownVpn *known = &known_vpns[i];
        GAppInfo *gui = find_installed_app(known, installed);
        gchar *cli_path = known->cli_command != NULL ? g_find_program_in_path(known->cli_command) : NULL;

        if (gui != NULL || cli_path != NULL)
        {
            ExtrasMenuVpnApp *app = g_new0(ExtrasMenuVpnApp, 1);

            app->ref_count = 1;
            app->known = known;
            app->info = gui != NULL ? g_object_ref(gui) : NULL;
            g_ptr_array_add(found, app);
        }

        g_free(cli_path);
    }

    g_list_free_full(installed, g_object_unref);
    return found;
}

/* --- opening them ----------------------------------------------------------------- */

/* A terminal emulator and what has to come between its name and the command
 * it should run: they don't agree on that ("-e", "-x", "--", nothing...). */
typedef struct
{
    const gchar *program;
    const gchar *run_flags[3];
} Terminal;

/* In the order they are tried when $TERMINAL doesn't name one. This is an
 * Xfce plugin, so Xfce's own comes first. */
static const Terminal terminals[] = {
    { "xfce4-terminal", { "-x", NULL } },
    { "gnome-terminal", { "--", NULL } },
    { "mate-terminal",  { "-x", NULL } },
    { "konsole",        { "-e", NULL } },
    { "lxterminal",     { "-e", NULL } },
    { "qterminal",      { "-e", NULL } },
    { "terminator",     { "-x", NULL } },
    { "alacritty",      { "-e", NULL } },
    { "kitty",          { NULL } },
    { "foot",           { NULL } },
    { "wezterm",        { "start", "--", NULL } },
    { "urxvt",          { "-e", NULL } },
    { "xterm",          { "-e", NULL } },
};

/* What $TERMINAL names, if it is a program we can't tell the flags of. */
static const Terminal unknown_terminal = { NULL, { "-e", NULL } };

/* The terminal to use, and its full path in `path` (free with g_free());
 * NULL if there is none. A $TERMINAL that is a single program name wins. */
static const Terminal *
find_terminal(gchar **path)
{
    const gchar *env = g_getenv("TERMINAL");

    if (env != NULL && env[0] != '\0' && strchr(env, ' ') == NULL)
    {
        gchar *found = g_find_program_in_path(env);

        if (found != NULL)
        {
            gchar *base = g_path_get_basename(found);
            const Terminal *terminal = &unknown_terminal;

            for (guint i = 0; i < G_N_ELEMENTS(terminals); i++)
            {
                if (g_strcmp0(terminals[i].program, base) == 0)
                    terminal = &terminals[i];
            }

            g_free(base);
            *path = found;
            return terminal;
        }
    }

    for (guint i = 0; i < G_N_ELEMENTS(terminals); i++)
    {
        gchar *found = g_find_program_in_path(terminals[i].program);

        if (found != NULL)
        {
            *path = found;
            return &terminals[i];
        }
    }

    return NULL;
}

/* Opens a terminal that shows the tool's help and then stays open as the
 * user's shell. */
static gboolean
launch_in_terminal(const gchar *command, GError **error)
{
    gchar *terminal_path = NULL;
    const Terminal *terminal = find_terminal(&terminal_path);

    if (terminal == NULL)
    {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                    "No terminal emulator was found (tried xfce4-terminal, gnome-terminal, "
                    "konsole, xterm, ...).");
        return FALSE;
    }

    /* The command comes from the table, never from the user. */
    gchar *script = g_strdup_printf("%s --help; exec \"${SHELL:-sh}\"", command);
    GPtrArray *argv = g_ptr_array_new();

    g_ptr_array_add(argv, terminal_path);
    for (guint i = 0; terminal->run_flags[i] != NULL; i++)
        g_ptr_array_add(argv, (gpointer) terminal->run_flags[i]);
    g_ptr_array_add(argv, (gpointer) "sh");
    g_ptr_array_add(argv, (gpointer) "-c");
    g_ptr_array_add(argv, script);
    g_ptr_array_add(argv, NULL);

    gboolean ok = g_spawn_async(g_get_home_dir(), (gchar **) argv->pdata, NULL,
                                G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                                NULL, NULL, NULL, error);

    g_ptr_array_free(argv, TRUE);
    g_free(script);
    g_free(terminal_path);
    return ok;
}

gboolean
extras_menu_vpn_app_launch(ExtrasMenuVpnApp *app, GError **error)
{
    if (app->info == NULL)
        return launch_in_terminal(app->known->cli_command, error);

    /* The launch context carries what the desktop needs to show the
     * "starting..." feedback and to put the new window in front. */
    GdkDisplay *display = gdk_display_get_default();
    GdkAppLaunchContext *context = display != NULL ? gdk_display_get_app_launch_context(display) : NULL;

    gboolean ok = g_app_info_launch(app->info, NULL, G_APP_LAUNCH_CONTEXT(context), error);

    g_clear_object(&context);
    return ok;
}
