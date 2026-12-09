#ifndef RAIL_RENDER_H
#define RAIL_RENDER_H

#include "report.h"

#include <cairo.h>

/* Minutes shown before the first departure and after the last arrival. */
#define VIEW_MARGIN_MINUTES 2

/* The span of time worth showing for a scenario. */
void render_view_range(const Scenario *sc, int *start, int *end);

/* Draws the track with the trains where they are at `minute`, and below it
 * the time-distance graph of the booked and actual runs. */
void render_scene(cairo_t *cr, double width, double height, const Scenario *sc, double minute);

/* Where a time and a distance along the line fall on the graph that
 * render_scene draws at this size. */
void render_graph_point(double width, double height, const Scenario *sc, double minute, double km, double *x,
                        double *y);

void render_train_colour(int train, double rgb[3]);

#endif
