#include "render.h"

#include <gtk/gtk.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SNAPSHOT_WIDTH 960
#define SNAPSHOT_HEIGHT 540

static const double SPEEDS[] = { 0.5, 1, 2, 5 }; /* timetable minutes per second */
#define DEFAULT_SPEED 1

typedef struct {
    Line line;
    int *holds;
    Timetable plan, actual;
    Scenario sc;

    int view_start, view_end;
    double now; /* timetable minute on show */
    bool playing;
    double speed;
    gint64 last_frame;

    GtkWidget *window;
    GtkWidget *area;
    GtkWidget *play;
    GtkWidget *scrubber;
    GtkWidget *first_hold;
    GtkWidget **status;
    GtkWidget *outcome;
    bool syncing; /* set while the code, not the user, moves the scrubber */
} App;

static void usage(FILE *out)
{
    fprintf(out,
            "Usage: railview LINE.json [--hold SERVICE=MINUTES]... [--at HH:MM]\n"
            "                [--paused] [--snapshot FILE.png]\n"
            "\n"
            "Shows the trains in LINE.json running along the single track.\n"
            "\n"
            "  --hold SERVICE=MINUTES  start with a service held at its origin\n"
            "  --at HH:MM              open paused at this time\n"
            "  --paused                open paused at the start\n"
            "  --snapshot FILE.png     write the picture to a file instead of opening\n"
            "                          a window\n");
}

static void resimulate(App *app)
{
    timetable_free(&app->actual);
    simulate(&app->line, app->holds, &app->actual);
    app->sc = (Scenario){ &app->line, app->holds, &app->plan, &app->actual };
    render_view_range(&app->sc, &app->view_start, &app->view_end);
}

static void show_time(App *app, double minute)
{
    app->now = CLAMP(minute, app->view_start, app->view_end);

    app->syncing = true;
    gtk_range_set_value(GTK_RANGE(app->scrubber), app->now);
    app->syncing = false;

    for (int i = 0; i < app->line.n_services; i++) {
        char text[160];
        report_status(&app->sc, i, app->now, text, sizeof text);
        if (strcmp(text, gtk_label_get_text(GTK_LABEL(app->status[i]))) != 0)
            gtk_label_set_text(GTK_LABEL(app->status[i]), text);
    }
    gtk_widget_queue_draw(app->area);
}

static void set_playing(App *app, bool playing)
{
    app->playing = playing;
    app->last_frame = 0;
    gtk_button_set_label(GTK_BUTTON(app->play), playing ? "_Pause" : "_Play");
}

/* Refreshes everything that depends on the holds rather than on the clock. */
static void show_scenario(App *app)
{
    char text[2048], holds[256], title[320];

    report_outcome(&app->sc, text, sizeof text);
    gtk_label_set_text(GTK_LABEL(app->outcome), text);

    report_holds(&app->sc, holds, sizeof holds);
    snprintf(title, sizeof title, "Rail timetable \u2014 %s", holds);
    gtk_window_set_title(GTK_WINDOW(app->window), title);

    app->syncing = true;
    gtk_range_set_range(GTK_RANGE(app->scrubber), app->view_start, app->view_end);
    app->syncing = false;
}

static gboolean on_tick(GtkWidget *widget, GdkFrameClock *clock, gpointer data)
{
    App *app = data;
    gint64 frame = gdk_frame_clock_get_frame_time(clock);
    (void)widget;

    if (app->playing) {
        /* Cap the step so a stalled frame does not skip the action. */
        double seconds = app->last_frame ? fmin((frame - app->last_frame) / 1e6, 0.25) : 0;
        double minute = app->now + seconds * app->speed;
        if (minute >= app->view_end)
            set_playing(app, false);
        show_time(app, minute);
    }
    app->last_frame = app->playing ? frame : 0;
    return G_SOURCE_CONTINUE;
}

static gboolean on_draw(GtkWidget *widget, cairo_t *cr, gpointer data)
{
    App *app = data;
    render_scene(cr, gtk_widget_get_allocated_width(widget), gtk_widget_get_allocated_height(widget),
                 &app->sc, app->now);
    return FALSE;
}

static void on_play(GtkButton *button, gpointer data)
{
    App *app = data;
    (void)button;
    if (!app->playing && app->now >= app->view_end)
        show_time(app, app->view_start);
    set_playing(app, !app->playing);
}

static void on_restart(GtkButton *button, gpointer data)
{
    App *app = data;
    (void)button;
    show_time(app, app->view_start);
    set_playing(app, true);
}

static void on_speed(GtkComboBox *combo, gpointer data)
{
    App *app = data;
    int choice = gtk_combo_box_get_active(combo);
    if (choice >= 0)
        app->speed = SPEEDS[choice];
}

static void on_scrub(GtkRange *range, gpointer data)
{
    App *app = data;
    if (!app->syncing)
        show_time(app, gtk_range_get_value(range));
}

