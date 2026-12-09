#include "report.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
enum { ALDER, MILL_LOOP, WEST_END };

static Line fixture(void)
{
    Line line;
    char err[300];
    if (!line_load("fixtures/line.json", &line, err, sizeof err)) {
        fprintf(stderr, "%s\n", err);
        exit(1);
    }
    return line;
}

static Line parsed(const char *json)
{
    Line line;
    char err[300];
    if (!line_parse(json, &line, err, sizeof err)) {
        fprintf(stderr, "unexpected parse failure: %s\n", err);
        exit(1);
    }
    return line;
}

static const Visit *last(const Run *run)
{
    return &run->visits[run->n_visits - 1];
}

/* No section ever holds two trains, and no station track holds two. */
static bool physically_possible(const Line *line, const Timetable *tt)
{
    for (int a = 0; a < tt->n_runs; a++) {
        for (int b = a + 1; b < tt->n_runs; b++) {
            const Run *ra = &tt->runs[a], *rb = &tt->runs[b];
            for (int i = 0; i < ra->n_visits; i++) {
                for (int j = 0; j < rb->n_visits; j++) {
                    const Visit *va = &ra->visits[i], *vb = &rb->visits[j];

                    /* Standing on the same track at the same time. */
                    int a_end = va->depart >= 0 ? va->depart : (ra->finished ? va->arrive : tt->end + 1);
                    int b_end = vb->depart >= 0 ? vb->depart : (rb->finished ? vb->arrive : tt->end + 1);
                    if (va->station == vb->station && va->track == vb->track && va->arrive < b_end &&
                        vb->arrive < a_end)
                        return false;
                    if (va->track >= line->stations[va->station].tracks)
                        return false;

                    /* In the same section at the same time. */
                    if (va->depart < 0 || vb->depart < 0)
                        continue;
                    int sa = va->station < ra->visits[i + 1].station ? va->station : ra->visits[i + 1].station;
                    int sb = vb->station < rb->visits[j + 1].station ? vb->station : rb->visits[j + 1].station;
                    if (sa == sb && va->depart < rb->visits[j + 1].arrive && vb->depart < ra->visits[i + 1].arrive)
                        return false;
                }
            }
        }
    }
    return true;
}

static void test_booked_timetable_crosses_at_the_loop(void)
{
    Line line = fixture();
    Timetable tt;
    simulate(&line, NULL, &tt);

    CHECK(!tt.deadlock);
    CHECK(tt.start == AT(8, 10));
    CHECK(tt.end == AT(8, 22));
    for (int t = 0; t < 2; t++) {
        const Run *run = &tt.runs[t];
        CHECK(run->finished);
        CHECK(run->n_visits == 3);
        CHECK(run->visits[1].station == MILL_LOOP);
        CHECK(run->visits[1].arrive == AT(8, 16));
        CHECK(run->visits[1].depart == AT(8, 16));
        CHECK(last(run)->arrive == AT(8, 22));
    }
    CHECK(tt.runs[A1].visits[1].track != tt.runs[W2].visits[1].track);
    CHECK(physically_possible(&line, &tt));

    timetable_free(&tt);
    line_free(&line);
}

static void test_holding_a1_six_minutes_makes_w2_wait_at_the_loop(void)
{
    Line line = fixture();
    int holds[2] = { 6, 0 };
    Timetable tt;
    simulate(&line, holds, &tt);

    const Run *a1 = &tt.runs[A1], *w2 = &tt.runs[W2];
    CHECK(!tt.deadlock);
    CHECK(a1->visits[0].depart == AT(8, 16));
    CHECK(a1->visits[1].arrive == AT(8, 22));
    CHECK(a1->visits[1].depart == AT(8, 22));
    CHECK(last(a1)->arrive == AT(8, 28));

    CHECK(w2->visits[0].depart == AT(8, 10));
    CHECK(w2->visits[1].station == MILL_LOOP);
    CHECK(w2->visits[1].arrive == AT(8, 16));
    CHECK(w2->visits[1].depart == AT(8, 22));
    CHECK(w2->visits[1].blocked_by == A1);
    CHECK(w2->visits[1].reason == WAIT_SECTION);
    CHECK(last(w2)->arrive == AT(8, 28));
    CHECK(physically_possible(&line, &tt));

    timetable_free(&tt);
    line_free(&line);
}

