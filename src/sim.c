#include "sim.h"

#include <stdlib.h>
#include <string.h>

/* Far beyond any real run; a guard against looping if the rules ever change. */
#define MAX_SIM_MINUTES (14 * 24 * 60)

typedef enum { PENDING, STANDING, MOVING, DONE } Status;

typedef struct {
    Status status;
    int at;      /* station index while standing, section index while moving */
    int arrives; /* when a moving train reaches the next station */
} Train;

typedef struct {
    const Line *line;
    const int *holds;
    Timetable *tt;
    Train *trains;
    int *section_train;                /* train in each section, or -1 */
    int (*track_train)[MAX_TRACKS];    /* train on or bound for each station track, or -1 */
} Sim;

static int direction(const Service *sv)
{
    return sv->to > sv->from ? 1 : -1;
}

static int section_between(int station, int next)
{
    return station < next ? station : next;
}

static Visit *last_visit(Sim *sim, int train)
{
    Run *run = &sim->tt->runs[train];
    return &run->visits[run->n_visits - 1];
}

/* Trains keep to one side where they can, so opposing trains take different
 * loop tracks. */
static int free_track(const Sim *sim, int station, int dir)
{
    int n = sim->line->stations[station].tracks;
    for (int i = 0; i < n; i++) {
        int track = dir > 0 ? i : n - 1 - i;
        if (sim->track_train[station][track] < 0)
            return track;
    }
    return -1;
}

static void add_visit(Sim *sim, int train, int station, int track, int arrive, int ready)
{
    Run *run = &sim->tt->runs[train];
    run->visits[run->n_visits++] = (Visit){
        .station = station,
        .track = track,
        .arrive = arrive,
        .ready = ready,
        .depart = -1,
        .reason = WAIT_NONE,
        .blocked_by = -1,
    };
}

static void arrive(Sim *sim, int train, int now)
{
    const Service *sv = &sim->line->services[train];
    Train *tr = &sim->trains[train];
    int station = last_visit(sim, train)->station + direction(sv);

    int track = 0;
    while (sim->track_train[station][track] != train)
        track++;

    sim->section_train[tr->at] = -1;
    add_visit(sim, train, station, track, now, now);

    if (station == sv->to) {
        tr->status = DONE;
        sim->tt->runs[train].finished = true;
        sim->track_train[station][track] = -1;
        sim->tt->end = now;
    } else {
        tr->status = STANDING;
        tr->at = station;
    }
}

static bool enter_service(Sim *sim, int train, int now)
{
    const Service *sv = &sim->line->services[train];
    int track = free_track(sim, sv->from, direction(sv));
    if (track < 0)
        return false;

    int ready = sv->departure + (sim->holds ? sim->holds[train] : 0);
    sim->track_train[sv->from][track] = train;
    sim->trains[train] = (Train){ .status = STANDING, .at = sv->from };
    add_visit(sim, train, sv->from, track, now, ready > now ? ready : now);
    return true;
}

/* What keeps a standing train from leaving for the next station, if anything. */
static WaitReason obstacle(const Sim *sim, int train, int *blocked_by)
{
    const Service *sv = &sim->line->services[train];
    int at = sim->trains[train].at;
    int next = at + direction(sv);
    int section = section_between(at, next);

    if (sim->section_train[section] >= 0) {
        *blocked_by = sim->section_train[section];
        return WAIT_SECTION;
    }
    if (free_track(sim, next, direction(sv)) < 0) {
        *blocked_by = sim->track_train[next][0];
        return WAIT_STATION;
    }
    *blocked_by = -1;
    return WAIT_NONE;
}

/* Starts the train into the next section if nothing is in its way. */
static bool try_depart(Sim *sim, int train, int now)
{
    const Service *sv = &sim->line->services[train];
    Train *tr = &sim->trains[train];
    Visit *visit = last_visit(sim, train);
    int next = tr->at + direction(sv);
    int section = section_between(tr->at, next);
    int blocked_by;

    if (obstacle(sim, train, &blocked_by) != WAIT_NONE)
        return false;

    sim->track_train[tr->at][visit->track] = -1;
    sim->track_train[next][free_track(sim, next, direction(sv))] = train;
    sim->section_train[section] = train;
    visit->depart = now;
    tr->status = MOVING;
    tr->at = section;
    tr->arrives = now + sim->line->minutes_per_section;
    return true;
}

/* The standing train that has been ready longest and has not been tried yet
 * in this pass; ties go to the earlier service in the line file. */
static int next_ready(Sim *sim, int now, const bool *tried)
{
    int best = -1;
    for (int i = 0; i < sim->line->n_services; i++) {
        if (tried[i] || sim->trains[i].status != STANDING)
            continue;
        int ready = last_visit(sim, i)->ready;
        if (ready > now)
            continue;
        if (best < 0 || ready < last_visit(sim, best)->ready)
            best = i;
    }
    return best;
}

