#ifndef RAIL_SIM_H
#define RAIL_SIM_H

#include "line.h"

typedef enum {
    WAIT_NONE,
    WAIT_SECTION, /* the single line ahead is occupied */
    WAIT_STATION  /* every track at the next station is taken */
} WaitReason;

/* A stretch of a wait with one cause. It lasts until the next part begins,
 * or until the train leaves. */
typedef struct {
    int from;
    WaitReason reason;
    int blocked_by; /* the train in the way */
} WaitPart;

/* One call at a station. All times are minutes after midnight. */
typedef struct {
    int station;
    int track;
    int arrive;     /* at the origin: when the train took its track */
    int ready;      /* earliest it could leave; at the origin this includes the hold */
    int depart;     /* -1 if it never left: the destination, or a deadlock */
    WaitReason reason; /* what last kept it here after ready */
    int blocked_by;    /* the train that was in its way then, or -1 */
    WaitPart *parts;   /* the wait after ready, split wherever its cause changed */
    int n_parts;
} Visit;

typedef struct {
    Visit *visits;
    int n_visits;
    bool finished;
} Run;

typedef struct {
    Run *runs; /* one per service, in line order */
    int n_runs;
    int start; /* first booked departure */
    int end;   /* last arrival, or when the deadlock set in */
    bool deadlock;
} Timetable;

/* Runs every service along the line. holds[] gives minutes each service is
 * kept at its origin after its booked departure; NULL means no holds.
 *
 * A train leaves a station once the section ahead is empty and a track is free
 * at the station beyond it, which it then keeps reserved. Trains are in service
 * from their booked departure until they reach their destination, and stand on
 * a station track for all of that time they are not in a section. */
void simulate(const Line *line, const int *holds, Timetable *out);
void timetable_free(Timetable *tt);

typedef enum {
    TRAIN_NOT_DUE,  /* before it takes its origin track */
    TRAIN_HELD,     /* at the origin, not yet released */
    TRAIN_WAITING,  /* ready to leave but blocked */
    TRAIN_RUNNING,  /* in a section */
    TRAIN_ARRIVED   /* at its destination */
} TrainPhase;

typedef struct {
    TrainPhase phase;
    int visit;        /* index of the call it is at or last left; -1 if it never took a track */
    int station;      /* where it stands, or the station it last left */
    int track;
    int next_station; /* when running */
    int next_track;
    double progress;  /* 0..1 through the section when running */
    WaitReason reason; /* when waiting: what is in the way at this minute */
    int blocked_by;
} TrainState;

void train_state_at(const Timetable *tt, int train, double minute, TrainState *out);

#endif