static void test_holding_w2_mirrors_the_wait_onto_a1(void)
{
    Line line = fixture();
    int holds[2] = { 0, 6 };
    Timetable tt;
    simulate(&line, holds, &tt);

    const Visit *loop = &tt.runs[A1].visits[1];
    CHECK(loop->station == MILL_LOOP);
    CHECK(loop->arrive == AT(8, 16));
    CHECK(loop->depart == AT(8, 22));
    CHECK(loop->blocked_by == W2);
    CHECK(tt.runs[W2].visits[1].depart == tt.runs[W2].visits[1].arrive);

    timetable_free(&tt);
    line_free(&line);
}

/* Whatever the holds, the trains can only pass at Mill Loop: the one on time
 * waits there for exactly as long as the other is late reaching it. */
static void test_every_hold_resolves_at_the_loop(void)
{
    Line line = fixture();

    for (int ha = 0; ha <= 30; ha++) {
        for (int hw = 0; hw <= 30; hw++) {
            int holds[2] = { ha, hw };
            Timetable tt;
            simulate(&line, holds, &tt);

            const Visit *a = &tt.runs[A1].visits[1], *w = &tt.runs[W2].visits[1];
            int later = ha > hw ? ha : hw;
            CHECK(!tt.deadlock);
            CHECK(tt.runs[A1].finished && tt.runs[W2].finished);
            CHECK(physically_possible(&line, &tt));
            CHECK(tt.runs[A1].visits[0].depart == AT(8, 10) + ha);
            CHECK(tt.runs[W2].visits[0].depart == AT(8, 10) + hw);
            CHECK(a->depart - a->arrive == later - ha);
            CHECK(w->depart - w->arrive == later - hw);
            CHECK(last(&tt.runs[A1])->arrive == AT(8, 22) + later);
            CHECK(last(&tt.runs[W2])->arrive == AT(8, 22) + later);

            timetable_free(&tt);
        }
    }
    line_free(&line);
}

static void test_train_state_follows_the_clock(void)
{
    Line line = fixture();
    int holds[2] = { 6, 0 };
    Timetable tt;
    TrainState st;
    simulate(&line, holds, &tt);

    train_state_at(&tt, A1, AT(8, 9), &st);
    CHECK(st.phase == TRAIN_NOT_DUE && st.station == ALDER);
    train_state_at(&tt, A1, AT(8, 13), &st);
    CHECK(st.phase == TRAIN_HELD && st.station == ALDER);
    train_state_at(&tt, A1, AT(8, 19), &st);
    CHECK(st.phase == TRAIN_RUNNING && st.station == ALDER && st.next_station == MILL_LOOP);
    CHECK(st.progress == 0.5);

    train_state_at(&tt, W2, AT(8, 15) + 0.5, &st);
    CHECK(st.phase == TRAIN_RUNNING && st.next_station == MILL_LOOP);
    train_state_at(&tt, W2, AT(8, 19), &st);
    CHECK(st.phase == TRAIN_WAITING && st.station == MILL_LOOP && st.blocked_by == A1);
    train_state_at(&tt, W2, AT(8, 22), &st);
    CHECK(st.phase == TRAIN_RUNNING && st.station == MILL_LOOP && st.next_station == ALDER);
    train_state_at(&tt, W2, AT(8, 40), &st);
    CHECK(st.phase == TRAIN_ARRIVED && st.station == ALDER);

    timetable_free(&tt);
    line_free(&line);
}

static void test_outcome_says_where_the_other_train_waits(void)
{
    Line line = fixture();
    int holds[2] = { 6, 0 };
    Timetable plan, actual;
    char text[1024];
    simulate(&line, NULL, &plan);
    simulate(&line, holds, &actual);

    Scenario sc = { &line, holds, &plan, &actual };
    report_outcome(&sc, text, sizeof text);
    CHECK(strstr(text, "W2 waits 6 min at Mill Loop (08:16\u201308:22) for A1 to clear the "
                       "Alder\u2013Mill Loop section.") != NULL);
    CHECK(strstr(text, "W2 reaches Alder at 08:28, 6 min late.") != NULL);

    report_status(&sc, W2, AT(8, 19), text, sizeof text);
    CHECK(strcmp(text, "Waiting at Mill Loop for A1") == 0);
    report_holds(&sc, text, sizeof text);
    CHECK(strcmp(text, "A1 held 6 min") == 0);

    timetable_free(&plan);
    timetable_free(&actual);
    line_free(&line);
}

