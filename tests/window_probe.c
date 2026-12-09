/* Reads the viewer's window back from the X server through GDK and reports
 * what is on show in it, for tests/viewer.sh.
 *
 * Given the line file and the holds the window is expected to be showing, it
 * finds the picture inside the window and prints:
 *
 *   clock=MINUTES   the time the graph's moving marker stands at, in minutes
 *                   after midnight, or "none" if no marker can be found
 *   waits=SHARE     how much of each wait in that run is drawn where the graph
 *                   should have it: the least share over all waits, 0 to 1,
 *                   or "none" if the run has no waits
 *   late=SHARE      the same for the stripe marking each late arrival
 *
 * The clock is only right when the window is showing the holds given, since
 * the holds set the span of time across the graph. */

#include "render.h"

#include <gdk/gdkx.h>
#include <gtk/gtk.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The picture's background, as render_scene paints it. */
#define PAPER_R 246
#define PAPER_G 244
#define PAPER_B 238

/* Columns this close to the moving marker are left out of the other checks,
 * since the marker and the dots on it are drawn over everything. */
#define MARKER_REACH 8

typedef struct {
    const guchar *pixels;
    int width, height, stride, channels;
    int left, top, canvas_width, canvas_height; /* the picture within the window */
} Shot;

static void usage(void)
{
    fprintf(stderr, "Usage: window_probe WINDOW_ID LINE.json [--hold SERVICE=MINUTES]... [--save FILE.png]\n");
}

static const guchar *pixel(const Shot *shot, int x, int y)
{
    static const guchar outside[3] = { 0, 0, 0 };
    if (x < 0 || y < 0 || x >= shot->width || y >= shot->height)
        return outside;
    return shot->pixels + y * shot->stride + x * shot->channels;
}

static bool is_paper(const guchar *p)
{
    return abs(p[0] - PAPER_R) <= 1 && abs(p[1] - PAPER_G) <= 1 && abs(p[2] - PAPER_B) <= 1;
}

/* The picture is the one large block of paper colour in the window: the rows
 * and columns that are mostly that colour. */
static bool find_canvas(Shot *shot)
{
    int *rows = g_new0(int, shot->height), *cols = g_new0(int, shot->width);
    for (int y = 0; y < shot->height; y++) {
        for (int x = 0; x < shot->width; x++) {
            if (is_paper(pixel(shot, x, y))) {
                rows[y]++;
                cols[x]++;
            }
        }
    }

    int x0 = shot->width, x1 = -1, y0 = shot->height, y1 = -1;
    for (int y = 0; y < shot->height; y++) {
        if (rows[y] > shot->width / 8) {
            y0 = MIN(y0, y);
            y1 = MAX(y1, y);
        }
    }
    for (int x = 0; x < shot->width; x++) {
        if (cols[x] > shot->height / 8) {
            x0 = MIN(x0, x);
            x1 = MAX(x1, x);
        }
    }
    g_free(rows);
    g_free(cols);

    shot->left = x0;
    shot->top = y0;
    shot->canvas_width = x1 - x0 + 1;
    shot->canvas_height = y1 - y0 + 1;
    return shot->canvas_width >= 400 && shot->canvas_height >= 300;
}

/* Where a time and place on the graph fall in the window. */
static void graph_point(const Shot *shot, const Scenario *sc, double minute, double km, double *x, double *y)
{
    render_graph_point(shot->canvas_width, shot->canvas_height, sc, minute, km, x, y);
    *x += shot->left;
    *y += shot->top;
}

/* Finds the marker: the one column of the graph that is dark grey from top
 * to bottom. Returns the time it stands at, or NAN. */
static double read_clock(const Shot *shot, const Scenario *sc, double *marker_x)
{
    const Line *line = sc->line;
    int start, end;
    double x0, x1, top, bottom;

    render_view_range(sc, &start, &end);
    graph_point(shot, sc, start, line->stations[0].km, &x0, &top);
    graph_point(shot, sc, end, line->stations[line->n_stations - 1].km, &x1, &bottom);

    int first = (int)x0 - 3, last = shot->left + shot->canvas_width - 1;
    int rows = (int)bottom - (int)top - 16;
    double *dark = g_new0(double, shot->width + 4);
    int best = -1;

    for (int x = MAX(first, 0); x <= last && x < shot->width; x++) {
        for (int y = (int)top + 8; y < (int)bottom - 8; y++) {
            const guchar *p = pixel(shot, x, y);
            int hi = MAX(p[0], MAX(p[1], p[2])), lo = MIN(p[0], MIN(p[1], p[2]));
            if (hi < 215 && hi - lo < 16)
                dark[x] += 255 - hi;
        }
        if (best < 0 || dark[x] > dark[best])
            best = x;
    }

    /* The marker is a mid grey; ask for at least a third of a full column of
     * it, which no other mark on the graph comes near. */
    double clock = NAN;
    if (best >= 0 && dark[best] > rows * 100 / 3.0) {
        double sum = 0, weighted = 0;
        for (int x = MAX(best - 2, 0); x <= best + 2 && x < shot->width; x++) {
            sum += dark[x];
            weighted += dark[x] * (x + 0.5);
        }
        *marker_x = weighted / sum;
        clock = start + (*marker_x - x0) / (x1 - x0) * (end - start);
    }
    g_free(dark);
    return clock;
}