/* A changed hold rewrites the whole run, so start it again from the top. */
static void on_hold(GtkSpinButton *spin, gpointer data)
{
    App *app = data;
    int service = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(spin), "service"));
    int minutes = gtk_spin_button_get_value_as_int(spin);

    if (minutes == app->holds[service])
        return;
    app->holds[service] = minutes;
    resimulate(app);
    show_scenario(app);
    show_time(app, app->view_start);
}

static gboolean on_key(GtkWidget *window, GdkEventKey *event, gpointer data)
{
    (void)data;
    if ((event->state & GDK_CONTROL_MASK) && (event->keyval == GDK_KEY_q || event->keyval == GDK_KEY_w)) {
        gtk_widget_destroy(window);
        return TRUE;
    }
    return FALSE;
}

static GtkWidget *left_label(const char *text)
{
    GtkWidget *label = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    return label;
}

static GtkWidget *build_services(App *app)
{
    const Line *line = &app->line;
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 14);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);

    app->status = g_new0(GtkWidget *, line->n_services);

    for (int i = 0; i < line->n_services; i++) {
        const Service *sv = &line->services[i];
        const char *from = line->stations[sv->from].name;
        char clock[CLOCK_LEN], text[256], tip[256];
        double rgb[3];
        int col = 0;

        render_train_colour(i, rgb);
        char *name = g_markup_printf_escaped("<span foreground=\"#%02x%02x%02x\">\u25cf</span> <b>%s</b>",
                                             (int)(rgb[0] * 255), (int)(rgb[1] * 255), (int)(rgb[2] * 255),
                                             sv->name);
        GtkWidget *name_label = left_label(NULL);
        gtk_label_set_markup(GTK_LABEL(name_label), name);
        g_free(name);
        gtk_grid_attach(GTK_GRID(grid), name_label, col++, i, 1, 1);

        format_clock(sv->departure, clock);
        snprintf(text, sizeof text, "%s from %s to %s", clock, from, line->stations[sv->to].name);
        gtk_grid_attach(GTK_GRID(grid), left_label(text), col++, i, 1, 1);

        GtkWidget *hold_label = left_label("Hold");
        gtk_widget_set_margin_start(hold_label, 12);
        gtk_grid_attach(GTK_GRID(grid), hold_label, col++, i, 1, 1);

        GtkWidget *spin = gtk_spin_button_new_with_range(0, MAX_HOLD_MINUTES, 1);
        gtk_spin_button_set_numeric(GTK_SPIN_BUTTON(spin), TRUE);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), app->holds[i]);
        gtk_entry_set_width_chars(GTK_ENTRY(spin), 4);
        snprintf(tip, sizeof tip, "Minutes to keep %s at %s after %s", sv->name, from, clock);
        gtk_widget_set_tooltip_text(spin, tip);
        g_object_set_data(G_OBJECT(spin), "service", GINT_TO_POINTER(i));
        g_signal_connect(spin, "value-changed", G_CALLBACK(on_hold), app);
        gtk_grid_attach(GTK_GRID(grid), spin, col++, i, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), left_label("min"), col++, i, 1, 1);
        if (i == 0)
            app->first_hold = spin;

        app->status[i] = left_label("");
        gtk_widget_set_hexpand(app->status[i], TRUE);
        gtk_widget_set_margin_start(app->status[i], 12);
        gtk_grid_attach(GTK_GRID(grid), app->status[i], col++, i, 1, 1);
    }
    return grid;
}

