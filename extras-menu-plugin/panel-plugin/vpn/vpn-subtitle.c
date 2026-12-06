/*
 * The small line under the pill's "VPN" ("Connected via ..."), which runs
 * sideways when it is longer than the room it has. See vpn-private.h.
 */

#include "vpn/vpn-private.h"

/* The line under the pill's "VPN" ("Connected via ...") runs sideways when
 * it is longer than the room it has: it waits at the start, slides until
 * the end shows, waits again, slides back, and so on. */
#define MARQUEE_SPEED 40.0   /* pixels per second */
#define MARQUEE_PAUSE 1.8    /* seconds it waits at each end */

/* The line is a little see-through, so it reads as secondary to "VPN". */
#define SUBTITLE_OPACITY 0.8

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
void
vpn_set_subtitle(ExtrasMenuVpn *vpn, const gchar *text)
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
void
vpn_build_subtitle(ExtrasMenuVpn *vpn)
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

    /* The line stays hidden until vpn_set_subtitle() has something to say;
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