static void step(Sim *sim, int now, bool *tried)
{
    int n = sim->line->n_services;

    for (int i = 0; i < n; i++)
        if (sim->trains[i].status == MOVING && sim->trains[i].arrives == now)
            arrive(sim, i, now);

    /* One train leaving can free the track or section another is waiting for,
     * so repeat until nothing more moves in this minute. */
    bool moved = true;
    while (moved) {
        moved = false;

        for (int i = 0; i < n; i++)
            if (sim->trains[i].status == PENDING && sim->line->services[i].departure <= now)
                moved |= enter_service(sim, i, now);

        memset(tried, 0, (size_t)n * sizeof *tried);
        for (int i; (i = next_ready(sim, now, tried)) >= 0;) {
            tried[i] = true;
            moved |= try_depart(sim, i, now);
        }
    }

    /* Record why each train still standing here could not go this minute,
     * starting a new part of its wait whenever the cause is a new one. */
    for (int i = 0; i < n; i++) {
        Visit *visit = sim->trains[i].status == STANDING ? last_visit(sim, i) : NULL;
        if (!visit || visit->ready > now)
            continue;

        visit->reason = obstacle(sim, i, &visit->blocked_by);
        const WaitPart *last = visit->n_parts ? &visit->parts[visit->n_parts - 1] : NULL;
        if (last && last->reason == visit->reason && last->blocked_by == visit->blocked_by)
            continue;

        visit->parts = realloc(visit->parts, (size_t)(visit->n_parts + 1) * sizeof *visit->parts);
        if (!visit->parts)
            abort();
        visit->parts[visit->n_parts++] = (WaitPart){ now, visit->reason, visit->blocked_by };
    }
}

/* True once nothing is moving and no timed release is still to come. */
static bool settled(const Sim *sim, int now)
{
    for (int i = 0; i < sim->line->n_services; i++) {
        const Train *tr = &sim->trains[i];
        const Run *run = &sim->tt->runs[i];
        if (tr->status == MOVING)
            return false;
        if (tr->status == PENDING && sim->line->services[i].departure > now)
            return false;
        if (tr->status == STANDING && run->visits[run->n_visits - 1].ready > now)
            return false;
    }
    return true;
}

void simulate(const Line *line, const int *holds, Timetable *out)
{
    int n = line->n_services;
    Sim sim = { .line = line, .holds = holds, .tt = out };

    memset(out, 0, sizeof *out);
    out->runs = calloc((size_t)n, sizeof *out->runs);
    out->n_runs = n;
    sim.trains = calloc((size_t)n, sizeof *sim.trains);
    sim.section_train = malloc((size_t)line->n_stations * sizeof *sim.section_train);
    sim.track_train = malloc((size_t)line->n_stations * sizeof *sim.track_train);
    bool *tried = malloc((size_t)n * sizeof *tried);
    if (!out->runs || !sim.trains || !sim.section_train || !sim.track_train || !tried)
        abort();

    for (int i = 0; i < line->n_stations; i++) {
        sim.section_train[i] = -1;
        for (int t = 0; t < MAX_TRACKS; t++)
            sim.track_train[i][t] = -1;
    }

    out->start = line->services[0].departure;
    for (int i = 0; i < n; i++) {
        const Service *sv = &line->services[i];
        int calls = abs(sv->to - sv->from) + 1;
        out->runs[i].visits = calloc((size_t)calls, sizeof *out->runs[i].visits);
        if (!out->runs[i].visits)
            abort();
        if (sv->departure < out->start)
            out->start = sv->departure;
    }
    out->end = out->start;

    for (int now = out->start;; now++) {
        step(&sim, now, tried);

        bool all_done = true;
        for (int i = 0; i < n; i++)
            all_done &= sim.trains[i].status == DONE;
        if (all_done)
            break;

        if (settled(&sim, now) || now - out->start > MAX_SIM_MINUTES) {
            out->deadlock = true;
            out->end = now;
            break;
        }
    }

    free(tried);
    free(sim.track_train);
    free(sim.section_train);
    free(sim.trains);
}

void timetable_free(Timetable *tt)
{
    for (int i = 0; i < tt->n_runs; i++) {
        for (int k = 0; k < tt->runs[i].n_visits; k++)
            free(tt->runs[i].visits[k].parts);
        free(tt->runs[i].visits);
    }
    free(tt->runs);
    memset(tt, 0, sizeof *tt);
}

void train_state_at(const Timetable *tt, int train, double minute, TrainState *out)
{
    const Run *run = &tt->runs[train];

    *out = (TrainState){
        .phase = TRAIN_NOT_DUE, .visit = -1, .station = -1, .next_station = -1, .blocked_by = -1,
    };
    if (run->n_visits == 0)
        return;

    int i = 0;
    while (i + 1 < run->n_visits && minute >= run->visits[i + 1].arrive)
        i++;

    const Visit *v = &run->visits[i];
    out->visit = i;
    out->station = v->station;
    out->track = v->track;

    if (minute < v->arrive)
        return;

    if (v->depart >= 0 && minute >= v->depart) {
        const Visit *next = &run->visits[i + 1];
        out->phase = TRAIN_RUNNING;
        out->next_station = next->station;
        out->next_track = next->track;
        out->progress = (minute - v->depart) / (double)(next->arrive - v->depart);
    } else if (run->finished && i == run->n_visits - 1) {
        out->phase = TRAIN_ARRIVED;
    } else if (minute < v->ready) {
        out->phase = TRAIN_HELD;
    } else {
        out->phase = TRAIN_WAITING;
        out->reason = v->reason;
        out->blocked_by = v->blocked_by;
        for (int k = 0; k < v->n_parts && v->parts[k].from <= minute; k++) {
            out->reason = v->parts[k].reason;
            out->blocked_by = v->parts[k].blocked_by;
        }
    }
}
