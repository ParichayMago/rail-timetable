#include "render.h"

#include <math.h>
#include <stdlib.h>

#define TRACK_GAP 26.0
#define LOOP_HALF 48.0
#define TRAIN_LENGTH 46.0
#define TRAIN_HEIGHT 16.0
#define SIDE_MARGIN 110.0
#define TRACK_Y 138.0
#define GRAPH_TOP 264.0
#define TWO_PI 6.283185307179586

static const double PALETTE[][3] = {
    { 0.78, 0.22, 0.17 }, { 0.12, 0.42, 0.70 }, { 0.18, 0.54, 0.31 },
    { 0.56, 0.33, 0.68 }, { 0.82, 0.50, 0.08 }, { 0.16, 0.56, 0.58 },
};

static const double INK[3] = { 0.16, 0.17, 0.19 };
static const double FAINT[3] = { 0.47, 0.48, 0.50 };
static const double RAIL[3] = { 0.27, 0.28, 0.30 };

typedef struct {
    double x;
    double half;  /* half the length of the station's straight tracks */
    double taper; /* length of the points joining them to the single line */
} StationGeom;

typedef struct {
    const Scenario *sc;
    double minute;
    double width, height;
    StationGeom *geom;
    TrainState *state;
} Scene;

void render_train_colour(int train, double rgb[3])
{
    const double *c = PALETTE[train % (int)(sizeof PALETTE / sizeof PALETTE[0])];
    rgb[0] = c[0];
    rgb[1] = c[1];
    rgb[2] = c[2];
}

void render_view_range(const Scenario *sc, int *start, int *end)
{
    int first = sc->plan->start < sc->actual->start ? sc->plan->start : sc->actual->start;
    int last = sc->plan->end > sc->actual->end ? sc->plan->end : sc->actual->end;
    *start = first - VIEW_MARGIN_MINUTES;
    *end = last + VIEW_MARGIN_MINUTES;
}

static void set_rgb(cairo_t *cr, const double rgb[3], double alpha)
{
    cairo_set_source_rgba(cr, rgb[0], rgb[1], rgb[2], alpha);
}

static void set_font(cairo_t *cr, double size, bool bold)
{
    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL,
                           bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, size);
}

/* align: 0 puts x at the left of the text, 0.5 at its centre, 1 at its right. */
static void draw_text(cairo_t *cr, double x, double y, double align, const char *text)
{
    cairo_text_extents_t ext;
    cairo_text_extents(cr, text, &ext);
    cairo_move_to(cr, x - align * ext.x_advance, y);
    cairo_show_text(cr, text);
}

static void rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r)
{
    cairo_new_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -TWO_PI / 4, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, TWO_PI / 4);
    cairo_arc(cr, x + r, y + h - r, r, TWO_PI / 4, TWO_PI / 2);
    cairo_arc(cr, x + r, y + r, r, TWO_PI / 2, TWO_PI * 3 / 4);
    cairo_close_path(cr);
}

/* A train's colour, darkened enough to read as small text. */
static void text_colour(int train, double rgb[3])
{
    render_train_colour(train, rgb);
    for (int i = 0; i < 3; i++)
        rgb[i] *= 0.8;
}

/* A note in a train's colour on a pale patch, so it reads over whatever
 * lines pass behind it. The patch is kept between the x limits lo and hi. */
static void draw_note(cairo_t *cr, double x, double baseline, double align, double lo, double hi, int train,
                      const char *text)
{
    cairo_text_extents_t ext;
    double rgb[3];

    set_font(cr, 11.5, true);
    cairo_text_extents(cr, text, &ext);
    double left = x - align * ext.x_advance;
    left = fmax(lo + 4, fmin(left, hi - 4 - ext.x_advance));

    rounded_rect(cr, left - 4, baseline - 12, ext.x_advance + 8, 16, 3);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.86);
    cairo_fill(cr);

    text_colour(train, rgb);
    set_rgb(cr, rgb, 1);
    cairo_move_to(cr, left, baseline);
    cairo_show_text(cr, text);
}

/* True if the train stood at its k-th call longer than it wanted to. */
static bool waited(const Run *run, int k)
{
    const Visit *v = &run->visits[k];
    bool at_destination = run->finished && k == run->n_visits - 1;
    return v->depart > v->ready || (v->depart < 0 && !at_destination);
}