static void wait_message(const Line *line, int hold_a1, int hold_w2, int train, char *text, size_t len)
{
    int holds[2] = { hold_a1, hold_w2 };
    Timetable plan, actual;
    simulate(line, NULL, &plan);
    simulate(line, holds, &actual);

    Scenario sc = { line, holds, &plan, &actual };
    report_wait(&sc, train, 1, text, len);

    timetable_free(&plan);
    timetable_free(&actual);
}

static void test_wait_message_names_the_other_train_and_the_cost(void)
{
    Line line = fixture();
    char text[200];

    wait_message(&line, 6, 0, W2, text, sizeof text);
    CHECK(strcmp(text, "W2 waits for A1 6 min: booked 08:16, away 08:22, +6 late") == 0);
    wait_message(&line, 3, 0, W2, text, sizeof text);
    CHECK(strcmp(text, "W2 waits for A1 3 min: booked 08:16, away 08:19, +3 late") == 0);
    wait_message(&line, 20, 0, W2, text, sizeof text);
    CHECK(strcmp(text, "W2 waits for A1 20 min: booked 08:16, away 08:36, +20 late") == 0);
    wait_message(&line, 0, 6, A1, text, sizeof text);
    CHECK(strcmp(text, "A1 waits for W2 6 min: booked 08:16, away 08:22, +6 late") == 0);

    /* W2 held 5 reaches the loop at 08:21, so it stands 15 minutes there but
     * gets away 20 late. The two figures are given apart. */
    wait_message(&line, 20, 5, W2, text, sizeof text);
    CHECK(strcmp(text, "W2 waits for A1 15 min: booked 08:16, away 08:36, +20 late") == 0);

    line_free(&line);
}

/* Alder has one track, so while a long hold keeps A1 standing in it W2 has
 * nowhere to go: it stays at the loop until A1 has left Alder and run up. */
static void test_long_hold_keeps_w2_at_the_loop_while_a1_stands_at_alder(void)
{
    Line line = fixture();
    int holds[2] = { 20, 0 };
    Timetable tt;
    TrainState a1, w2;
    simulate(&line, holds, &tt);

    const Visit *loop = &tt.runs[W2].visits[1];
    CHECK(loop->station == MILL_LOOP);
    CHECK(loop->arrive == AT(8, 16) && loop->depart == AT(8, 36));
    CHECK(tt.runs[A1].visits[0].depart == AT(8, 30));
    CHECK(tt.runs[A1].visits[1].arrive == AT(8, 36));

    train_state_at(&tt, A1, AT(8, 25), &a1);
    train_state_at(&tt, W2, AT(8, 25), &w2);
    CHECK(a1.phase == TRAIN_HELD && a1.station == ALDER);
    CHECK(w2.phase == TRAIN_WAITING && w2.station == MILL_LOOP && w2.blocked_by == A1);

    /* The wait has two causes in turn: A1 on Alder's only track, then A1 on
     * the single line. */
    CHECK(loop->n_parts == 2);
    CHECK(loop->parts[0].from == AT(8, 16) && loop->parts[0].reason == WAIT_STATION);
    CHECK(loop->parts[1].from == AT(8, 30) && loop->parts[1].reason == WAIT_SECTION);
    CHECK(loop->parts[0].blocked_by == A1 && loop->parts[1].blocked_by == A1);
    CHECK(w2.reason == WAIT_STATION);
    train_state_at(&tt, W2, AT(8, 33), &w2);
    CHECK(w2.phase == TRAIN_WAITING && w2.reason == WAIT_SECTION);

    timetable_free(&tt);
    line_free(&line);
}

static void outcome(const Line *line, int hold_a1, int hold_w2, char *text, size_t len)
{
    int holds[2] = { hold_a1, hold_w2 };
    Timetable plan, actual;
    simulate(line, NULL, &plan);
    simulate(line, holds, &actual);

    Scenario sc = { line, holds, &plan, &actual };
    report_outcome(&sc, text, len);

    timetable_free(&plan);
    timetable_free(&actual);
}

