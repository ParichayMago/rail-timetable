/* Renders the picture off screen and looks at the pixels of the graph. */

#include "render.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIDTH 960
#define HEIGHT 540

/* How far a pixel must lean towards a train's colour to count as tinted by
 * it at all, and to count as its full-strength ink. Booked paths and the
 * stripes for lost time are pale; real runs, name tags and notes are not. */
#define PALE 25
#define FULL 100

static int failures;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                          \
        }                                                                        \
    } while (0)

#define AT(h, m) ((h) * 60 + (m))

enum { A1, W2 };
enum { ALDER_KM = 0, MILL_LOOP_KM = 6, WEST_END_KM = 12 };

typedef struct {
    Line line;
    int holds[2];
    Timetable plan, actual;
    Scenario sc;
    cairo_surface_t *surface;
} Picture;

static void picture_draw(Picture *p, double minute)
{
    cairo_t *cr = cairo_create(p->surface);
    render_scene(cr, WIDTH, HEIGHT, &p->sc, minute);
    cairo_destroy(cr);
    cairo_surface_flush(p->surface);
}

static void picture_open(Picture *p, int hold_a1, int hold_w2)
{
    char err[300];
    if (!line_load("fixtures/line.json", &p->line, err, sizeof err)) {
        fprintf(stderr, "%s\n", err);
        exit(1);
    }
    p->holds[A1] = hold_a1;
    p->holds[W2] = hold_w2;
    simulate(&p->line, NULL, &p->plan);
    simulate(&p->line, p->holds, &p->actual);
    p->sc = (Scenario){ &p->line, p->holds, &p->plan, &p->actual };

    /* Drawn for the first minute on show, which keeps the moving time
     * marker at the left edge, clear of everything checked on the graph. */
    int start, end;
    render_view_range(&p->sc, &start, &end);
    p->surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, WIDTH, HEIGHT);
    picture_draw(p, start);
}

static void picture_close(Picture *p)
{
    cairo_surface_destroy(p->surface);
    timetable_free(&p->plan);
    timetable_free(&p->actual);
    line_free(&p->line);
}

/* How strongly the pixel leans towards the train's colour: red for A1, blue
 * for W2. White, grey and the other train's colour all come out near or
 * below zero. */
static int tint(const Picture *p, int train, int x, int y)
{
    if (x < 0 || y < 0 || x >= WIDTH || y >= HEIGHT)
        return 0;

    uint32_t pixel;
    memcpy(&pixel, cairo_image_surface_get_data(p->surface) + y * cairo_image_surface_get_stride(p->surface) + x * 4,
           sizeof pixel);
    int r = (pixel >> 16) & 0xFF, g = (pixel >> 8) & 0xFF, b = pixel & 0xFF;
    return train == A1 ? r - (g > b ? g : b) : b - r;
}

/* Where a time and place fall on the graph; floor() of each gives the pixel. */
static void spot(const Picture *p, double minute, double km, double *x, double *y)
{
    render_graph_point(WIDTH, HEIGHT, &p->sc, minute, km, x, y);
}

/* Walks the straight line between two (minute, km) points, shifted down the
 * picture by dy pixels, and returns the share of steps whose pixel has a
 * tint of at least lo and below hi. */
static double share(const Picture *p, int train, double m0, double km0, double m1, double km1, int dy, int lo,
                    int hi)
{
    double x0, y0, x1, y1;
    spot(p, m0, km0, &x0, &y0);
    spot(p, m1, km1, &x1, &y1);

    int steps = (int)(x1 - x0), hits = 0;
    for (int i = 0; i <= steps; i++) {
        double f = steps ? (double)i / steps : 0;
        int t = tint(p, train, (int)floor(x0 + (x1 - x0) * f), (int)floor(y0 + (y1 - y0) * f) + dy);
        hits += t >= lo && t < hi;
    }
    return (double)hits / (steps + 1);
}

/* Number of full-strength pixels of the train's colour in a box whose
 * corner is offset from a (minute, km) point. */
static int ink(const Picture *p, int train, double minute, double km, int dx, int dy, int w, int h)
{
    double x, y;
    spot(p, minute, km, &x, &y);

    int count = 0;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++)
            count += tint(p, train, (int)floor(x) + dx + i, (int)floor(y) + dy + j) >= FULL;
    return count;
}