static void wait_text(const Visit *v, char *buf, size_t len)
{
    if (v->depart < 0)
        snprintf(buf, len, "stuck");
    else
        snprintf(buf, len, "waits %d min", v->depart - v->ready);
}

static double track_offset(const Station *st, int track)
{
    return (track - (st->tracks - 1) / 2.0) * TRACK_GAP;
}

static void layout_stations(Scene *s)
{
    const Line *line = s->sc->line;
    int n = line->n_stations;
    double km0 = line->stations[0].km;
    double span = line->stations[n - 1].km - km0;
    double left = SIDE_MARGIN, right = s->width - SIDE_MARGIN;

    for (int i = 0; i < n; i++)
        s->geom[i].x = left + (line->stations[i].km - km0) / span * (right - left);

    for (int i = 0; i < n; i++) {
        double gap = INFINITY;
        if (i > 0)
            gap = fmin(gap, s->geom[i].x - s->geom[i - 1].x);
        if (i < n - 1)
            gap = fmin(gap, s->geom[i + 1].x - s->geom[i].x);
        s->geom[i].half = fmin(LOOP_HALF, gap * 0.22);
        s->geom[i].taper = s->geom[i].half * 0.5;
    }
}

/* How far the single line stops short of a station's centre. */
static double throat(const Scene *s, int station)
{
    const StationGeom *g = &s->geom[station];
    return s->sc->line->stations[station].tracks > 1 ? g->half + g->taper : 0;
}

static void draw_buffer_stop(cairo_t *cr, double x, double y)
{
    cairo_move_to(cr, x, y - 7);
    cairo_line_to(cr, x, y + 7);
    cairo_stroke(cr);
}

static void draw_track(const Scene *s, cairo_t *cr)
{
    const Line *line = s->sc->line;
    int n = line->n_stations;

    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    for (int i = 0; i + 1 < n; i++) {
        double xa = s->geom[i].x + throat(s, i);
        double xb = s->geom[i + 1].x - throat(s, i + 1);

        /* Tint the section with the colour of the train that has it. */
        for (int t = 0; t < line->n_services; t++) {
            const TrainState *st = &s->state[t];
            if (st->phase != TRAIN_RUNNING || (st->station < st->next_station ? st->station : st->next_station) != i)
                continue;
            double rgb[3];
            render_train_colour(t, rgb);
            set_rgb(cr, rgb, 0.28);
            cairo_set_line_width(cr, 13);
            cairo_move_to(cr, xa, TRACK_Y);
            cairo_line_to(cr, xb, TRACK_Y);
            cairo_stroke(cr);
        }

        set_rgb(cr, RAIL, 1);
        cairo_set_line_width(cr, 4);
        cairo_move_to(cr, xa, TRACK_Y);
        cairo_line_to(cr, xb, TRACK_Y);
        cairo_stroke(cr);
    }

    for (int i = 0; i < n; i++) {
        const Station *st = &line->stations[i];
        const StationGeom *g = &s->geom[i];
        bool first = i == 0, last = i == n - 1;

        set_rgb(cr, RAIL, 1);
        cairo_set_line_width(cr, 4);

        for (int k = 0; k < st->tracks; k++) {
            double y = TRACK_Y + track_offset(st, k);
            if (st->tracks > 1) {
                if (!first)
                    cairo_move_to(cr, g->x - g->half - g->taper, TRACK_Y);
                else
                    cairo_move_to(cr, g->x - g->half, y);
                cairo_line_to(cr, g->x - g->half, y);
                cairo_line_to(cr, g->x + g->half, y);
                if (!last)
                    cairo_line_to(cr, g->x + g->half + g->taper, TRACK_Y);
                cairo_stroke(cr);
            } else if (first || last) {
                cairo_move_to(cr, g->x, y);
                cairo_line_to(cr, g->x + (first ? -g->half : g->half), y);
                cairo_stroke(cr);
            }
            if (first)
                draw_buffer_stop(cr, g->x - g->half, y);
            if (last)
                draw_buffer_stop(cr, g->x + g->half, y);
        }

        double reach = (st->tracks - 1) / 2.0 * TRACK_GAP;
        char detail[64];
        if (st->tracks > 1)
            snprintf(detail, sizeof detail, "%g km \u00b7 %d tracks", st->km, st->tracks);
        else
            snprintf(detail, sizeof detail, "%g km", st->km);

        set_rgb(cr, INK, 1);
        set_font(cr, 14, true);
        draw_text(cr, g->x, TRACK_Y - reach - 36, 0.5, st->name);
        set_rgb(cr, FAINT, 1);
        set_font(cr, 11.5, false);
        draw_text(cr, g->x, TRACK_Y + reach + 44, 0.5, detail);
    }
}

