#include "line.h"

#include "json.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static char *copy_string(const char *s)
{
    char *out = malloc(strlen(s) + 1);
    if (!out)
        abort();
    strcpy(out, s);
    return out;
}

bool parse_clock(const char *text, int *minutes)
{
    int digits = 0;
    int hours = 0;
    const char *p = text;

    while (isdigit((unsigned char)*p) && digits < 2) {
        hours = hours * 10 + (*p - '0');
        p++;
        digits++;
    }
    if (digits == 0 || *p != ':')
        return false;
    p++;
    if (!isdigit((unsigned char)p[0]) || !isdigit((unsigned char)p[1]) || p[2] != '\0')
        return false;

    int mins = (p[0] - '0') * 10 + (p[1] - '0');
    if (hours > 23 || mins > 59)
        return false;
    *minutes = hours * 60 + mins;
    return true;
}

void format_clock(int minutes, char out[CLOCK_LEN])
{
    int m = ((minutes % 1440) + 1440) % 1440;
    snprintf(out, CLOCK_LEN, "%02d:%02d", m / 60, m % 60);
}

static bool as_int(const JsonValue *v, int *out)
{
    if (!v || v->type != JSON_NUMBER || v->number != floor(v->number) || fabs(v->number) > 1e9)
        return false;
    *out = (int)v->number;
    return true;
}

static const char *as_text(const JsonValue *v)
{
    return v && v->type == JSON_STRING && v->string[0] ? v->string : NULL;
}

static int find_station(const Line *line, const char *name)
{
    for (int i = 0; i < line->n_stations; i++)
        if (strcmp(line->stations[i].name, name) == 0)
            return i;
    return -1;
}

static int by_km(const void *a, const void *b)
{
    double ka = ((const Station *)a)->km;
    double kb = ((const Station *)b)->km;
    return (ka > kb) - (ka < kb);
}

static bool read_stations(const JsonValue *list, Line *line, char *err, size_t errlen)
{
    if (!list || list->type != JSON_ARRAY || list->count < 2) {
        snprintf(err, errlen, "\"stations\" must list at least two stations");
        return false;
    }

    line->stations = calloc(list->count, sizeof *line->stations);
    if (!line->stations)
        abort();

    for (size_t i = 0; i < list->count; i++) {
        const JsonValue *item = list->items[i];
        const char *name = as_text(json_get(item, "name"));
        const JsonValue *km = json_get(item, "km");
        const JsonValue *tracks = json_get(item, "passing_tracks");
        Station *st = &line->stations[line->n_stations];

        if (!name) {
            snprintf(err, errlen, "station %zu has no \"name\"", i + 1);
            return false;
        }
        if (find_station(line, name) >= 0) {
            snprintf(err, errlen, "station \"%s\" is listed twice", name);
            return false;
        }
        if (!km || km->type != JSON_NUMBER || !isfinite(km->number)) {
            snprintf(err, errlen, "station \"%s\" needs a numeric \"km\"", name);
            return false;
        }
        st->tracks = 1;
        if (tracks && (!as_int(tracks, &st->tracks) || st->tracks < 1 || st->tracks > MAX_TRACKS)) {
            snprintf(err, errlen, "station \"%s\": \"passing_tracks\" must be a whole number from 1 to %d",
                     name, MAX_TRACKS);
            return false;
        }
        st->name = copy_string(name);
        st->km = km->number;
        line->n_stations++;
    }

    qsort(line->stations, (size_t)line->n_stations, sizeof *line->stations, by_km);
    for (int i = 1; i < line->n_stations; i++) {
        if (line->stations[i].km == line->stations[i - 1].km) {
            snprintf(err, errlen, "stations \"%s\" and \"%s\" are at the same km",
                     line->stations[i - 1].name, line->stations[i].name);
            return false;
        }
    }
    return true;
}

static bool read_services(const JsonValue *list, Line *line, char *err, size_t errlen)
{
    if (!list || list->type != JSON_ARRAY || list->count < 1) {
        snprintf(err, errlen, "\"services\" must list at least one service");
        return false;
    }

    line->services = calloc(list->count, sizeof *line->services);
    if (!line->services)
        abort();

    for (size_t i = 0; i < list->count; i++) {
        const JsonValue *item = list->items[i];
        const char *name = as_text(json_get(item, "name"));
        const char *from = as_text(json_get(item, "from"));
        const char *to = as_text(json_get(item, "to"));
        const char *departure = as_text(json_get(item, "departure"));
        Service *sv = &line->services[line->n_services];

        if (!name) {
            snprintf(err, errlen, "service %zu has no \"name\"", i + 1);
            return false;
        }
        for (int j = 0; j < line->n_services; j++) {
            if (strcasecmp(line->services[j].name, name) == 0) {
                snprintf(err, errlen, "service \"%s\" is listed twice", name);
                return false;
            }
        }
        if (!from || !to) {
            snprintf(err, errlen, "service \"%s\" needs \"from\" and \"to\" stations", name);
            return false;
        }
        sv->from = find_station(line, from);
        sv->to = find_station(line, to);
        if (sv->from < 0 || sv->to < 0) {
            snprintf(err, errlen, "service \"%s\": unknown station \"%s\"", name, sv->from < 0 ? from : to);
            return false;
        }
        if (sv->from == sv->to) {
            snprintf(err, errlen, "service \"%s\" starts and ends at \"%s\"", name, from);
            return false;
        }
        if (!departure || !parse_clock(departure, &sv->departure)) {
            snprintf(err, errlen, "service \"%s\" needs a \"departure\" time like \"08:10\"", name);
            return false;
        }
        sv->name = copy_string(name);
        line->n_services++;
    }
    return true;
}