static double distance_to_stretch(double x, double y, double ax, double ay, double bx, double by)
{
    double dx = bx - ax, dy = by - ay;
    double along = dx || dy ? ((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy) : 0;
    along = fmax(0, fmin(1, along));
    return hypot(x - (ax + along * dx), y - (ay + along * dy));
}

/* Number of full-strength pixels of the train's colour within 40 pixels
 * above or below a station's line that are not part of the train's own run:
 * the lettering of whatever is written by that station about it. */
static int lettering(const Picture *p, int train, double km)
{
    const Run *run = &p->actual.runs[train];
    int start, end, count = 0;
    double left, row;

    render_view_range(&p->sc, &start, &end);
    spot(p, start, km, &left, &row);

    for (int y = (int)row - 40; y <= (int)row + 40; y++) {
        for (int x = (int)left; x < WIDTH; x++) {
            if (tint(p, train, x, y) < FULL)
                continue;
            bool on_run = false;
            for (int k = 0; k < run->n_visits && !on_run; k++) {
                const Visit *v = &run->visits[k];
                double ax, ay, bx, by, cx, cy;
                spot(p, v->arrive, p->line.stations[v->station].km, &ax, &ay);
                if (v->depart < 0) {
                    on_run = distance_to_stretch(x, y, ax, ay, ax, ay) < 6;
                    continue;
                }
                spot(p, v->depart, p->line.stations[v->station].km, &bx, &by);
                spot(p, run->visits[k + 1].arrive, p->line.stations[run->visits[k + 1].station].km, &cx, &cy);
                on_run = distance_to_stretch(x, y, ax, ay, bx, by) < 6 || distance_to_stretch(x, y, bx, by, cx, cy) < 6;
            }
            count += !on_run;
        }
    }
    return count;
}

/* Dashes cover a bit over half the line, so a dashed stretch is one that is
 * neither mostly blank nor nearly all drawn. */
static bool dashed(double covered)
{
    return covered > 0.25 && covered < 0.85;
}

static void test_booked_path_keeps_to_the_timetable_when_a1_is_held(void)
{
    Picture p;
    picture_open(&p, 6, 0);

    /* The booking itself: away at 08:10 and straight through the loop. */
    const Run *booked = &p.plan.runs[A1];
    CHECK(booked->visits[0].depart == AT(8, 10));
    CHECK(booked->visits[1].arrive == AT(8, 16) && booked->visits[1].depart == AT(8, 16));
    CHECK(booked->visits[2].arrive == AT(8, 22));

    /* It is drawn dashed and pale along those times, both sides of the loop,
     * and nowhere as a full-strength line. */
    CHECK(dashed(share(&p, A1, AT(8, 10) + 0.5, 0.5, AT(8, 15) + 0.5, 5.5, 0, PALE, FULL)));
    CHECK(dashed(share(&p, A1, AT(8, 16) + 0.5, 6.5, AT(8, 21) + 0.5, 11.5, 0, PALE, FULL)));
    CHECK(share(&p, A1, AT(8, 10) + 0.5, 0.5, AT(8, 15) + 0.5, 5.5, 0, FULL, 256) == 0);
    CHECK(share(&p, A1, AT(8, 16) + 0.5, 6.5, AT(8, 21) + 0.5, 11.5, 0, FULL, 256) == 0);

    /* It does not dwell at the loop: nothing of A1's lies along Mill Loop
     * between its booked passing time and the real train getting there. */
    for (int dy = -4; dy <= 4; dy++)
        CHECK(share(&p, A1, AT(8, 17), MILL_LOOP_KM, AT(8, 21), MILL_LOOP_KM, dy, PALE, 256) == 0);

    /* W2 was booked on from the loop at 08:16, while the real W2 stands. */
    CHECK(dashed(share(&p, W2, AT(8, 16) + 0.5, 5.5, AT(8, 18) + 0.3, 3.7, 0, PALE, FULL)));
    CHECK(dashed(share(&p, W2, AT(8, 19) + 0.7, 2.3, AT(8, 21) + 0.5, 0.5, 0, PALE, FULL)));

    picture_close(&p);
}

static void test_real_run_parts_from_the_booking_at_the_hold(void)
{
    Picture p;
    picture_open(&p, 6, 0);

    /* A1 stands at Alder for the hold, then runs six minutes behind its
     * booking all the way to West End. The first section is checked either
     * side of the name tag, whose lettering is white. */
    CHECK(share(&p, A1, AT(8, 10) + 0.5, ALDER_KM, AT(8, 15) + 0.5, ALDER_KM, 0, FULL, 256) == 1);
    CHECK(share(&p, A1, AT(8, 16) + 0.5, 0.5, AT(8, 18) + 0.5, 2.5, 0, FULL, 256) == 1);
    CHECK(share(&p, A1, AT(8, 19) + 0.5, 3.5, AT(8, 21) + 0.5, 5.5, 0, FULL, 256) == 1);
    CHECK(share(&p, A1, AT(8, 22) + 0.5, 6.5, AT(8, 27) + 0.5, 11.5, 0, FULL, 256) == 1);

    /* W2 runs to time as far as the loop, stands there, then follows late. */
    CHECK(share(&p, W2, AT(8, 10) + 0.5, 11.5, AT(8, 12) + 0.5, 9.5, 0, FULL, 256) == 1);
    CHECK(share(&p, W2, AT(8, 13) + 0.5, 8.5, AT(8, 15) + 0.5, 6.5, 0, FULL, 256) == 1);
    CHECK(share(&p, W2, AT(8, 16) + 0.5, MILL_LOOP_KM, AT(8, 21) + 0.5, MILL_LOOP_KM, 0, FULL, 256) == 1);
    CHECK(share(&p, W2, AT(8, 22) + 0.5, 5.5, AT(8, 27) + 0.5, 0.5, 0, FULL, 256) == 1);

    picture_close(&p);
}

static void test_lateness_is_marked_at_each_destination(void)
{
    Picture p;
    picture_open(&p, 6, 0);

    /* A pale stripe along the destination's line spans booked arrival to
     * real arrival: 08:22 to 08:28, at West End for A1 and Alder for W2. */
    CHECK(share(&p, A1, AT(8, 22) + 0.5, WEST_END_KM, AT(8, 27), WEST_END_KM, -3, PALE, FULL) == 1);
    CHECK(share(&p, W2, AT(8, 22) + 0.5, ALDER_KM, AT(8, 27), ALDER_KM, 3, PALE, FULL) == 1);
    CHECK(share(&p, A1, AT(8, 17), WEST_END_KM, AT(8, 21), WEST_END_KM, -3, PALE, 256) == 0);

    /* "6 min late" is written over the middle of each stripe, and the real
     * arrival time just past its end. */
    CHECK(ink(&p, A1, AT(8, 25), WEST_END_KM, -40, -21, 80, 14) > 60);
    CHECK(ink(&p, A1, AT(8, 28), WEST_END_KM, 6, -21, 48, 14) > 40);
    CHECK(ink(&p, W2, AT(8, 25), ALDER_KM, -40, 8, 80, 14) > 60);
    CHECK(ink(&p, W2, AT(8, 28), ALDER_KM, 6, 8, 48, 14) > 40);

    picture_close(&p);
}

static void test_wait_is_marked_at_the_loop(void)
{
    Picture p;
    picture_open(&p, 6, 0);

    /* A pale stripe either side of W2's line for the six minutes it stands. */
    CHECK(share(&p, W2, AT(8, 16) + 0.5, MILL_LOOP_KM, AT(8, 21) + 0.5, MILL_LOOP_KM, -4, PALE, FULL) == 1);
    CHECK(share(&p, W2, AT(8, 16) + 0.5, MILL_LOOP_KM, AT(8, 21) + 0.5, MILL_LOOP_KM, 4, PALE, FULL) == 1);

    picture_close(&p);
}

/* Checks one straight stretch of a run, from (m0, km0) to (m1, km1), a
 * little in from each end where other lines join it: all of it at full
 * strength for a real run, or dashes showing along it for a booked one. */
static bool stretch_shows(const Picture *p, int train, bool booked, double m0, double km0, double m1, double km1)
{
    double trim = fmin(0.4, (m1 - m0) / 4) / (m1 - m0);
    double a = m0 + (m1 - m0) * trim, b = m1 - (m1 - m0) * trim;
    double ka = km0 + (km1 - km0) * trim, kb = km1 - (km1 - km0) * trim;

    if (booked)
        return share(p, train, a, ka, b, kb, 0, PALE, 256) > 0.45;
    return share(p, train, a, ka, b, kb, 0, FULL, 256) == 1;
}

/* True if nothing is written over the train's run: its real one, or the
 * one it was booked. */
static bool run_shows(const Picture *p, int train, bool booked)
{
    const Run *run = booked ? &p->plan.runs[train] : &p->actual.runs[train];
    bool shows = true;

    for (int k = 0; k + 1 < run->n_visits; k++) {
        const Visit *v = &run->visits[k], *next = &run->visits[k + 1];
        double km = p->line.stations[v->station].km, next_km = p->line.stations[next->station].km;
        double mid = (v->depart + next->arrive) / 2.0, mid_km = (km + next_km) / 2;
        double step = 0.5 / (next->arrive - v->depart);

        if (v->depart > v->arrive)
            shows &= stretch_shows(p, train, booked, v->arrive, km, v->depart, km);

        if (k > 0 || booked) {
            shows &= stretch_shows(p, train, booked, v->depart, km, next->arrive, next_km);
        } else {
            /* The name tag, with its white lettering, sits on the middle of
             * the first section of a real run. */
            shows &= stretch_shows(p, train, booked, v->depart, km, mid - 0.5, mid_km - (next_km - km) * step);
            shows &= stretch_shows(p, train, booked, mid + 0.5, mid_km + (next_km - km) * step, next->arrive, next_km);
        }
    }
    return shows;
}

/* The note about the wait is much longer than a short wait is wide, and both
 * trains' lines meet around it. Whatever the holds, it is written by the loop
 * in W2's colour and covers no part of either train's real or booked line. */
static void test_wait_note_on_the_graph_covers_neither_line(void)
{
    static const int holds[][2] = {
        { 3, 0 }, { 6, 0 }, { 20, 5 }, { 1, 0 }, { 2, 0 }, { 7, 0 }, { 9, 0 }, { 14, 0 }, { 20, 0 }, { 12, 3 }, { 30, 9 },
    };

    for (size_t i = 0; i < sizeof holds / sizeof holds[0]; i++) {
        int before = failures;
        Picture p;
        picture_open(&p, holds[i][A1], holds[i][W2]);

        CHECK(lettering(&p, W2, MILL_LOOP_KM) > 500);
        CHECK(lettering(&p, A1, MILL_LOOP_KM) == 0);
        CHECK(run_shows(&p, A1, false));
        CHECK(run_shows(&p, W2, false));
        CHECK(run_shows(&p, A1, true));
        CHECK(run_shows(&p, W2, true));

        if (failures > before)
            fprintf(stderr, "  (with A1 held %d min and W2 held %d min)\n", holds[i][A1], holds[i][W2]);
        picture_close(&p);
    }
}

static bool rail(const Picture *p, int x, int y)
{
    uint32_t pixel;
    memcpy(&pixel, cairo_image_surface_get_data(p->surface) + y * cairo_image_surface_get_stride(p->surface) + x * 4,
           sizeof pixel);
    return ((pixel >> 16) & 0xFF) < 120 && ((pixel >> 8) & 0xFF) < 120 && (pixel & 0xFF) < 120;
}

/* True if the track shows as bare rail all the way between two points. */
static bool rails_show(const Picture *p, double x0, double x1, double y)
{
    for (int x = (int)x0; x <= (int)x1; x++)
        if (!rail(p, x, (int)floor(y)))
            return false;
    return true;
}

/* Full-strength pixels of W2's colour in the strip just below its train. */
static int lettering_below_train(const Picture *p, double x, double y)
{
    int count = 0;
    for (int j = (int)y + 10; j <= (int)y + 30; j++)
        for (int i = (int)x - 240; i <= (int)x + 240; i++)
            count += tint(p, W2, i, j) >= FULL;
    return count;
}

/* While W2 stands at the loop the same note is written under it on the track
 * diagram. It is far wider than the loop, and leaves both loop tracks and
 * the single line either side in view. */
static void test_wait_note_beside_the_train_covers_neither_track(void)
{
    static const struct {
        int hold_a1, hold_w2, minute;
    } cases[] = { { 3, 0, AT(8, 17) }, { 6, 0, AT(8, 19) }, { 20, 5, AT(8, 25) } };
    enum { ALDER, MILL_LOOP };

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        int before = failures;
        double x, own, other, single, unused;
        TrainState a1, w2;
        Picture p;

        picture_open(&p, cases[i].hold_a1, cases[i].hold_w2);
        picture_draw(&p, cases[i].minute);
        train_state_at(&p.actual, A1, cases[i].minute, &a1);
        train_state_at(&p.actual, W2, cases[i].minute, &w2);
        CHECK(w2.phase == TRAIN_WAITING && w2.station == MILL_LOOP && w2.track == 1);

        render_track_point(WIDTH, &p.sc, MILL_LOOP, w2.track, &x, &own);
        render_track_point(WIDTH, &p.sc, MILL_LOOP, 0, &unused, &other);
        render_track_point(WIDTH, &p.sc, ALDER, 0, &unused, &single);

        CHECK(lettering_below_train(&p, x, own) > 500);

        /* The other loop track from end to end; W2's own behind the train;
         * the single line beyond the loop towards West End, and towards
         * Alder too when A1 is not out on it. */
        CHECK(rails_show(&p, x - 46, x + 46, other));
        CHECK(rails_show(&p, x + 28, x + 46, own));
        CHECK(rails_show(&p, x + 80, x + 240, single));
        if (a1.phase == TRAIN_HELD)
            CHECK(rails_show(&p, x - 240, x - 80, single));

        if (failures > before)
            fprintf(stderr, "  (with A1 held %d min and W2 held %d min)\n", cases[i].hold_a1, cases[i].hold_w2);
        picture_close(&p);
    }

    /* With no holds the trains pass at the loop and nothing is written. */
    Picture p;
    double x, y;
    picture_open(&p, 0, 0);
    picture_draw(&p, AT(8, 16));
    render_track_point(WIDTH, &p.sc, MILL_LOOP, 1, &x, &y);
    CHECK(lettering_below_train(&p, x, y) == 0);
    picture_close(&p);
}