/* Sideways offset of a train at x that is leaving or entering `station` on
 * the track with the given offset: full on the straight, easing to nothing
 * across the points. */
static double offset_near(const StationGeom *g, double offset, double x)
{
    double d = fabs(x - g->x);
    if (d <= g->half)
        return offset;
    if (d >= g->half + g->taper)
        return 0;
    return offset * (g->half + g->taper - d) / g->taper;
}

static void train_position(const Scene *s, int train, double *x, double *y)
{
    const Line *line = s->sc->line;
    const TrainState *st = &s->state[train];
    int station = st->station >= 0 ? st->station : line->services[train].from;
    const StationGeom *g = &s->geom[station];
    double offset = track_offset(&line->stations[station], st->station >= 0 ? st->track : 0);

    if (st->phase != TRAIN_RUNNING) {
        *x = g->x;
        *y = TRACK_Y + offset;
        return;
    }

    const StationGeom *ng = &s->geom[st->next_station];
    double next_offset = track_offset(&line->stations[st->next_station], st->next_track);
    *x = g->x + (ng->x - g->x) * st->progress;
    *y = TRACK_Y + offset_near(g, offset, *x) + offset_near(ng, next_offset, *x);
}

static void draw_train(const Scene *s, cairo_t *cr, int train)
{
    const Service *sv = &s->sc->line->services[train];
    const TrainState *st = &s->state[train];
    double dir = sv->to > sv->from ? 1 : -1;
    bool in_service = st->phase != TRAIN_NOT_DUE && st->phase != TRAIN_ARRIVED;
    double half = TRAIN_LENGTH / 2, h = TRAIN_HEIGHT / 2, nose = 7;
    double x, y, rgb[3];

    train_position(s, train, &x, &y);
    render_train_colour(train, rgb);

    cairo_new_path(cr);
    cairo_move_to(cr, x - dir * half, y - h);
    cairo_line_to(cr, x + dir * (half - nose), y - h);
    cairo_line_to(cr, x + dir * half, y);
    cairo_line_to(cr, x + dir * (half - nose), y + h);
    cairo_line_to(cr, x - dir * half, y + h);
    cairo_close_path(cr);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    set_rgb(cr, rgb, in_service ? 1 : 0.4);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.9);
    cairo_set_line_width(cr, 1.5);
    cairo_stroke(cr);

    cairo_set_source_rgb(cr, 1, 1, 1);
    set_font(cr, 11, true);
    draw_text(cr, x - dir * nose / 2, y + 4, 0.5, sv->name);

    if (st->phase == TRAIN_HELD || st->phase == TRAIN_WAITING) {
        cairo_new_path(cr);
        cairo_arc(cr, x + dir * (half + 10), y, 5, 0, TWO_PI);
        cairo_set_source_rgb(cr, 0.86, 0.12, 0.10);
        cairo_fill_preserve(cr);
        set_rgb(cr, INK, 1);
        cairo_set_line_width(cr, 1.2);
        cairo_stroke(cr);
    }

    /* Say how long the wait is, on the side of the train away from the
     * other tracks. */
    if (st->phase == TRAIN_WAITING) {
        char text[32];
        bool above = y < TRACK_Y;
        wait_text(&s->sc->actual->runs[train].visits[st->visit], text, sizeof text);
        draw_note(cr, x, above ? y - h - 7 : y + h + 16, 0.5, 0, s->width, train, text);
    }
}

static double train_km(const Scene *s, int train)
{
    const Line *line = s->sc->line;
    const TrainState *st = &s->state[train];
    int station = st->station >= 0 ? st->station : line->services[train].from;
    double km = line->stations[station].km;
    if (st->phase == TRAIN_RUNNING)
        km += (line->stations[st->next_station].km - km) * st->progress;
    return km;
}