static void test_outcome_breaks_a_wait_up_where_its_cause_changes(void)
{
    Line line = fixture();
    char text[1024];

    outcome(&line, 20, 0, text, sizeof text);
    CHECK(strstr(text, "W2 waits 20 min at Mill Loop (08:16\u201308:36): 14 min blocked behind A1 in Alder, "
                       "then 6 min waiting for A1 to clear the Alder\u2013Mill Loop section.\n") != NULL);

    /* The parts add up to the time W2 stands, not to how late it is. */
    outcome(&line, 20, 5, text, sizeof text);
    CHECK(strstr(text, "W2 waits 15 min at Mill Loop (08:21\u201308:36): 9 min blocked behind A1 in Alder, "
                       "then 6 min waiting for A1 to clear the Alder\u2013Mill Loop section.\n") != NULL);

    /* A1 is already on the single line when W2 reaches the loop, so these
     * waits have one cause and stay on one plain line. */
    outcome(&line, 6, 0, text, sizeof text);
    CHECK(strstr(text, "W2 waits 6 min at Mill Loop (08:16\u201308:22) for A1 to clear the "
                       "Alder\u2013Mill Loop section.\n") != NULL);
    CHECK(strstr(text, "then") == NULL && strstr(text, "blocked") == NULL);
    outcome(&line, 3, 0, text, sizeof text);
    CHECK(strstr(text, "W2 waits 3 min at Mill Loop (08:16\u201308:19) for A1 to clear the "
                       "Alder\u2013Mill Loop section.\n") != NULL);
    CHECK(strstr(text, "then") == NULL && strstr(text, "blocked") == NULL);

    /* Seven minutes is the first hold that leaves A1 at Alder when W2 gets in. */
    outcome(&line, 7, 0, text, sizeof text);
    CHECK(strstr(text, "(08:16\u201308:23): 1 min blocked behind A1 in Alder, then 6 min waiting for A1") != NULL);

    line_free(&line);
}

static void test_line_without_a_loop_deadlocks(void)
{
    Line line = parsed(
        "{\"minutes_per_section\": 5,"
        " \"stations\": [{\"name\": \"A\", \"km\": 0}, {\"name\": \"B\", \"km\": 4}, {\"name\": \"C\", \"km\": 9}],"
        " \"services\": [{\"name\": \"X\", \"from\": \"A\", \"to\": \"C\", \"departure\": \"09:00\"},"
        "                {\"name\": \"Y\", \"from\": \"C\", \"to\": \"A\", \"departure\": \"09:00\"}]}");
    Timetable tt;
    simulate(&line, NULL, &tt);

    CHECK(tt.deadlock);
    CHECK(tt.end == AT(9, 5));
    CHECK(!tt.runs[0].finished && !tt.runs[1].finished);
    CHECK(last(&tt.runs[0])->station == 1);
    CHECK(last(&tt.runs[0])->reason == WAIT_STATION);
    CHECK(last(&tt.runs[1])->station == 2);
    CHECK(physically_possible(&line, &tt));

    /* The booking itself jams, so only the origin has a booked time to quote. */
    Scenario sc = { &line, NULL, &tt, &tt };
    char text[200];
    report_wait(&sc, 0, 1, text, sizeof text);
    CHECK(strcmp(text, "X stuck, blocked by Y") == 0);
    report_wait(&sc, 1, 0, text, sizeof text);
    CHECK(strcmp(text, "Y stuck, blocked by X: booked 09:00") == 0);

    timetable_free(&tt);
    line_free(&line);
}

static void test_following_trains_keep_a_section_apart(void)
{
    Line line = parsed(
        "{\"minutes_per_section\": 5,"
        " \"stations\": [{\"name\": \"C\", \"km\": 9}, {\"name\": \"A\", \"km\": 0},"
        "                {\"name\": \"B\", \"km\": 4, \"passing_tracks\": 2}],"
        " \"services\": [{\"name\": \"X\", \"from\": \"A\", \"to\": \"C\", \"departure\": \"09:00\"},"
        "                {\"name\": \"Y\", \"from\": \"A\", \"to\": \"C\", \"departure\": \"09:02\"}]}");
    Timetable tt;
    simulate(&line, NULL, &tt);

    /* Stations come out in km order whatever order the file lists them in. */
    CHECK(strcmp(line.stations[0].name, "A") == 0 && strcmp(line.stations[2].name, "C") == 0);
    CHECK(line.stations[1].tracks == 2);

    CHECK(!tt.deadlock);
    CHECK(tt.runs[1].visits[0].depart == AT(9, 5));
    CHECK(tt.runs[1].visits[0].blocked_by == 0);
    CHECK(tt.runs[1].visits[0].reason == WAIT_SECTION);
    CHECK(last(&tt.runs[1])->arrive == AT(9, 15));
    CHECK(physically_possible(&line, &tt));

    Scenario sc = { &line, NULL, &tt, &tt };
    char text[200];
    report_wait(&sc, 1, 0, text, sizeof text);
    CHECK(strcmp(text, "Y waits for X 3 min: booked 09:02, away 09:05, +3 late") == 0);

    timetable_free(&tt);
    line_free(&line);
}

