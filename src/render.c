#include "render.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define TRACK_GAP 26.0
#define LOOP_HALF 48.0
#define TRAIN_LENGTH 46.0
#define TRAIN_HEIGHT 16.0
#define SIDE_MARGIN 110.0
#define TRACK_Y 138.0
#define GRAPH_TOP 264.0
#define TWO_PI 6.283185307179586
#define NOTE_LEN 200
#define NOTE_PITCH 14.0
/* Blank graph kept to the right of the last minute on show, so that there is
 * room to write beside the last arrival. */
#define GRAPH_OVERRUN 48.0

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

typedef struct {
    double x, y, w, h;
} Box;

/* Copies the first line of a note into `line` and returns the rest of the
 * note, or NULL after its last line. */
static const char *next_line(const char *text, char line[NOTE_LEN])
{
    size_t n = strcspn(text, "\n");
    snprintf(line, NOTE_LEN, "%.*s", (int)n, text);
    return text[n] ? text + n + 1 : NULL;
}

/* The patch a note would take up, kept between the x limits lo and hi. A
 * note runs to a new line at each '\n'; baseline is that of its last line,
 * and align is as for draw_text. */
static Box note_box(cairo_t *cr, double x, double baseline, double align, double lo, double hi, const char *text)
{
    char line[NOTE_LEN];
    double width = 0;
    int lines = 0;

    set_font(cr, 11.5, true);
    while (text) {
        cairo_text_extents_t ext;
        text = next_line(text, line);
        cairo_text_extents(cr, line, &ext);
        width = fmax(width, ext.x_advance);
        lines++;
    }

    double left = x - align * width;
    double above = NOTE_PITCH * (lines - 1);
    left = fmax(lo + 4, fmin(left, hi - 4 - width));
    return (Box){ left - 4, baseline - 12 - above, width + 8, 16 + above };
}

/* A note in a train's colour on a pale patch, so it reads over whatever
 * lines pass behind it. */
static Box draw_note(cairo_t *cr, double x, double baseline, double align, double lo, double hi, int train,
                     const char *text)
{
    Box box = note_box(cr, x, baseline, align, lo, hi, text);
    char line[NOTE_LEN];
    double rgb[3];

    rounded_rect(cr, box.x, box.y, box.w, box.h, 3);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.86);
    cairo_fill(cr);

    text_colour(train, rgb);
    set_rgb(cr, rgb, 1);
    for (double y = box.y + 12; text; y += NOTE_PITCH) {
        text = next_line(text, line);
        cairo_move_to(cr, box.x + 4, y);
        cairo_show_text(cr, line);
    }
    return box;
}