/* Share of the columns between two times, along a station's line shifted
 * down by dy pixels, whose pixel is close to the given colour. */
static double share(const Shot *shot, const Scenario *sc, double m0, double m1, double km, int dy,
                    const double rgb[3], double marker_x)
{
    double x0, x1, y;
    graph_point(shot, sc, m0, km, &x0, &y);
    graph_point(shot, sc, m1, km, &x1, &y);

    int hits = 0, columns = 0;
    for (int x = (int)ceil(x0); x <= (int)floor(x1); x++) {
        if (!isnan(marker_x) && fabs(x + 0.5 - marker_x) < MARKER_REACH)
            continue;
        const guchar *p = pixel(shot, x, (int)floor(y) + dy);
        double off = 0;
        for (int c = 0; c < 3; c++)
            off = fmax(off, fabs(p[c] - rgb[c] * 255));
        columns++;
        hits += off < 28;
    }
    return columns ? (double)hits / columns : 0;
}

static void print_share(const char *name, double least)
{
    if (isinf(least))
        printf("%s=none\n", name);
    else
        printf("%s=%.2f\n", name, least);
}

static void report(const Shot *shot, const Scenario *sc)
{
    const Line *line = sc->line;
    double marker_x = NAN;
    double clock = read_clock(shot, sc, &marker_x);

    if (isnan(clock))
        printf("clock=none\n");
    else
        printf("clock=%.2f\n", clock);

    double waits = INFINITY, late = INFINITY;
    for (int t = 0; t < line->n_services; t++) {
        const Run *run = &sc->actual->runs[t];
        double rgb[3], pale[3];
        render_train_colour(t, rgb);

        /* A waiting train's line lies flat along the station's line. */
        for (int k = 0; k < run->n_visits; k++) {
            const Visit *v = &run->visits[k];
            if (v->depart > v->ready)
                waits = fmin(waits, share(shot, sc, v->ready + 0.5, v->depart - 0.5, line->stations[v->station].km,
                                          0, rgb, marker_x));
        }

        /* A late arrival has a pale stripe of the train's colour from its
         * booked time to its real one, looked for just inside the graph. */
        int minutes;
        if (!report_lateness(sc, t, &minutes) || minutes <= 0)
            continue;
        const Visit *v = &run->visits[run->n_visits - 1];
        for (int c = 0; c < 3; c++)
            pale[c] = 1 - 0.3 * (1 - rgb[c]);
        late = fmin(late, share(shot, sc, v->arrive - minutes + 0.5, v->arrive - 1, line->stations[v->station].km,
                                v->station == 0 ? 3 : -3, pale, marker_x));
    }
    print_share("waits", waits);
    print_share("late", late);
}

int main(int argc, char **argv)
{
    const char *save = NULL;
    char err[300];

    if (argc < 3) {
        usage();
        return 2;
    }
    if (!gtk_init_check(NULL, NULL)) {
        fprintf(stderr, "window_probe: no display\n");
        return 1;
    }

    Line line;
    if (!line_load(argv[2], &line, err, sizeof err)) {
        fprintf(stderr, "window_probe: %s\n", err);
        return 1;
    }
    int *holds = g_new0(int, line.n_services);
    for (int i = 3; i < argc; i += 2) {
        if (i + 1 >= argc) {
            usage();
            return 2;
        }
        if (strcmp(argv[i], "--save") == 0) {
            save = argv[i + 1];
        } else if (strcmp(argv[i], "--hold") != 0) {
            usage();
            return 2;
        } else if (!line_apply_hold(&line, argv[i + 1], holds, err, sizeof err)) {
            fprintf(stderr, "window_probe: %s\n", err);
            return 2;
        }
    }

    GdkWindow *window = gdk_x11_window_foreign_new_for_display(gdk_display_get_default(),
                                                               (Window)strtoul(argv[1], NULL, 0));
    GdkPixbuf *grab = window ? gdk_pixbuf_get_from_window(window, 0, 0, gdk_window_get_width(window),
                                                          gdk_window_get_height(window))
                             : NULL;
    if (!grab) {
        fprintf(stderr, "window_probe: cannot read window %s\n", argv[1]);
        return 1;
    }
    if (save) {
        GError *error = NULL;
        if (!gdk_pixbuf_save(grab, save, "png", &error, NULL)) {
            fprintf(stderr, "window_probe: %s\n", error->message);
            return 1;
        }
    }

    Shot shot = {
        .pixels = gdk_pixbuf_read_pixels(grab),
        .width = gdk_pixbuf_get_width(grab),
        .height = gdk_pixbuf_get_height(grab),
        .stride = gdk_pixbuf_get_rowstride(grab),
        .channels = gdk_pixbuf_get_n_channels(grab),
    };
    if (!find_canvas(&shot)) {
        fprintf(stderr, "window_probe: no picture found in window %s\n", argv[1]);
        return 1;
    }

    Timetable plan, actual;
    simulate(&line, NULL, &plan);
    simulate(&line, holds, &actual);
    Scenario sc = { &line, holds, &plan, &actual };
    report(&shot, &sc);

    timetable_free(&plan);
    timetable_free(&actual);
    g_free(holds);
    line_free(&line);
    g_object_unref(grab);
    return 0;
}