static void expect_rejected(const char *json, const char *needle)
{
    Line line;
    char err[300] = "";
    bool ok = line_parse(json, &line, err, sizeof err);
    if (ok || !strstr(err, needle)) {
        fprintf(stderr, "expected an error mentioning \"%s\", got %s\"%s\"\n", needle, ok ? "success " : "", err);
        failures++;
    }
    if (ok)
        line_free(&line);
}

static void test_bad_line_files_are_rejected(void)
{
    const char *stations = "\"stations\": [{\"name\": \"A\", \"km\": 0}, {\"name\": \"B\", \"km\": 4}]";
    char json[600];

    expect_rejected("{\"stations\": [", "line 1");
    expect_rejected("[]", "expected an object");

    snprintf(json, sizeof json, "{%s, \"services\": []}", stations);
    expect_rejected(json, "minutes_per_section");

    snprintf(json, sizeof json, "{\"minutes_per_section\": 5, \"stations\": [{\"name\": \"A\", \"km\": 0}],"
                                " \"services\": []}");
    expect_rejected(json, "at least two stations");

    snprintf(json, sizeof json, "{\"minutes_per_section\": 5, %s, \"services\": [{\"name\": \"X\","
                                " \"from\": \"A\", \"to\": \"Z\", \"departure\": \"09:00\"}]}", stations);
    expect_rejected(json, "unknown station \"Z\"");

    snprintf(json, sizeof json, "{\"minutes_per_section\": 5, %s, \"services\": [{\"name\": \"X\","
                                " \"from\": \"A\", \"to\": \"B\", \"departure\": \"25:00\"}]}", stations);
    expect_rejected(json, "departure");
}

static void test_holds_are_named_by_service_or_unique_departure(void)
{
    Line line = fixture();
    int holds[2] = { 0, 0 };
    char err[300] = "";

    CHECK(line_apply_hold(&line, "a1=6", holds, err, sizeof err));
    CHECK(holds[A1] == 6 && holds[W2] == 0);

    /* Both services leave at 08:10, so the time alone does not pick one. */
    CHECK(!line_apply_hold(&line, "8:10=6", holds, err, sizeof err));
    CHECK(strstr(err, "A1 (from Alder), W2 (from West End)") != NULL);

    CHECK(!line_apply_hold(&line, "B7=6", holds, err, sizeof err));
    CHECK(!line_apply_hold(&line, "A1=-1", holds, err, sizeof err));
    CHECK(!line_apply_hold(&line, "A1=six", holds, err, sizeof err));
    CHECK(!line_apply_hold(&line, "A1", holds, err, sizeof err));
    CHECK(holds[A1] == 6 && holds[W2] == 0);

    line.services[W2].departure = AT(8, 40);
    CHECK(line_apply_hold(&line, "08:40=3", holds, err, sizeof err));
    CHECK(holds[W2] == 3);

    line_free(&line);
}

int main(void)
{
    test_booked_timetable_crosses_at_the_loop();
    test_holding_a1_six_minutes_makes_w2_wait_at_the_loop();
    test_holding_w2_mirrors_the_wait_onto_a1();
    test_every_hold_resolves_at_the_loop();
    test_train_state_follows_the_clock();
    test_outcome_says_where_the_other_train_waits();
    test_wait_message_names_the_other_train_and_the_cost();
    test_long_hold_keeps_w2_at_the_loop_while_a1_stands_at_alder();
    test_outcome_breaks_a_wait_up_where_its_cause_changes();
    test_line_without_a_loop_deadlocks();
    test_following_trains_keep_a_section_apart();
    test_bad_line_files_are_rejected();
    test_holds_are_named_by_service_or_unique_departure();

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("test_sim: all checks passed\n");
    return 0;
}
