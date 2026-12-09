#include "report.h"

#include <stdarg.h>
#include <string.h>

typedef struct {
    char *buf;
    size_t len;
    size_t used;
} Text;

static void add(Text *t, const char *fmt, ...)
{
    if (t->used >= t->len)
        return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(t->buf + t->used, t->len - t->used, fmt, ap);
    va_end(ap);
    if (n > 0)
        t->used += (size_t)n;
    if (t->used >= t->len)
        t->used = t->len;
}

static const char *clock_of(int minutes, char out[CLOCK_LEN])
{
    format_clock(minutes, out);
    return out;
}

bool report_lateness(const Scenario *sc, int train, int *late)
{
    const Run *plan = &sc->plan->runs[train];
    const Run *actual = &sc->actual->runs[train];
    if (!plan->finished || !actual->finished)
        return false;
    *late = actual->visits[actual->n_visits - 1].arrive - plan->visits[plan->n_visits - 1].arrive;
    return true;
}

static void add_lateness(Text *t, const Scenario *sc, int train)
{
    int late;
    if (!report_lateness(sc, train, &late))
        return;
    if (late > 0)
        add(t, ", %d min late", late);
    else if (late < 0)
        add(t, ", %d min early", -late);
    else
        add(t, ", on time");
}

static const char *train_name(const Line *line, int train)
{
    return train >= 0 ? line->services[train].name : "another train";
}

/* The station a train at this call is heading for next. */
static int station_ahead(const Scenario *sc, int train, const Visit *v)
{
    const Service *sv = &sc->line->services[train];
    return v->station + (sv->to > sv->from ? 1 : -1);
}

/* Why a train is, or was, kept at a station after it was ready to go, when
 * there was one cause throughout. */
static void add_cause(Text *t, const Scenario *sc, int train, const Visit *v)
{
    const Line *line = sc->line;
    int next = station_ahead(sc, train, v);
    const char *other = train_name(line, v->blocked_by);

    if (v->reason == WAIT_STATION) {
        add(t, "for a free track at %s (taken by %s)", line->stations[next].name, other);
    } else {
        int low = v->station < next ? v->station : next;
        add(t, "for %s to clear the %s\u2013%s section", other, line->stations[low].name,
            line->stations[low + 1].name);
    }
}

/* A wait whose cause changed, part by part: how long each lasted and what
 * was in the way, like "14 min blocked behind A1 in Alder, then 6 min waiting
 * for A1 to clear the Alder\u2013Mill Loop section". The last part of a wait
 * that never ends has no length. */
static void add_parts(Text *t, const Scenario *sc, int train, const Visit *v)
{
    const Line *line = sc->line;
    int next = station_ahead(sc, train, v);
    int low = v->station < next ? v->station : next;

    for (int k = 0; k < v->n_parts; k++) {
        const WaitPart *part = &v->parts[k];
        const char *other = train_name(line, part->blocked_by);
        int until = k + 1 < v->n_parts ? v->parts[k + 1].from : v->depart;

        if (k > 0)
            add(t, ", then ");
        if (until >= 0)
            add(t, "%d min ", until - part->from);
        if (part->reason == WAIT_STATION)
            add(t, "blocked behind %s in %s", other, line->stations[next].name);
        else
            add(t, "waiting for %s to clear the %s\u2013%s section", other, line->stations[low].name,
                line->stations[low + 1].name);
    }
}

/* When the train was booked to leave a station it calls at: the timetable's
 * departure at its origin, and further on what the run without holds made of
 * it. False if that run never left there. */
static bool booked_departure(const Scenario *sc, int train, int station, int *minute)
{
    const Service *sv = &sc->line->services[train];
    const Run *plan = &sc->plan->runs[train];

    if (station == sv->from) {
        *minute = sv->departure;
        return true;
    }
    for (int k = 0; k < plan->n_visits; k++) {
        if (plan->visits[k].station == station && plan->visits[k].depart >= 0) {
            *minute = plan->visits[k].depart;
            return true;
        }
    }
    return false;
}

