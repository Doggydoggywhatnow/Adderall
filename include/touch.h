/* Finger gestures, as plain maths with no SDL, so they are covered by tests.
 *
 * A phone has no mouse, no right button and no wheel, so fingers are turned
 * into the same few things the rest of the program already understands:
 *
 *   one finger on a cell      press at once; lifting it is the release. Moving
 *                             across cells is the measure tool, and a long hold
 *                             without moving is the "skip" (the right button).
 *   one finger anywhere else  a tap (press and release together, when the
 *                             finger lifts) or, if it moves, a scroll.
 *   two fingers               scroll, anywhere; any press in progress is
 *                             cancelled without changing a cell.
 *
 * Nothing here fills a cell by dragging: a drag over cells only ever measures. */
#ifndef ADDERALL_TOUCH_H
#define ADDERALL_TOUCH_H

#include <stdbool.h>
#include <stdint.h>

#define AD_TOUCH_MAX_FINGERS 4
#define AD_TOUCH_LONG_PRESS_MS 450

typedef enum {
  AD_TOUCH_IDLE = 0,
  AD_TOUCH_CELL,    /* one finger down on a cell: the press was already sent */
  AD_TOUCH_PENDING, /* one finger down elsewhere: a tap or a scroll, not yet known */
  AD_TOUCH_SCROLL,  /* that finger moved: it is scrolling */
  AD_TOUCH_MULTI,   /* two or more fingers: scrolling */
  AD_TOUCH_DONE     /* the gesture was used up (a long press); waiting for the finger to lift */
} ad_touch_mode;

typedef struct {
  ad_touch_mode mode;
  int n;
  struct {
    int64_t id;
    float x, y;
  } f[AD_TOUCH_MAX_FINGERS];
  float x0, y0;     /* where the first finger went down */
  float lx, ly;     /* the point the scroll is measured from */
  uint64_t t0;      /* when it went down, in milliseconds */
  float slop;       /* how far a finger may wander and still be a tap, in pixels */
} ad_touch;

/* What happened, to be handed to the interface. Zero it, call the touch_*
 * functions for a batch of events, then read it. */
typedef struct {
  bool has_pointer;    /* the pointer is now at x, y */
  float x, y;
  bool press;          /* a left press at x, y */
  bool release;        /* the left button came up */
  bool cancel;         /* forget any press in progress, without releasing it */
  bool drop_pointer;   /* the last finger lifted: nothing is under the pointer any more */
  float pan_x, pan_y;  /* scrolling, in pixels, content following the finger */
} ad_touch_out;

void ad_touch_init(ad_touch *t, float slop);

/* `on_cell`: the finger landed on a cell that can be pressed. */
void ad_touch_down(ad_touch *t, int64_t id, float x, float y, uint64_t now_ms, bool on_cell, ad_touch_out *out);
void ad_touch_move(ad_touch *t, int64_t id, float x, float y, ad_touch_out *out);
/* Lifting, or the system taking the touch away (`cancelled`). */
void ad_touch_up(ad_touch *t, int64_t id, bool cancelled, ad_touch_out *out);

/* How long the first finger has been down. */
uint64_t ad_touch_held_ms(const ad_touch *t, uint64_t now_ms);

/* A long press has been acted on: the lift that follows is not a click. */
void ad_touch_consume(ad_touch *t);

/* Is a finger down? */
bool ad_touch_active(const ad_touch *t);

#endif
