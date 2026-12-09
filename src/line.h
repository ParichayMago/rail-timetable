#ifndef RAIL_LINE_H
#define RAIL_LINE_H

#include <stdbool.h>
#include <stddef.h>

#define MAX_TRACKS 8
#define MAX_HOLD_MINUTES 720
#define CLOCK_LEN 6

typedef struct {
    char *name;
    double km;
    /* Trains the station can hold at once; 1 unless it has passing tracks. */
    int tracks;
} Station;

typedef struct {
    char *name;
    int from;
    int to;
    int departure; /* booked, in minutes after midnight */
} Service;

/* A single-track line. Stations are kept in km order, and the stretch between
 * each neighbouring pair is one section that holds one train at a time. */
typedef struct {
    Station *stations;
    int n_stations;
    Service *services;
    int n_services;
    int minutes_per_section;
} Line;

bool line_parse(const char *json_text, Line *line, char *err, size_t errlen);
bool line_load(const char *path, Line *line, char *err, size_t errlen);
void line_free(Line *line);

/* Applies "SERVICE=MINUTES" to holds[], one entry per service. SERVICE is a
 * service name or, when only one service leaves then, a departure time. */
bool line_apply_hold(const Line *line, const char *spec, int *holds, char *err, size_t errlen);

bool parse_clock(const char *text, int *minutes);
void format_clock(int minutes, char out[CLOCK_LEN]);

#endif