static int tick_step(int minutes)
{
    static const int steps[] = { 1, 2, 5, 10, 15, 30, 60, 120, 240 };
    for (size_t i = 0; i < sizeof steps / sizeof steps[0]; i++)
        if (minutes / steps[i] <= 12)
            return steps[i];
    return 480;
}

typedef struct {
    double left, right, top, bottom;
    int start, end;
    double km0, km_span;
} Graph;

static Graph graph_frame(double width, double height, const Scenario *sc)
{
    const Line *line = sc->line;
    int n = line->n_stations;
    Graph g = {
        .left = SIDE_MARGIN, .right = width - 44, .top = GRAPH_TOP, .bottom = height - 40,
        .km0 = line->stations[0].km, .km_span = line->stations[n - 1].km - line->stations[0].km,
    };
    render_view_range(sc, &g.start, &g.end);
    return g;
}

static double graph_x(const Graph *g, double minute)
{
    return g->left + (minute - g->start) / (g->end - g->start) * (g->right - g->left);
}

static double graph_y(const Graph *g, double km)
{
    return g->top + (km - g->km0) / g->km_span * (g->bottom - g->top);
}

void render_graph_point(double width, double height, const Scenario *sc, double minute, double km, double *x,
                        double *y)
{
    Graph g = graph_frame(width, height, sc);
    *x = graph_x(&g, minute);
    *y = graph_y(&g, km);
}

/* Traces one run; a train that never leaves a station stays on its line to
 * the edge of the graph. */
static void trace_run(cairo_t *cr, const Graph *g, const Line *line, const Run *run)
{
    for (int k = 0; k < run->n_visits; k++) {
        const Visit *v = &run->visits[k];
        double y = graph_y(g, line->stations[v->station].km);
        if (k == 0)
            cairo_move_to(cr, graph_x(g, v->arrive), y);
        else
            cairo_line_to(cr, graph_x(g, v->arrive), y);
        if (v->depart >= 0)
            cairo_line_to(cr, graph_x(g, v->depart), y);
        else if (!run->finished)
            cairo_line_to(cr, g->right, y);
    }
}

/* A broad pale stripe along a station's line, for time a train lost there. */
static void draw_band(cairo_t *cr, int train, double x0, double x1, double y)
{
    double rgb[3];
    render_train_colour(train, rgb);
    set_rgb(cr, rgb, 0.3);
    cairo_set_line_width(cr, 11);
    cairo_move_to(cr, x0, y);
    cairo_line_to(cr, x1, y);
    cairo_stroke(cr);
}

/* Notes sit inside the graph: under the top station's line, over the others. */
static double note_baseline(const Graph *g, const Line *line, int station)
{
    double y = graph_y(g, line->stations[station].km);
    return station == 0 ? y + 19 : y - 9;
}

/* Where the run ended against where it was booked to: a stripe along the
 * destination's line from the booked arrival to the real one, the minutes
 * late written over it, and the real arrival time beside its end. */
static void draw_arrival(cairo_t *cr, const Graph *g, const Scenario *sc, int train, bool stripe)
{
    const Line *line = sc->line;
    const Run *run = &sc->actual->runs[train];
    const Run *plan = &sc->plan->runs[train];
    char clock[CLOCK_LEN], late_text[32], text[48];
    int late;

    if (!run->finished)
        return;

    const Visit *v = &run->visits[run->n_visits - 1];
    double x = graph_x(g, v->arrive);
    double y = graph_y(g, line->stations[v->station].km);
    double baseline = note_baseline(g, line, v->station);
    bool is_late = report_lateness(sc, train, &late) && late > 0;
    double booked_x = is_late ? graph_x(g, plan->visits[plan->n_visits - 1].arrive) : x;

    if (stripe) {
        if (is_late)
            draw_band(cr, train, booked_x, x, y);
        return;
    }

    format_clock(v->arrive, clock);
    snprintf(late_text, sizeof late_text, "%d min late", late);

    cairo_text_extents_t ext;
    set_font(cr, 11.5, true);
    cairo_text_extents(cr, late_text, &ext);

    if (!is_late) {
        draw_note(cr, x + 9, baseline, 0, g->left, g->right, train, clock);
    } else if (x - booked_x >= ext.x_advance + 20) {
        draw_note(cr, (booked_x + x) / 2, baseline, 0.5, g->left, g->right, train, late_text);
        draw_note(cr, x + 9, baseline, 0, g->left, g->right, train, clock);
    } else {
        /* Too short a gap to write in: put both beside the arrival. */
        snprintf(text, sizeof text, "%s, %s", clock, late_text);
        draw_note(cr, x + 9, baseline, 0, g->left, g->right, train, text);
    }
}

