#include "touch.h"

#include <math.h>
#include <string.h>

void ad_touch_init(ad_touch *t, float slop) {
  memset(t, 0, sizeof *t);
  t->slop = slop;
}

static int find(const ad_touch *t, int64_t id) {
  for (int i = 0; i < t->n; i++)
    if (t->f[i].id == id) return i;
  return -1;
}

/* The centre of the first two fingers (or the only one). */
static void centre(const ad_touch *t, float *x, float *y) {
  if (t->n >= 2) {
    *x = (t->f[0].x + t->f[1].x) * 0.5f;
    *y = (t->f[0].y + t->f[1].y) * 0.5f;
  } else if (t->n == 1) {
    *x = t->f[0].x;
    *y = t->f[0].y;
  } else {
    *x = *y = 0;
  }
}

void ad_touch_down(ad_touch *t, int64_t id, float x, float y, uint64_t now_ms, bool on_cell, ad_touch_out *out) {
  if (find(t, id) >= 0 || t->n >= AD_TOUCH_MAX_FINGERS) return;
  t->f[t->n].id = id;
  t->f[t->n].x = x;
  t->f[t->n].y = y;
  t->n++;
  if (t->n == 1) {
    t->x0 = t->lx = x;
    t->y0 = t->ly = y;
    t->t0 = now_ms;
    t->mode = on_cell ? AD_TOUCH_CELL : AD_TOUCH_PENDING;
    out->has_pointer = true;
    out->x = x;
    out->y = y;
    if (on_cell) out->press = true;
    return;
  }
  /* A second finger: whatever the first one was doing stops. */
  if (t->mode == AD_TOUCH_CELL) out->cancel = true;
  t->mode = AD_TOUCH_MULTI;
  centre(t, &t->lx, &t->ly);
  out->has_pointer = true;
  out->x = t->lx;
  out->y = t->ly;
}

void ad_touch_move(ad_touch *t, int64_t id, float x, float y, ad_touch_out *out) {
  const int i = find(t, id);
  if (i < 0) return;
  t->f[i].x = x;
  t->f[i].y = y;
  switch (t->mode) {
    case AD_TOUCH_CELL:
    case AD_TOUCH_DONE:
      out->has_pointer = true;
      out->x = x;
      out->y = y;
      break;
    case AD_TOUCH_PENDING:
      if (hypotf(x - t->x0, y - t->y0) > t->slop) {
        t->mode = AD_TOUCH_SCROLL; /* from here on, scroll; no jump for the distance already moved */
        t->lx = x;
        t->ly = y;
        out->has_pointer = true;
        out->x = x;
        out->y = y;
      }
      break;
    case AD_TOUCH_SCROLL:
      out->pan_x += x - t->lx;
      out->pan_y += y - t->ly;
      t->lx = x;
      t->ly = y;
      out->has_pointer = true;
      out->x = x;
      out->y = y;
      break;
    case AD_TOUCH_MULTI: {
      float cx, cy;
      centre(t, &cx, &cy);
      out->pan_x += cx - t->lx;
      out->pan_y += cy - t->ly;
      t->lx = cx;
      t->ly = cy;
      out->has_pointer = true;
      out->x = cx;
      out->y = cy;
      break;
    }
    case AD_TOUCH_IDLE: break;
  }
}

void ad_touch_up(ad_touch *t, int64_t id, bool cancelled, ad_touch_out *out) {
  const int i = find(t, id);
  if (i < 0) return;
  const float ux = t->f[i].x, uy = t->f[i].y;
  for (int j = i; j + 1 < t->n; j++) t->f[j] = t->f[j + 1];
  t->n--;
  if (t->n > 0) {
    if (t->mode == AD_TOUCH_MULTI) {
      /* the remaining finger carries on scrolling, from where it is */
      centre(t, &t->lx, &t->ly);
    }
    return;
  }
  switch (t->mode) {
    case AD_TOUCH_CELL:
    case AD_TOUCH_DONE:
      if (cancelled) out->cancel = true;
      else out->release = true;
      out->has_pointer = true;
      out->x = ux;
      out->y = uy;
      break;
    case AD_TOUCH_PENDING:
      if (!cancelled) {
        /* a tap: the press and the release arrive together, where it landed */
        out->press = true;
        out->release = true;
        out->has_pointer = true;
        out->x = t->x0;
        out->y = t->y0;
      }
      break;
    default: break;
  }
  out->drop_pointer = true;
  t->mode = AD_TOUCH_IDLE;
}

uint64_t ad_touch_held_ms(const ad_touch *t, uint64_t now_ms) {
  return (t->n > 0 && now_ms >= t->t0) ? now_ms - t->t0 : 0;
}

void ad_touch_consume(ad_touch *t) {
  if (t->mode == AD_TOUCH_CELL) t->mode = AD_TOUCH_DONE;
}

bool ad_touch_active(const ad_touch *t) { return t->n > 0; }
