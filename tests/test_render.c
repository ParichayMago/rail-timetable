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
     * marker at the left edge, clear of everything checked here. */
    int start, end;
    render_view_range(&p->sc, &start, &end);
    p->surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, WIDTH, HEIGHT);
    cairo_t *cr = cairo_create(p->surface);
    render_scene(cr, WIDTH, HEIGHT, &p->sc, start);
    cairo_destroy(cr);
    cairo_surface_flush(p->surface);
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

    /* A pale stripe either side of W2's line for the six minutes it stands,
     * with its length written above. */
    CHECK(share(&p, W2, AT(8, 16) + 0.5, MILL_LOOP_KM, AT(8, 21) + 0.5, MILL_LOOP_KM, -4, PALE, FULL) == 1);
    CHECK(share(&p, W2, AT(8, 16) + 0.5, MILL_LOOP_KM, AT(8, 21) + 0.5, MILL_LOOP_KM, 4, PALE, FULL) == 1);
    CHECK(ink(&p, W2, AT(8, 19), MILL_LOOP_KM, -45, -21, 90, 14) > 60);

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

    /* Nobody waits and nobody is late, so nothing is striped. */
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
    test_lines_carry_their_service_names();
    test_booked_path_shows_beside_a_run_on_time();

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("test_render: all checks passed\n");
    return 0;
}