/* The service's name on its line, halfway along its first section. */
static void draw_line_name(cairo_t *cr, const Graph *g, const Scenario *sc, int train)
{
    const Line *line = sc->line;
    const Run *run = &sc->actual->runs[train];
    const char *name = line->services[train].name;
    cairo_text_extents_t ext;
    double rgb[3];

    if (run->n_visits == 0)
        return;

    const Visit *v = &run->visits[0];
    double x = graph_x(g, v->arrive);
    double y = graph_y(g, line->stations[v->station].km);
    if (v->depart >= 0) {
        const Visit *next = &run->visits[1];
        x = (graph_x(g, v->depart) + graph_x(g, next->arrive)) / 2;
        y = (y + graph_y(g, line->stations[next->station].km)) / 2;
    }

    set_font(cr, 11, true);
    cairo_text_extents(cr, name, &ext);
    double w = ext.x_advance + 12, h = 17;
    x = fmax(g->left + w / 2 + 2, fmin(x, g->right - w / 2 - 2));
    y = fmax(g->top + h / 2 + 2, fmin(y, g->bottom - h / 2 - 2));

    render_train_colour(train, rgb);
    rounded_rect(cr, x - w / 2, y - h / 2, w, h, 4);
    set_rgb(cr, rgb, 1);
    cairo_fill_preserve(cr);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_set_line_width(cr, 1.5);
    cairo_stroke(cr);
    cairo_move_to(cr, x - ext.x_advance / 2, y + 4);
    cairo_show_text(cr, name);
}