bool line_parse(const char *json_text, Line *line, char *err, size_t errlen)
{
    memset(line, 0, sizeof *line);

    JsonValue *root = json_parse(json_text, err, errlen);
    if (!root)
        return false;

    bool ok = false;
    if (root->type != JSON_OBJECT) {
        snprintf(err, errlen, "expected an object with \"stations\" and \"services\"");
    } else if (!as_int(json_get(root, "minutes_per_section"), &line->minutes_per_section) ||
               line->minutes_per_section < 1 || line->minutes_per_section > 1440) {
        snprintf(err, errlen, "\"minutes_per_section\" must be a whole number of minutes, at least 1");
    } else {
        ok = read_stations(json_get(root, "stations"), line, err, errlen) &&
             read_services(json_get(root, "services"), line, err, errlen);
    }

    json_free(root);
    if (!ok)
        line_free(line);
    return ok;
}

bool line_load(const char *path, Line *line, char *err, size_t errlen)
{
    memset(line, 0, sizeof *line);

    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(err, errlen, "%s: %s", path, strerror(errno));
        return false;
    }

    size_t size = 0, cap = 4096;
    char *text = malloc(cap);
    if (!text)
        abort();
    for (;;) {
        size += fread(text + size, 1, cap - size - 1, f);
        if (size < cap - 1)
            break;
        cap *= 2;
        text = realloc(text, cap);
        if (!text)
            abort();
    }
    bool read_failed = ferror(f) != 0;
    fclose(f);
    text[size] = '\0';

    char detail[200] = "";
    bool ok = false;
    if (read_failed)
        snprintf(err, errlen, "%s: could not be read", path);
    else if (strlen(text) != size)
        snprintf(err, errlen, "%s: not a text file", path);
    else if (!(ok = line_parse(text, line, detail, sizeof detail)))
        snprintf(err, errlen, "%s: %s", path, detail);

    free(text);
    return ok;
}

void line_free(Line *line)
{
    for (int i = 0; i < line->n_stations; i++)
        free(line->stations[i].name);
    for (int i = 0; i < line->n_services; i++)
        free(line->services[i].name);
    free(line->stations);
    free(line->services);
    memset(line, 0, sizeof *line);
}

static int find_service(const Line *line, const char *who, char *err, size_t errlen)
{
    for (int i = 0; i < line->n_services; i++)
        if (strcasecmp(line->services[i].name, who) == 0)
            return i;

    int departure;
    if (!parse_clock(who, &departure)) {
        snprintf(err, errlen, "no service called \"%s\"", who);
        return -1;
    }

    int found = -1;
    for (int i = 0; i < line->n_services; i++) {
        if (line->services[i].departure != departure)
            continue;
        if (found < 0) {
            found = i;
            continue;
        }

        char clock[CLOCK_LEN];
        format_clock(departure, clock);
        int n = snprintf(err, errlen, "more than one service leaves at %s; name one of", clock);
        const char *sep = ": ";
        for (int j = 0; j < line->n_services && n > 0 && (size_t)n < errlen; j++) {
            const Service *sv = &line->services[j];
            if (sv->departure != departure)
                continue;
            n += snprintf(err + n, errlen - (size_t)n, "%s%s (from %s)", sep, sv->name,
                          line->stations[sv->from].name);
            sep = ", ";
        }
        return -1;
    }
    if (found < 0)
        snprintf(err, errlen, "no service leaves at %s", who);
    return found;
}

bool line_apply_hold(const Line *line, const char *spec, int *holds, char *err, size_t errlen)
{
    const char *eq = strrchr(spec, '=');
    if (!eq || eq == spec) {
        snprintf(err, errlen, "expected SERVICE=MINUTES, got \"%s\"", spec);
        return false;
    }

    char who[64];
    snprintf(who, sizeof who, "%.*s", (int)(eq - spec), spec);

    char *end;
    long minutes = strtol(eq + 1, &end, 10);
    if (end == eq + 1 || *end != '\0' || minutes < 0 || minutes > MAX_HOLD_MINUTES) {
        snprintf(err, errlen, "hold for %s must be a whole number of minutes from 0 to %d", who,
                 MAX_HOLD_MINUTES);
        return false;
    }

    int service = find_service(line, who, err, errlen);
    if (service < 0)
        return false;
    holds[service] = (int)minutes;
    return true;
}