static void test_lines_carry_their_service_names(void)
{
    Picture p;
    double x, y;
    picture_open(&p, 6, 0);

    /* A tag sits halfway along each train's first section. A bare line
     * crosses only one of the two corners looked at; a tag fills both. */
    spot(&p, AT(8, 19), 3, &x, &y);
    CHECK(tint(&p, A1, (int)floor(x) - 11, (int)floor(y) - 6) >= FULL);
    CHECK(tint(&p, A1, (int)floor(x) - 11, (int)floor(y) + 6) >= FULL);
    spot(&p, AT(8, 13), 9, &x, &y);
    CHECK(tint(&p, W2, (int)floor(x) - 11, (int)floor(y) - 6) >= FULL);
    CHECK(tint(&p, W2, (int)floor(x) - 11, (int)floor(y) + 6) >= FULL);

    picture_close(&p);
}

static void test_booked_path_shows_beside_a_run_on_time(void)
{
    Picture p;
    picture_open(&p, 0, 0);

    /* With no holds the real run covers the booking, which is drawn broader
     * so that its dashes still show along both edges. */
    CHECK(share(&p, A1, AT(8, 16) + 0.5, 6.5, AT(8, 21) + 0.5, 11.5, 0, FULL, 256) == 1);
    CHECK(dashed(share(&p, A1, AT(8, 16) + 0.5, 6.5, AT(8, 21) + 0.5, 11.5, 3, PALE, FULL)));
    CHECK(dashed(share(&p, A1, AT(8, 16) + 0.5, 6.5, AT(8, 21) + 0.5, 11.5, -3, PALE, FULL)));
    CHECK(share(&p, W2, AT(8, 16) + 0.5, 5.5, AT(8, 21) + 0.5, 0.5, 0, FULL, 256) == 1);
    CHECK(dashed(share(&p, W2, AT(8, 16) + 0.5, 5.5, AT(8, 21) + 0.5, 0.5, 3, PALE, FULL)));

    /* Nobody waits and nobody is late, so nothing is striped or noted. */
    CHECK(lettering(&p, W2, MILL_LOOP_KM) == 0);
    CHECK(share(&p, W2, AT(8, 17), MILL_LOOP_KM, AT(8, 21), MILL_LOOP_KM, -4, PALE, 256) == 0);
    CHECK(share(&p, A1, AT(8, 17), WEST_END_KM, AT(8, 21), WEST_END_KM, -3, PALE, 256) == 0);

    picture_close(&p);
}

int main(void)
{
    test_booked_path_keeps_to_the_timetable_when_a1_is_held();
    test_real_run_parts_from_the_booking_at_the_hold();
    test_lateness_is_marked_at_each_destination();
    test_wait_is_marked_at_the_loop();
    test_wait_note_on_the_graph_covers_neither_line();
    test_wait_note_beside_the_train_covers_neither_track();
    test_lines_carry_their_service_names();
    test_booked_path_shows_beside_a_run_on_time();

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("test_render: all checks passed\n");
    return 0;
}
