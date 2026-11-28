#include "touch.h"
#include "test.h"

static ad_touch_out run_down(ad_touch *t, int id, float x, float y, bool on_cell) {
  ad_touch_out o = {0};
  ad_touch_down(t, id, x, y, 1000, on_cell, &o);
  return o;
}
static ad_touch_out run_move(ad_touch *t, int id, float x, float y) {
  ad_touch_out o = {0};
  ad_touch_move(t, id, x, y, &o);
  return o;
}
static ad_touch_out run_up(ad_touch *t, int id) {
  ad_touch_out o = {0};
  ad_touch_up(t, id, false, &o);
  return o;
}

int main(void) {
  ad_touch t;

  /* A tap on a cell: the press is sent at once, the lift is the release. */
  ad_touch_init(&t, 10);
  ad_touch_out o = run_down(&t, 1, 100, 200, true);
  CHECK(o.press && !o.release && o.has_pointer);
  CHECK(o.x == 100 && o.y == 200);
  o = run_up(&t, 1);
  CHECK(o.release && !o.press && !o.cancel && o.drop_pointer);
  CHECK(!ad_touch_active(&t));

  /* Moving a finger that is on a cell only moves the pointer: that is the
   * measure tool, never a scroll, and never a press of its own. */
  ad_touch_init(&t, 10);
  run_down(&t, 1, 100, 200, true);
  o = run_move(&t, 1, 300, 210);
  CHECK(o.has_pointer && o.x == 300 && o.pan_x == 0 && o.pan_y == 0 && !o.press);
  o = run_up(&t, 1);
  CHECK(o.release && o.x == 300);

  /* A tap elsewhere (a button, say): nothing until the finger lifts, then the
   * press and release arrive together where it landed. */
  ad_touch_init(&t, 10);
  o = run_down(&t, 7, 50, 60, false);
  CHECK(!o.press && !o.release && o.has_pointer);
  o = run_move(&t, 7, 53, 62); /* a wobble inside the slop */
  CHECK(o.pan_x == 0 && o.pan_y == 0);
  o = run_up(&t, 7);
  CHECK(o.press && o.release && o.x == 50 && o.y == 60 && o.drop_pointer);

  /* A drag elsewhere scrolls, and is not a tap. */
  ad_touch_init(&t, 10);
  run_down(&t, 1, 100, 400, false);
  o = run_move(&t, 1, 100, 380); /* leaves the slop: scrolling starts here, with no jump */
  CHECK(o.pan_y == 0 && t.mode == AD_TOUCH_SCROLL);
  o = run_move(&t, 1, 100, 340);
  CHECK(o.pan_y == -40 && o.pan_x == 0);
  o = run_move(&t, 1, 130, 340);
  CHECK(o.pan_x == 30 && o.pan_y == 0);
  o = run_up(&t, 1);
  CHECK(!o.press && !o.release && o.drop_pointer);

  /* Two fingers scroll anywhere and cancel a press that was in progress. */
  ad_touch_init(&t, 10);
  o = run_down(&t, 1, 100, 100, true);
  CHECK(o.press);
  o = run_down(&t, 2, 200, 100, true);
  CHECK(o.cancel && !o.press && !o.release);
  o = run_move(&t, 1, 90, 100);
  CHECK(o.pan_x == -5); /* the centre moved half as far as that finger */
  o = run_move(&t, 2, 190, 100);
  CHECK(o.pan_x == -5);
  o = run_up(&t, 2);
  CHECK(!o.release && !o.press && !o.drop_pointer);
  o = run_move(&t, 1, 80, 100);
  CHECK(o.pan_x == -10); /* the finger left behind keeps scrolling, with no jump */
  o = run_up(&t, 1);
  CHECK(!o.release && !o.press && !o.cancel && o.drop_pointer);
  CHECK(t.mode == AD_TOUCH_IDLE);

  /* Two fingers that land on empty space never tap. */
  ad_touch_init(&t, 10);
  run_down(&t, 1, 10, 10, false);
  o = run_down(&t, 2, 30, 10, false);
  CHECK(!o.cancel && t.mode == AD_TOUCH_MULTI);
  run_up(&t, 2);
  o = run_up(&t, 1);
  CHECK(!o.press && !o.release);

  /* A long press is acted on once, and the lift that follows is only a
   * release, so the cell is not changed twice. */
  ad_touch_init(&t, 10);
  run_down(&t, 1, 100, 100, true);
  CHECK(ad_touch_held_ms(&t, 1100) == 100);
  CHECK(ad_touch_held_ms(&t, 1000 + AD_TOUCH_LONG_PRESS_MS) >= AD_TOUCH_LONG_PRESS_MS);
  ad_touch_consume(&t);
  CHECK(t.mode == AD_TOUCH_DONE);
  o = run_move(&t, 1, 400, 100);
  CHECK(o.pan_x == 0);
  o = run_up(&t, 1);
  CHECK(o.release && !o.press);

  /* The system taking a touch away is never a click. */
  ad_touch_init(&t, 10);
  run_down(&t, 1, 5, 5, false);
  o = (ad_touch_out){0};
  ad_touch_up(&t, 1, true, &o);
  CHECK(!o.press && !o.release && o.drop_pointer);
  ad_touch_init(&t, 10);
  run_down(&t, 1, 5, 5, true);
  o = (ad_touch_out){0};
  ad_touch_up(&t, 1, true, &o);
  CHECK(o.cancel && !o.release);

  /* Unknown fingers and a crowd are ignored politely. */
  ad_touch_init(&t, 10);
  o = run_move(&t, 99, 1, 1);
  CHECK(!o.has_pointer);
  o = run_up(&t, 99);
  CHECK(!o.drop_pointer);
  for (int i = 0; i < 10; i++) run_down(&t, i, (float)i, 0, false);
  CHECK(t.n == AD_TOUCH_MAX_FINGERS);

  TEST_DONE();
}