static void build_window(App *app)
{
    app->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_default_size(GTK_WINDOW(app->window), 980, 780);
    g_signal_connect(app->window, "destroy", G_CALLBACK(gtk_main_quit), NULL);
    g_signal_connect(app->window, "key-press-event", G_CALLBACK(on_key), NULL);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(box), 12);
    gtk_container_add(GTK_CONTAINER(app->window), box);

    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(box), bar, FALSE, FALSE, 0);

    app->play = gtk_button_new_with_mnemonic("_Play");
    gtk_widget_set_size_request(app->play, 84, -1);
    g_signal_connect(app->play, "clicked", G_CALLBACK(on_play), app);
    gtk_box_pack_start(GTK_BOX(bar), app->play, FALSE, FALSE, 0);

    GtkWidget *restart = gtk_button_new_with_mnemonic("_Restart");
    g_signal_connect(restart, "clicked", G_CALLBACK(on_restart), app);
    gtk_box_pack_start(GTK_BOX(bar), restart, FALSE, FALSE, 0);

    app->scrubber = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 1, 1);
    gtk_scale_set_draw_value(GTK_SCALE(app->scrubber), FALSE);
    gtk_widget_set_tooltip_text(app->scrubber, "Time");
    g_signal_connect(app->scrubber, "value-changed", G_CALLBACK(on_scrub), app);
    gtk_box_pack_start(GTK_BOX(bar), app->scrubber, TRUE, TRUE, 8);

    gtk_box_pack_start(GTK_BOX(bar), gtk_label_new("Speed"), FALSE, FALSE, 0);
    GtkWidget *speed = gtk_combo_box_text_new();
    for (size_t i = 0; i < G_N_ELEMENTS(SPEEDS); i++) {
        char text[32];
        snprintf(text, sizeof text, "%g min/s", SPEEDS[i]);
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(speed), text);
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(speed), DEFAULT_SPEED);
    g_signal_connect(speed, "changed", G_CALLBACK(on_speed), app);
    gtk_box_pack_start(GTK_BOX(bar), speed, FALSE, FALSE, 0);

    app->area = gtk_drawing_area_new();
    gtk_widget_set_size_request(app->area, 720, 440);
    g_signal_connect(app->area, "draw", G_CALLBACK(on_draw), app);
    gtk_widget_add_tick_callback(app->area, on_tick, app, NULL);
    gtk_box_pack_start(GTK_BOX(box), app->area, TRUE, TRUE, 0);

    gtk_box_pack_start(GTK_BOX(box), build_services(app), FALSE, FALSE, 0);

    app->outcome = left_label("");
    gtk_label_set_line_wrap(GTK_LABEL(app->outcome), TRUE);
    gtk_label_set_selectable(GTK_LABEL(app->outcome), TRUE);
    gtk_box_pack_start(GTK_BOX(box), app->outcome, FALSE, FALSE, 0);
}

static int write_snapshot(const App *app, const char *path)
{
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, SNAPSHOT_WIDTH, SNAPSHOT_HEIGHT);
    cairo_t *cr = cairo_create(surface);
    render_scene(cr, SNAPSHOT_WIDTH, SNAPSHOT_HEIGHT, &app->sc, app->now);
    cairo_destroy(cr);

    cairo_status_t status = cairo_surface_write_to_png(surface, path);
    cairo_surface_destroy(surface);
    if (status != CAIRO_STATUS_SUCCESS) {
        fprintf(stderr, "railview: %s: %s\n", path, cairo_status_to_string(status));
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    const char *path = NULL, *snapshot = NULL, *at = NULL;
    const char **hold_specs = calloc((size_t)argc, sizeof *hold_specs);
    int n_hold_specs = 0;
    bool paused = false;
    char err[300];

    if (!hold_specs)
        abort();

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        const char **value = strcmp(arg, "--snapshot") == 0 ? &snapshot : strcmp(arg, "--at") == 0 ? &at : NULL;

        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            usage(stdout);
            return 0;
        }
        if (value || strcmp(arg, "--hold") == 0) {
            if (++i >= argc) {
                usage(stderr);
                return 2;
            }
            if (value)
                *value = argv[i];
            else
                hold_specs[n_hold_specs++] = argv[i];
        } else if (strcmp(arg, "--paused") == 0) {
            paused = true;
        } else if (arg[0] == '-' || path) {
            usage(stderr);
            return 2;
        } else {
            path = arg;
        }
    }
    if (!path) {
        usage(stderr);
        return 2;
    }

    App app = { .speed = SPEEDS[DEFAULT_SPEED] };
    if (!line_load(path, &app.line, err, sizeof err)) {
        fprintf(stderr, "railview: %s\n", err);
        return 1;
    }

    app.holds = calloc((size_t)app.line.n_services, sizeof *app.holds);
    if (!app.holds)
        abort();
    for (int i = 0; i < n_hold_specs; i++) {
        if (!line_apply_hold(&app.line, hold_specs[i], app.holds, err, sizeof err)) {
            fprintf(stderr, "railview: %s\n", err);
            return 2;
        }
    }
    free(hold_specs);

    simulate(&app.line, NULL, &app.plan);
    resimulate(&app);

    int at_minute = app.view_start;
    if (at && !parse_clock(at, &at_minute)) {
        fprintf(stderr, "railview: --at needs a time like 08:16, got \"%s\"\n", at);
        return 2;
    }

    int status = 0;
    if (snapshot) {
        app.now = CLAMP(at_minute, app.view_start, app.view_end);
        status = write_snapshot(&app, snapshot);
    } else if (!gtk_init_check(NULL, NULL)) {
        fprintf(stderr, "railview: no display to open a window on; use --snapshot FILE.png for a picture\n");
        status = 1;
    } else {
        build_window(&app);
        show_scenario(&app);
        show_time(&app, at_minute);
        set_playing(&app, !paused && !at);
        gtk_widget_show_all(app.window);
        /* Holding a train is what the window is for, so start typing there. */
        gtk_widget_grab_focus(app.first_hold);
        gtk_main();
        g_free(app.status);
    }

    timetable_free(&app.plan);
    timetable_free(&app.actual);
    free(app.holds);
    line_free(&app.line);
    return status;
}
