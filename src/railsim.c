#include "report.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(FILE *out)
{
    fprintf(out,
            "Usage: railsim LINE.json [--hold SERVICE=MINUTES]...\n"
            "\n"
            "Runs the services in LINE.json along the single track and prints where\n"
            "each train goes and waits.\n"
            "\n"
            "  --hold SERVICE=MINUTES  keep a service at its origin after its booked\n"
            "                          departure, e.g. --hold A1=6\n");
}

int main(int argc, char **argv)
{
    const char *path = NULL;
    char err[300];

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(stdout);
            return 0;
        }
        if (strcmp(argv[i], "--hold") == 0) {
            i++;
        } else if (argv[i][0] == '-' || path) {
            usage(stderr);
            return 2;
        } else {
            path = argv[i];
        }
    }
    if (!path) {
        usage(stderr);
        return 2;
    }

    Line line;
    if (!line_load(path, &line, err, sizeof err)) {
        fprintf(stderr, "railsim: %s\n", err);
        return 1;
    }

    int *holds = calloc((size_t)line.n_services, sizeof *holds);
    if (!holds)
        abort();
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--hold") != 0)
            continue;
        if (++i >= argc) {
            usage(stderr);
            return 2;
        }
        if (!line_apply_hold(&line, argv[i], holds, err, sizeof err)) {
            fprintf(stderr, "railsim: %s\n", err);
            return 2;
        }
    }

    Timetable plan, actual;
    simulate(&line, NULL, &plan);
    simulate(&line, holds, &actual);

    Scenario sc = { &line, holds, &plan, &actual };
    report_print(stdout, &sc);
    int status = actual.deadlock ? 3 : 0;

    timetable_free(&plan);
    timetable_free(&actual);
    free(holds);
    line_free(&line);
    return status;
}