/* True if the train stood at its k-th call longer than it wanted to. */
static bool waited(const Run *run, int k)
{
    const Visit *v = &run->visits[k];
    bool at_destination = run->finished && k == run->n_visits - 1;
    return v->depart > v->ready || (v->depart < 0 && !at_destination);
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

void render_track_point(double width, const Scenario *sc, int station, int track, double *x, double *y)
{
    Scene s = { .sc = sc, .width = width };
    s.geom = calloc((size_t)sc->line->n_stations, sizeof *s.geom);
    if (!s.geom)
        abort();
    layout_stations(&s);
    *x = s.geom[station].x;
    *y = TRACK_Y + track_offset(&sc->line->stations[station], track);
    free(s.geom);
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

    /* Say what the wait is for and what it costs, on the side of the train
     * away from the other tracks. */
    if (st->phase == TRAIN_WAITING) {
        char text[NOTE_LEN];
        bool above = y < TRACK_Y;
        report_wait(s->sc, train, st->visit, text, sizeof text);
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
    double (*paths)[4]; /* each straight stretch of each booked and real run: x, y, x, y */
    int n_paths;
    Box *notes;         /* patches taken by the notes written so far */
    int n_notes;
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
    return g->left + (minute - g->start) / (g->end - g->start) * (g->right - GRAPH_OVERRUN - g->left);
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

/* The corners of a run's path across the graph, at most two per call; a
 * train that never leaves a station stays on its line to the edge. */
static int run_corners(const Graph *g, const Line *line, const Run *run, double (*at)[2])
{
    int n = 0;
    for (int k = 0; k < run->n_visits; k++) {
        const Visit *v = &run->visits[k];
        double y = graph_y(g, line->stations[v->station].km);
        at[n][0] = graph_x(g, v->arrive);
        at[n++][1] = y;
        if (v->depart < 0 && run->finished)
            continue;
        at[n][0] = v->depart >= 0 ? graph_x(g, v->depart) : g->right;
        at[n++][1] = y;
    }
    return n;
}

static void trace_run(cairo_t *cr, const Graph *g, const Line *line, const Run *run)
{
    double (*at)[2] = malloc(sizeof *at * 2 * (size_t)(run->n_visits + 1));
    if (!at)
        abort();
    int n = run_corners(g, line, run, at);
    for (int i = 0; i < n; i++) {
        if (i == 0)
            cairo_move_to(cr, at[i][0], at[i][1]);
        else
            cairo_line_to(cr, at[i][0], at[i][1]);
    }
    free(at);
}

/* Length of the part of the line from (ax, ay) to (bx, by) that is in the box. */
static double length_inside(const Box *box, double ax, double ay, double bx, double by)
{
    double dx = bx - ax, dy = by - ay, enter = 0, leave = 1;
    double step[4] = { -dx, dx, -dy, dy };
    double room[4] = { ax - box->x, box->x + box->w - ax, ay - box->y, box->y + box->h - ay };

    for (int i = 0; i < 4; i++) {
        if (step[i] == 0) {
            if (room[i] < 0)
                return 0;
        } else if (step[i] < 0) {
            enter = fmax(enter, room[i] / step[i]);
        } else {
            leave = fmin(leave, room[i] / step[i]);
        }
    }
    return leave > enter ? (leave - enter) * hypot(dx, dy) : 0;
}

/* How much a note in this box would hide: the length of booked and real
 * path under it, and far more for any of an earlier note. */
static double hidden_by(const Graph *g, const Box *box)
{
    /* The runs are drawn with some breadth, so a patch must miss their
     * centre lines by a little to leave them whole. */
    const Box wide = { box->x - 4, box->y - 4, box->w + 8, box->h + 8 };
    double hidden = 0;

    for (int i = 0; i < g->n_paths; i++)
        hidden += length_inside(&wide, g->paths[i][0], g->paths[i][1], g->paths[i][2], g->paths[i][3]);

    for (int i = 0; i < g->n_notes; i++) {
        const Box *other = &g->notes[i];
        double w = fmin(box->x + box->w, other->x + other->w) - fmax(box->x, other->x);
        double h = fmin(box->y + box->h, other->y + other->h) - fmax(box->y, other->y);
        if (w > 0 && h > 0)
            hidden += w * h;
    }
    return hidden;
}

/* A place a note could go: draw_text's x and align, and the baseline of the
 * note's last line. */
typedef struct {
    double x, baseline, align;
} Spot;

/* The spot where the note would hide least, and how much that is. A small
 * charge for coming later in the list keeps the note at the first spot
 * unless moving it gains something. */
static Spot least_hiding(cairo_t *cr, const Graph *g, const char *text, const Spot *spots, int n, double *hidden)
{
    int best = 0;
    *hidden = INFINITY;
    for (int i = 0; i < n; i++) {
        Box box = note_box(cr, spots[i].x, spots[i].baseline, spots[i].align, g->left, g->right, text);
        double h = hidden_by(g, &box) + 3 * i;
        if (h < *hidden) {
            *hidden = h;
            best = i;
        }
    }
    return spots[best];
}

static void draw_note_at(cairo_t *cr, Graph *g, Spot spot, int train, const char *text)
{
    g->notes[g->n_notes++] = draw_note(cr, spot.x, spot.baseline, spot.align, g->left, g->right, train, text);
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
 * late written by it, and the real arrival time beside its end. */
static void draw_arrival(cairo_t *cr, Graph *g, const Scenario *sc, int train, bool stripe)
{
    const Line *line = sc->line;
    const Run *run = &sc->actual->runs[train];
    const Run *plan = &sc->plan->runs[train];
    char clock[CLOCK_LEN], late_text[32], both[48];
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

    const Spot beside = { x + 9, baseline, 0 };
    format_clock(v->arrive, clock);
    if (!is_late) {
        draw_note_at(cr, g, beside, train, clock);
        return;
    }

    /* The delay goes over the middle of the stripe if the train's own line
     * leaves room there, else towards its booked end. When the stripe is
     * too short for either, delay and time go together beside the arrival. */
    const Spot over[] = { { (booked_x + x) / 2, baseline, 0.5 }, { booked_x, baseline, 0 }, { booked_x - 6, baseline, 1 } };
    double apart, clock_hides, together;
    snprintf(late_text, sizeof late_text, "%d min late", late);
    snprintf(both, sizeof both, "%s, %s", clock, late_text);

    Spot over_stripe = least_hiding(cr, g, late_text, over, 3, &apart);
    least_hiding(cr, g, clock, &beside, 1, &clock_hides);
    least_hiding(cr, g, both, &beside, 1, &together);

    if (together < apart + clock_hides) {
        draw_note_at(cr, g, beside, train, both);
    } else {
        draw_note_at(cr, g, over_stripe, train, late_text);
        draw_note_at(cr, g, beside, train, clock);
    }
}

/* Writes what a wait is for and what it costs by its stripe, which runs from
 * x0 to x1 along the station's line.
 *
 * The note is longer than most waits and the lines of both trains meet
 * around the stripe, so there is seldom room right over it. The note is
 * tried all along the station's line, above and below, whole and broken in
 * two after the trains' names, and goes where it hides least of the runs;
 * between equals, nearest the stripe and on one line. */
static void draw_wait_note(cairo_t *cr, Graph *g, const Scenario *sc, int train, int visit, double x0, double x1)
{
    const Line *line = sc->line;
    int station = sc->actual->runs[train].visits[visit].station;
    double y = graph_y(g, line->stations[station].km);
    double middle = (x0 + x1) / 2;
    char whole[NOTE_LEN], broken[NOTE_LEN];

    report_wait(sc, train, visit, whole, sizeof whole);
    snprintf(broken, sizeof broken, "%s", whole);
    char *colon = strstr(broken, ": ");
    if (colon)
        colon[1] = '\n';

    const char *best_text = whole;
    Spot best = { middle, station > 0 ? y - 9 : y + 19, 0.5 };
    double least = INFINITY;

    for (int lines = 1; lines <= (colon ? 2 : 1); lines++) {
        const char *text = lines == 1 ? whole : broken;
        for (int below = 0; below <= 1; below++) {
            if (below ? station == line->n_stations - 1 : station == 0)
                continue;
            double baseline = below ? y + 19 + NOTE_PITCH * (lines - 1) : y - 9;
            double width = note_box(cr, g->left, baseline, 0, g->left, g->right, text).w - 8;

            for (double left = g->left + 4; left + width <= g->right - 4; left += 4) {
                Spot spot = { left, baseline, 0 };
                Box box = note_box(cr, left, baseline, 0, g->left, g->right, text);
                double cost = 2 * hidden_by(g, &box) + 0.1 * fabs(left + width / 2 - middle) + 6 * (lines - 1) + below;
                if (cost < least) {
                    least = cost;
                    best = spot;
                    best_text = text;
                }
            }
        }
    }
    draw_note_at(cr, g, best, train, best_text);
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
    for (int m = (g.start + step - 1) / step * step; graph_x(&g, m) <= g.right; m += step) {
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

    /* Notes keep clear of the runs and of each other. Every run has at most
     * two stretches per call; every train can be late in, and can wait at
     * each of its calls. */
    g.paths = calloc((size_t)line->n_services * 4 * (size_t)(n + 1), sizeof *g.paths);
    g.notes = calloc((size_t)line->n_services * (size_t)(n + 2), sizeof *g.notes);
    double (*at)[2] = calloc(2 * (size_t)(n + 1), sizeof *at);
    if (!g.paths || !g.notes || !at)
        abort();
    for (int t = 0; t < line->n_services; t++) {
        const Run *runs[] = { &sc->plan->runs[t], &sc->actual->runs[t] };
        for (int r = 0; r < 2; r++) {
            int corners = run_corners(&g, line, runs[r], at);
            for (int i = 0; i + 1 < corners; i++, g.n_paths++) {
                double *path = g.paths[g.n_paths];
                path[0] = at[i][0];
                path[1] = at[i][1];
                path[2] = at[i + 1][0];
                path[3] = at[i + 1][1];
            }
        }
    }
    free(at);

    for (int t = 0; t < line->n_services; t++)
        draw_arrival(cr, &g, sc, t, false);
    for (int t = 0; t < line->n_services; t++) {
        const Run *run = &sc->actual->runs[t];
        for (int k = 0; k < run->n_visits; k++) {
            const Visit *v = &run->visits[k];
            if (waited(run, k))
                draw_wait_note(cr, &g, sc, t, k, graph_x(&g, v->ready),
                               v->depart >= 0 ? graph_x(&g, v->depart) : g.right);
        }
    }
    free(g.notes);
    free(g.paths);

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