void report_wait(const Scenario *sc, int train, int visit, char *buf, size_t len)
{
    const Line *line = sc->line;
    const Visit *v = &sc->actual->runs[train].visits[visit];
    bool away = v->depart >= 0;
    Text t = { buf, len, 0 };
    char a[CLOCK_LEN];
    int booked;

    buf[0] = '\0';
    add(&t, "%s %s", line->services[train].name, away ? "waits" : "stuck");
    if (v->blocked_by >= 0)
        add(&t, away ? " for %s" : ", blocked by %s", line->services[v->blocked_by].name);
    if (away)
        add(&t, " %d min", v->depart - v->ready);

    const char *sep = ": ";
    bool has_booking = booked_departure(sc, train, v->station, &booked);
    if (has_booking) {
        add(&t, "%sbooked %s", sep, clock_of(booked, a));
        sep = ", ";
    }
    if (away) {
        add(&t, "%saway %s", sep, clock_of(v->depart, a));
        if (!has_booking)
            return;
        int late = v->depart - booked;
        if (late > 0)
            add(&t, ", +%d late", late);
        else if (late < 0)
            add(&t, ", %d early", -late);
        else
            add(&t, ", on time");
    }
}

void report_holds(const Scenario *sc, char *buf, size_t len)
{
    Text t = { buf, len, 0 };
    buf[0] = '\0';
    for (int i = 0; i < sc->line->n_services; i++)
        if (sc->holds && sc->holds[i] > 0)
            add(&t, "%s%s held %d min", t.used ? ", " : "", sc->line->services[i].name, sc->holds[i]);
    if (!t.used)
        add(&t, "no holds");
}

void report_outcome(const Scenario *sc, char *buf, size_t len)
{
    const Line *line = sc->line;
    Text t = { buf, len, 0 };
    char a[CLOCK_LEN], b[CLOCK_LEN];
    buf[0] = '\0';

    for (int i = 0; i < line->n_services; i++) {
        const Service *sv = &line->services[i];
        if (sc->holds && sc->holds[i] > 0)
            add(&t, "%s is held %d min at %s, from its booked %s until %s.\n", sv->name, sc->holds[i],
                line->stations[sv->from].name, clock_of(sv->departure, a),
                clock_of(sv->departure + sc->holds[i], b));
    }

    bool any_wait = false;
    for (int i = 0; i < line->n_services; i++) {
        const Service *sv = &line->services[i];
        const Run *run = &sc->actual->runs[i];

        if (run->n_visits == 0) {
            add(&t, "%s never gets a track at %s to start from.\n", sv->name, line->stations[sv->from].name);
            any_wait = true;
            continue;
        }
        if (run->visits[0].arrive > sv->departure) {
            add(&t, "%s has no track at %s until %s.\n", sv->name, line->stations[sv->from].name,
                clock_of(run->visits[0].arrive, a));
            any_wait = true;
        }

        for (int k = 0; k < run->n_visits; k++) {
            const Visit *v = &run->visits[k];
            const char *where = line->stations[v->station].name;
            bool one_cause = v->n_parts <= 1;
            if (v->depart > v->ready) {
                add(&t, "%s waits %d min at %s (%s\u2013%s)%s", sv->name, v->depart - v->ready, where,
                    clock_of(v->ready, a), clock_of(v->depart, b), one_cause ? " " : ": ");
            } else if (v->depart < 0 && v->station != sv->to) {
                add(&t, "%s is stuck at %s from %s%s", sv->name, where, clock_of(v->ready, a),
                    one_cause ? ", waiting " : ": ");
            } else {
                continue;
            }
            if (one_cause)
                add_cause(&t, sc, i, v);
            else
                add_parts(&t, sc, i, v);
            add(&t, ".\n");
            any_wait = true;
        }
    }
    if (!any_wait)
        add(&t, "No train has to wait for another.\n");

    for (int i = 0; i < line->n_services; i++) {
        const Service *sv = &line->services[i];
        const Run *run = &sc->actual->runs[i];
        if (!run->finished)
            continue;
        add(&t, "%s reaches %s at %s", sv->name, line->stations[sv->to].name,
            clock_of(run->visits[run->n_visits - 1].arrive, a));
        add_lateness(&t, sc, i);
        add(&t, ".\n");
    }

    if (sc->actual->deadlock)
        add(&t, "Deadlock at %s: the trains left on the line block each other.\n",
            clock_of(sc->actual->end, a));

    if (t.used > 0 && buf[t.used - 1] == '\n')
        buf[t.used - 1] = '\0';
}

