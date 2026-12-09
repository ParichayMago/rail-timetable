#ifndef RAIL_REPORT_H
#define RAIL_REPORT_H

#include "sim.h"

#include <stdio.h>

/* plan is the run with no holds; actual is the run with holds[] applied. */
typedef struct {
    const Line *line;
    const int *holds;
    const Timetable *plan;
    const Timetable *actual;
} Scenario;

/* Full timetable for every service, followed by the outcome. */
void report_print(FILE *out, const Scenario *sc);

/* One sentence per line: holds, waits, arrivals. Lines are newline-separated.
 * A wait whose cause changed is broken into its parts. */
void report_outcome(const Scenario *sc, char *buf, size_t len);

/* Holds in force, like "A1 held 6 min", or "no holds". */
void report_holds(const Scenario *sc, char *buf, size_t len);

/* Minutes late at the destination against the plan; false unless both runs
 * got there. */
bool report_lateness(const Scenario *sc, int train, int *late);

/* The message to pass on for a train kept at its visit-th call: who it waits
 * for and how long it stands, then when it was booked away, when it gets away
 * and how late that is, like
 * "W2 waits for A1 15 min: booked 08:16, away 08:36, +20 late". The two
 * figures differ when the train was already late on reaching the station. */
void report_wait(const Scenario *sc, int train, int visit, char *buf, size_t len);

/* What one train is doing at a given minute. */
void report_status(const Scenario *sc, int train, double minute, char *buf, size_t len);

#endif