static void draw_graph(const Scene *s, cairo_t *cr)
{
    const Scenario *sc = s->sc;
    const Line *line = sc->line;
    int n = line->n_stations;
    Graph g = graph_frame(s->width, s->height, sc);

    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_rectangle(cr, g.left, g.top, g.right - g.left, g.bottom - g.top);
    cairo_fill(cr);

    int step = tick_step(g.end - g.start);
    set_font(cr, 11.5, false);
    for (int m = (g.start + step - 1) / step * step; m <= g.end; m += step) {
        char clock[CLOCK_LEN];
        double x = graph_x(&g, m);
        format_clock(m, clock);
        cairo_set_source_rgb(cr, 0.90, 0.90, 0.88);
        cairo_set_line_width(cr, 1);
        cairo_move_to(cr, floor(x) + 0.5, g.top);
        cairo_line_to(cr, floor(x) + 0.5, g.bottom);
        cairo_stroke(cr);
        set_rgb(cr, FAINT, 1);
        draw_text(cr, x, g.bottom + 17, 0.5, clock);
    }

    for (int i = 0; i < n; i++) {
        double y = floor(graph_y(&g, line->stations[i].km)) + 0.5;
        cairo_set_source_rgb(cr, 0.70, 0.71, 0.72);
        cairo_set_line_width(cr, line->stations[i].tracks > 1 ? 3 : 1);
        cairo_move_to(cr, g.left, y);
        cairo_line_to(cr, g.right, y);
        cairo_stroke(cr);
        set_rgb(cr, INK, 1);
        set_font(cr, 12, false);
        draw_text(cr, g.left - 10, y + 4, 1, line->stations[i].name);
    }

    cairo_save(cr);
    cairo_rectangle(cr, g.left, g.top - 6, g.right - g.left, g.bottom - g.top + 12);
    cairo_clip(cr);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    /* Booked runs go down first, broader than the real ones, so each shows
     * as a dashed edge where a train ran to time and stands clear where it
     * did not. */
    for (int t = 0; t < line->n_services; t++) {
        double rgb[3];
        const double dash[] = { 7, 6 };
        render_train_colour(t, rgb);
        set_rgb(cr, rgb, 0.4);
        cairo_set_line_width(cr, 6);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
        cairo_set_dash(cr, dash, 2, 0);
        trace_run(cr, &g, line, &sc->plan->runs[t]);
        cairo_stroke(cr);
    }
    cairo_set_dash(cr, NULL, 0, 0);

    for (int t = 0; t < line->n_services; t++) {
        const Run *run = &sc->actual->runs[t];
        for (int k = 0; k < run->n_visits; k++) {
            const Visit *v = &run->visits[k];
            if (waited(run, k))
                draw_band(cr, t, graph_x(&g, v->ready), v->depart >= 0 ? graph_x(&g, v->depart) : g.right,
                          graph_y(&g, line->stations[v->station].km));
        }
        draw_arrival(cr, &g, sc, t, true);
    }

    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    for (int t = 0; t < line->n_services; t++) {
        double rgb[3];
        render_train_colour(t, rgb);
        set_rgb(cr, rgb, 1);
        cairo_set_line_width(cr, 3);
        trace_run(cr, &g, line, &sc->actual->runs[t]);
        cairo_stroke(cr);
    }

    for (int t = 0; t < line->n_services; t++) {
        const Run *run = &sc->actual->runs[t];
        for (int k = 0; k < run->n_visits; k++) {
            const Visit *v = &run->visits[k];
            char text[32];
            if (!waited(run, k))
                continue;
            double x0 = graph_x(&g, v->ready);
            double x1 = v->depart >= 0 ? graph_x(&g, v->depart) : g.right;
            wait_text(v, text, sizeof text);
            draw_note(cr, (x0 + x1) / 2, note_baseline(&g, line, v->station), 0.5, g.left, g.right, t, text);
        }
        draw_arrival(cr, &g, sc, t, false);
    }

    cairo_restore(cr);

    double now_x = graph_x(&g, s->minute);
    set_rgb(cr, INK, 0.55);
    cairo_set_line_width(cr, 1.5);
    cairo_move_to(cr, now_x, g.top - 4);
    cairo_line_to(cr, now_x, g.bottom + 4);
    cairo_stroke(cr);

    for (int t = 0; t < line->n_services; t++) {
        double rgb[3];
        render_train_colour(t, rgb);
        cairo_new_path(cr);
        cairo_arc(cr, now_x, graph_y(&g, train_km(s, t)), 5, 0, TWO_PI);
        set_rgb(cr, rgb, 1);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_set_line_width(cr, 1.5);
        cairo_stroke(cr);
    }

    /* Names go on last so the moving marker never hides which line is which. */
    for (int t = 0; t < line->n_services; t++)
        draw_line_name(cr, &g, sc, t);

    set_rgb(cr, FAINT, 1);
    set_font(cr, 11.5, false);
    draw_text(cr, g.right, g.top - 12, 1, "dashed: booked    solid: as run");
}

void render_scene(cairo_t *cr, double width, double height, const Scenario *sc, double minute)
{
    const Line *line = sc->line;
    Scene s = { .sc = sc, .minute = minute, .width = width, .height = height };
    char text[256];

    s.geom = calloc((size_t)line->n_stations, sizeof *s.geom);
    s.state = calloc((size_t)line->n_services, sizeof *s.state);
    if (!s.geom || !s.state)
        abort();

    layout_stations(&s);
    for (int t = 0; t < line->n_services; t++)
        train_state_at(sc->actual, t, minute, &s.state[t]);

    cairo_set_source_rgb(cr, 0.965, 0.957, 0.933);
    cairo_paint(cr);

    format_clock((int)floor(minute), text);
    set_rgb(cr, INK, 1);
    set_font(cr, 30, true);
    draw_text(cr, 24, 46, 0, text);

    report_holds(sc, text, sizeof text);
    set_rgb(cr, FAINT, 1);
    set_font(cr, 12.5, false);
    draw_text(cr, width - 24, 40, 1, text);

    draw_track(&s, cr);
    for (int t = 0; t < line->n_services; t++)
        draw_train(&s, cr, t);
    draw_graph(&s, cr);

    free(s.geom);
    free(s.state);
}