void report_status(const Scenario *sc, int train, double minute, char *buf, size_t len)
{
    const Line *line = sc->line;
    const Service *sv = &line->services[train];
    const Run *run = &sc->actual->runs[train];
    Text t = { buf, len, 0 };
    char a[CLOCK_LEN];
    TrainState st;

    buf[0] = '\0';
    train_state_at(sc->actual, train, minute, &st);

    switch (st.phase) {
    case TRAIN_NOT_DUE:
        add(&t, "Due out of %s at %s", line->stations[sv->from].name, clock_of(sv->departure, a));
        break;
    case TRAIN_HELD:
        add(&t, "Held at %s until %s", line->stations[st.station].name, clock_of(run->visits[0].ready, a));
        break;
    case TRAIN_WAITING:
        add(&t, "Waiting at %s", line->stations[st.station].name);
        if (st.blocked_by >= 0)
            add(&t, " for %s", line->services[st.blocked_by].name);
        break;
    case TRAIN_RUNNING:
        add(&t, "Running %s \u2192 %s", line->stations[st.station].name, line->stations[st.next_station].name);
        break;
    case TRAIN_ARRIVED:
        add(&t, "Arrived %s %s", line->stations[st.station].name,
            clock_of(run->visits[run->n_visits - 1].arrive, a));
        add_lateness(&t, sc, train);
        break;
    }
}

/* Length in characters rather than bytes, so UTF-8 names still line up. */
static int char_count(const char *s)
{
    int chars = 0;
    for (; *s; s++)
        if (((unsigned char)*s & 0xC0) != 0x80)
            chars++;
    return chars;
}

static int name_width(const Line *line)
{
    int width = 0;
    for (int i = 0; i < line->n_stations; i++) {
        int chars = char_count(line->stations[i].name);
        if (chars > width)
            width = chars;
    }
    return width;
}

void report_print(FILE *out, const Scenario *sc)
{
    const Line *line = sc->line;
    char a[CLOCK_LEN], b[CLOCK_LEN];
    int width = name_width(line);

    for (int i = 0; i < line->n_stations; i++) {
        const Station *st = &line->stations[i];
        fprintf(out, "%s%s (%g km", i ? " \u2014 " : "", st->name, st->km);
        if (st->tracks > 1)
            fprintf(out, ", %d tracks", st->tracks);
        fprintf(out, ")");
    }
    fprintf(out, "; %d min per section\n", line->minutes_per_section);

    for (int i = 0; i < line->n_services; i++) {
        const Service *sv = &line->services[i];
        const Run *run = &sc->actual->runs[i];

        fprintf(out, "\n%s  %s \u2192 %s, booked %s", sv->name, line->stations[sv->from].name,
                line->stations[sv->to].name, clock_of(sv->departure, a));
        if (sc->holds && sc->holds[i] > 0)
            fprintf(out, ", held %d min", sc->holds[i]);
        fprintf(out, "\n");

        for (int k = 0; k < run->n_visits; k++) {
            const Visit *v = &run->visits[k];
            fprintf(out, "    ");
            const char *name = line->stations[v->station].name;
            fprintf(out, "%s%*s", name, width + 2 - char_count(name), "");

            if (v->station == sv->to) {
                char late[40] = "";
                Text t = { late, sizeof late, 0 };
                add_lateness(&t, sc, i);
                fprintf(out, "arr %s%s\n", clock_of(v->arrive, a), late);
                continue;
            }

            if (k == 0)
                fprintf(out, "dep %s", v->depart >= 0 ? clock_of(v->depart, a) : "--:--");
            else if (v->depart == v->arrive)
                fprintf(out, "pass %s", clock_of(v->arrive, a));
            else
                fprintf(out, "arr %s  dep %s", clock_of(v->arrive, a),
                        v->depart >= 0 ? clock_of(v->depart, b) : "--:--");

            if (v->depart > v->ready) {
                fprintf(out, "  waits %d min", v->depart - v->ready);
                if (v->blocked_by >= 0)
                    fprintf(out, " for %s", line->services[v->blocked_by].name);
            } else if (v->depart < 0) {
                fprintf(out, "  stuck");
            }
            fprintf(out, "\n");
        }
    }

    char outcome[2048];
    report_outcome(sc, outcome, sizeof outcome);
    fprintf(out, "\nOutcome\n");
    for (char *lp = outcome; *lp;) {
        size_t n = strcspn(lp, "\n");
        fprintf(out, "  %.*s\n", (int)n, lp);
        lp += n + (lp[n] == '\n');
    }
}
