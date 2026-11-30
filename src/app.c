/* Adderall: window, event loop, screens. */
#include "app.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board.h"
#include "date.h"
#include "gfx.h"
#include "map.h"
#include "measure.h"
#include "model.h"
#include "store.h"
#include "touch.h"
#include "tz.h"
#include "ui.h"

#ifdef __ANDROID__
#include "android.h"
#endif

typedef enum { SCREEN_BOARD, SCREEN_FATAL, SCREEN_FIRST } Screen;

enum {
  ID_FATAL_FOLDER = 1, ID_FATAL_COPY, ID_FATAL_BACKUP, ID_FATAL_QUIT, ID_NOTICE_OK, ID_ERR_RETRY,
  ID_HABIT_BTN, ID_SETTINGS_BTN,
  ID_POP_CLOSE, ID_POP_NAME, ID_POP_ADD, ID_POP_CANCEL,
  ID_FIRST_NAME, ID_FIRST_HORIZ, ID_FIRST_VERT, ID_FIRST_START, ID_FIRST_SKIP,
  ID_SET_CLOSE, ID_MAP_USE, ID_MAP_CANCEL, ID_MAP_PREV, ID_MAP_NEXT, ID_MAP_AREA,
  ID_SETUP_DONE,
  ID_SET_BASE = 3000, /* + row * 16 + k */
  ID_BACK_BASE = 5000, /* + which * 8 + k */
  ID_HABIT_ROWS = 1000 /* + habit * 16 + k */
};

typedef enum { EDIT_NONE, EDIT_RENAME, EDIT_SYMBOL, EDIT_DELETE } EditMode;

typedef struct {
  SDL_Window *win;
  SDL_Renderer *ren;
  gfx g;
  ui_state ui;
  ad_model model;
  ad_store store;
  bool store_open;
  ad_view view;
  char bundled_font[1100];
  char zoneinfo_dir[1100];
  ad_zone_info *zones;
  int nzones;
  ad_tz *tz;
  char tz_name[64]; /* the zone in use (the setting, or the computer's own) */
  Screen screen;
  char fatal_title[120];
  char fatal_text[1200];
  bool fatal_can_backup;
  char notice[400];     /* something to tell the person, until dismissed */
  char save_error[400]; /* the last save failed: shown until a save works */
  bool quit;
  ad_rect banner_rect;  /* where the banner was drawn last frame (clicks there are not for the board) */
  bool modal;           /* a pop-up is open: the board does not react */
  bool redraw;          /* draw once more right away (a pop-up changed size) */

  /* the focused cell, for the keyboard */
  bool cell_focus;
  int focus_row;        /* board row */
  ad_day focus_day;
  bool kb_visible;      /* draw the focus ring (the keyboard is in use) */

  /* the measure tool: a press on a cell starts a drag; a drag across cells measures, a plain click fills or skips */
  bool drag_active;
  int drag_button;
  int drag_row;         /* board row of the habit being measured */
  ad_day drag_a, drag_b;
  bool dragged;

  /* the habit pop-up */
  bool popup_open;
  EditMode edit;
  int edit_habit;
  char edit_buf[AD_NAME_MAX_BYTES + 8];
  char new_name[AD_NAME_MAX_BYTES + 8];
  char popup_msg[200];
  bool full_prompt;               /* "the board is full": choose one to archive or delete */
  char pending_name[AD_NAME_MAX_BYTES + 8];
  float popup_scroll, popup_content_h;
  ad_rect popup_rect;

  /* settings */
  bool settings_open;
  float set_scroll, set_content_h;
  int capture_action;   /* hotkey being changed (-1 none) */
  bool capture_add;
  char set_msg[200];
  uint32_t font_event;  /* posted by the file chooser */
  uint32_t export_event; /* posted by the "save a copy" chooser (Android) */

  /* the time zone map */
  bool map_open;
  ad_map map;
  bool map_loaded;
  SDL_Texture *map_tex, *map_hl;
  int map_tex_w, map_hl_q;
  int *zone_std;        /* standard offset of each zone, quarter hours */
  int *zone_order;      /* zone indices sorted by offset, then name */
  int map_sel;          /* selected zone index, -1 none */
  ad_rect map_rect;

  /* smooth scrolling (off when motion is reduced) */
  bool anim_on;
  float anim_from, anim_to;
  Uint64 anim_t0;

  /* starting a habit in the past */
  int new_back, pending_back, first_back; /* days before today */

  /* first launch */
  char first_name[AD_NAME_MAX_BYTES + 8];
  ad_layout first_layout;

  /* fingers (phones): touch.c turns them into clicks, measuring and scrolling */
  bool use_fingers;
  ad_touch touch;
  char tip1[96], tip2[32]; /* a tooltip that stays a moment after a tap, since a finger can't hover */
  float tip_x, tip_y;
  Uint64 tip_until;
  float first_h;        /* height of the welcome panel, from the last frame */
} App;

#define SCROLL_ANIM_MS 170

/* ---- resources and the system ------------------------------------------ */

static bool file_exists(const char *path) {
  SDL_PathInfo info;
  return SDL_GetPathInfo(path, &info) && info.type == SDL_PATHTYPE_FILE;
}

/* Bundled files live in a "data" folder next to the program; when running
 * straight out of a build tree we fall back to the source tree's copy. */
static bool resource_path(const char *rel, char *out, size_t cap) {
#ifdef __ANDROID__
  /* The bundled files travel inside the APK; android.c unpacks them once into
   * the app's own private folder, where the rest of the program can open them. */
  static char root[AD_PATH_MAX];
  static int state; /* 0 not tried, 1 ready, -1 failed */
  if (state == 0) state = android_resource_root(root, sizeof root) ? 1 : -1;
  if (state < 0) return false;
  SDL_snprintf(out, cap, "%sdata/%s", root, rel);
  return file_exists(out);
#endif
  const char *base = SDL_GetBasePath();
  if (base) {
    SDL_snprintf(out, cap, "%sdata/%s", base, rel);
    if (file_exists(out)) return true;
  }
#ifdef ADDERALL_SOURCE_DATA_DIR
  SDL_snprintf(out, cap, "%s/%s", ADDERALL_SOURCE_DATA_DIR, rel);
  if (file_exists(out)) return true;
#endif
  return false;
}

#ifdef __ANDROID__
static void export_data(App *a);
#endif

/* ---- time ---------------------------------------------------------------- */

/* Use the zone named in the settings, or else the computer's own. */
static void apply_timezone(App *a) {
  const char *want = a->model.settings.timezone;
  char sys[96];
  ad_tz *tz = NULL;
  if (want[0]) tz = ad_tz_load(a->zoneinfo_dir, want);
  if (tz) {
    SDL_snprintf(a->tz_name, sizeof a->tz_name, "%s", want);
  } else {
    if (want[0]) SDL_snprintf(a->notice, sizeof a->notice, "The time zone \"%s\" in your data file is not one Adderall knows, so your computer's time zone is used for now.", want);
    ad_tz_detect_system(a->zoneinfo_dir, a->zones, a->nzones, sys, sizeof sys);
    tz = ad_tz_load(a->zoneinfo_dir, sys);
    if (!tz) tz = ad_tz_load(a->zoneinfo_dir, "UTC");
    SDL_snprintf(a->tz_name, sizeof a->tz_name, "%s", sys);
  }
  if (a->tz) ad_tz_free(a->tz);
  a->tz = tz;
}

static ad_day clock_day(const App *a) {
  return ad_tz_day(a->tz, ad_plat_now(), a->model.settings.daystart);
}

/* Called every frame: today changes when the day rolls over. */
static void update_clock(App *a, bool *saved_needed) {
  if (!a->tz) return;
  if (ad_model_set_clock(&a->model, clock_day(a))) *saved_needed = true;
}

/* file:///path with everything unusual percent-encoded, for opening a folder. */
static void folder_url(const char *path, char *out, size_t cap) {
  size_t n = 0;
  const char *prefix = (path[0] == '/') ? "file://" : "file:///";
  for (const char *p = prefix; *p && n + 1 < cap; p++) out[n++] = *p;
  for (const char *p = path; *p && n + 4 < cap; p++) {
    const unsigned char c = (unsigned char)*p;
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/' || c == '-' || c == '_' || c == '.' || c == '~' || c == ':') {
      out[n++] = (char)c;
    } else if (c == '\\') {
      out[n++] = '/';
    } else {
      n += (size_t)SDL_snprintf(out + n, cap - n, "%%%02X", c);
    }
  }
  out[n] = 0;
}

static void open_data_folder(App *a) {
  char url[AD_PATH_MAX * 3];
  folder_url(a->store.dir, url, sizeof url);
  if (!SDL_OpenURL(url)) SDL_snprintf(a->notice, sizeof a->notice, "Could not open the folder. It is at:\n%s", a->store.dir);
}

static void copy_data_path(App *a) {
  if (SDL_SetClipboardText(a->store.path)) SDL_snprintf(a->notice, sizeof a->notice, "Copied the path of your data file.");
}

/* ---- saving ------------------------------------------------------------ */

static void commit(App *a) {
  if (!a->store_open) return;
  char msg[300];
  if (ad_store_save(&a->store, &a->model, msg, sizeof msg)) a->save_error[0] = 0;
  else SDL_snprintf(a->save_error, sizeof a->save_error, "Could not save: %s", msg);
}

/* Make the window match the settings: look, scale, font. */
static void apply_settings(App *a) {
  const ad_settings *st = &a->model.settings;
  gfx_set_theme(&a->g, st->dark, st->high_contrast);
  gfx_set_ui_scale(&a->g, st->scale / 100.0f);
  if (!gfx_set_font(&a->g, a->bundled_font, st->font, st->textsize) && a->g.font_error[0] == 0)
    SDL_snprintf(a->g.font_error, sizeof a->g.font_error, "Could not load a font.");
  if (a->g.font_error[0]) {
    SDL_snprintf(a->notice, sizeof a->notice, "%s", a->g.font_error);
    a->g.font_error[0] = 0;
  }
  a->redraw = true;
}

/* ---- smooth scrolling ------------------------------------------------------ */

static void scroll_cancel(App *a) { a->anim_on = false; }

/* Scroll to a day (centred, or just into view). Slides unless motion is reduced. */
static void scroll_to_day(App *a, ad_day day, bool center) {
  ad_view *v = &a->view;
  const float old = v->scroll;
  if (center) ad_view_center_on(v, day);
  else ad_view_ensure_visible(v, day);
  const float target = v->scroll;
  if (a->model.settings.reduced_motion || fabsf(target - old) < 1.0f) {
    a->anim_on = false;
    return;
  }
  v->scroll = old;
  a->anim_on = true;
  a->anim_from = old;
  a->anim_to = target;
  a->anim_t0 = SDL_GetTicks();
}

/* Advance the slide; true while it is still moving. */
static bool scroll_step(App *a) {
  if (!a->anim_on) return false;
  float t = (float)(SDL_GetTicks() - a->anim_t0) / SCROLL_ANIM_MS;
  if (t >= 1.0f) {
    a->view.scroll = a->anim_to;
    a->anim_on = false;
    return false;
  }
  t = 1.0f - (1.0f - t) * (1.0f - t); /* ease out */
  a->view.scroll = a->anim_from + (a->anim_to - a->anim_from) * t;
  return true;
}

/* ---- board drawing ----------------------------------------------------- */

static float line_px(const App *a) {
  const float p = a->view.pitch;
  return fmaxf(1.0f, roundf(p * (a->g.high_contrast ? 0.07f : 0.04f)));
}

static void draw_cell(App *a, ad_rect r, ad_state st, bool is_today, bool hover, bool focus) {
  gfx *g = &a->g;
  const float p = r.w;
  const float s = roundf(p * 0.62f); /* the cell itself */
  const float cx = r.x + p * 0.5f, cy = r.y + p * 0.5f;
  const float lw = line_px(a);
  if (hover) gfx_fill_rect(g, g->theme.faint, cx - s / 2, cy - s / 2, s, s);
  if (is_today) {
    const float big = roundf(p * 0.94f);
    gfx_mask(g, GFX_MASK_SQUIRCLE, 0, (int)lroundf(lw * 1.6f * 4), cx - big / 2, cy - big / 2, big, g->theme.fg);
  }
  gfx_mask(g, GFX_MASK_SQUARE, 0, (int)lroundf(lw * 4), cx - s / 2, cy - s / 2, s, g->theme.fg);
  if (st == AD_FILLED) {
    const float d = roundf(s * 0.66f);
    gfx_mask(g, GFX_MASK_DOT, 100, 0, cx - d / 2, cy - d / 2, d, g->theme.fg);
  } else if (st == AD_SKIPPED) {
    gfx_mask(g, GFX_MASK_SLASH, 0, (int)lroundf(lw * 4), cx - s / 2, cy - s / 2, s, g->theme.fg);
  }
  if (focus) {
    const float f = roundf(s + lw * 4);
    gfx_stroke_rect(g, g->theme.fg, roundf(cx - f / 2), roundf(cy - f / 2), f, f, lw);
  }
}

/* A habit's symbol cell: a solid square with the symbol knocked out of it. */
static void symbol_cell(App *a, float x, float y, float size, ad_symbol sym) {
  gfx *g = &a->g;
  gfx_fill_rect(g, g->theme.fg, roundf(x), roundf(y), roundf(size), roundf(size));
  const float m = roundf(size * 0.72f);
  gfx_mask(g, GFX_MASK_SYMBOL, (int)sym, 0, x + (size - m) * 0.5f, y + (size - m) * 0.5f, m, g->theme.bg);
}

static void draw_label_cell(App *a, ad_rect r, ad_symbol sym) {
  const float s = roundf(r.w * 0.62f);
  symbol_cell(a, r.x + (r.w - s) * 0.5f, r.y + (r.h - s) * 0.5f, s, sym);
}

static void format_long_date(ad_day d, char *out, size_t cap) {
  int y, m, dd;
  ad_day_to_ymd(d, &y, &m, &dd);
  SDL_snprintf(out, cap, "%s %d %s %d", ad_weekday_name(ad_day_weekday(d)), dd, ad_month_name(m), y);
}

/* The habits on the board, in order: board row -> habit index. */
static int board_habits(const App *a, int out[AD_MAX_BOARD]) {
  int n = 0;
  for (int i = 0; i < a->model.n_habits && n < AD_MAX_BOARD; i++)
    if (!a->model.habits[i].archived) out[n++] = i;
  return n;
}

static float corner_bar_h(const App *a) { return 64 * a->g.scale; }

static void layout_view(App *a) {
  gfx *g = &a->g;
  int w, h;
  gfx_view_size(&a->g, &w, &h);
  const float margin = 28 * g->scale;
  ad_view *v = &a->view;
  int bh[AD_MAX_BOARD];
  const int nb = board_habits(a, bh);
  v->layout = a->model.settings.layout;
  v->x = margin;
  v->y = margin;
  v->w = w - 2 * margin;
  v->h = h - margin - corner_bar_h(a);
  v->pitch = roundf(46 * g->scale);
  v->head_h = roundf(gfx_text_height(g) + 10 * g->scale);
  /* shrink the cells a little if the rows would not fit in a short window */
  if (v->layout == AD_LAYOUT_HORIZONTAL && nb > 0) {
    const float avail = v->h - v->head_h;
    if (nb * v->pitch > avail) v->pitch = fmaxf(roundf(avail / nb), roundf(26 * g->scale));
  }
  v->rows = nb;
  v->origin = a->model.today;
  for (int i = 0; i < nb; i++)
    if (a->model.habits[bh[i]].start < v->origin) v->origin = a->model.habits[bh[i]].start;
  v->last = a->model.today + AD_HORIZON_DAYS;
  ad_view_update(v);
}

static void click_cell(App *a, int habit, ad_day day, bool left) {
  /* Sealed days (older than three days ago) simply ignore the click (the data layer refuses it anyway). */
  const ad_result r = left ? ad_model_toggle_fill(&a->model, habit, day) : ad_model_toggle_skip(&a->model, habit, day);
  if (r == AD_OK) commit(a);
}

/* ---- the measure tool's tooltip --------------------------------------------- */

static void draw_measure_tooltip(App *a, const ad_measure m) {
  gfx *g = &a->g;
  ui_state *u = &a->ui;
  char lines[4][96];
  int n = 0;
  SDL_snprintf(lines[n++], sizeof lines[0], "%d %s", m.cells, m.cells == 1 ? "cell" : "cells");
  char counts[96];
  SDL_snprintf(counts, sizeof counts, "%d filled, %d skipped, %d empty", m.filled, m.skipped, m.empty);
  if (m.ahead) SDL_snprintf(counts + strlen(counts), sizeof counts - strlen(counts), ", %d ahead", m.ahead);
  SDL_strlcpy(lines[n++], counts, sizeof lines[0]);
  if (m.longest > 0) {
    if (m.streaks > 1) SDL_snprintf(lines[n++], sizeof lines[0], "Longest streak: %d (%d streaks)", m.longest, m.streaks);
    else SDL_snprintf(lines[n++], sizeof lines[0], "Longest streak: %d", m.longest);
  } else {
    SDL_strlcpy(lines[n++], "No streak in here", sizeof lines[0]);
  }
  if (m.percent >= 0) SDL_snprintf(lines[n++], sizeof lines[0], "%d%% filled", m.percent);
  else SDL_strlcpy(lines[n++], "Nothing here has happened yet", sizeof lines[0]);

  gfx_text_scale(g, 1.3f);
  const float pad = 12 * g->scale, lh = gfx_text_height(g);
  float w = 0;
  for (int i = 0; i < n; i++) {
    const float tw = gfx_text_width(g, lines[i]);
    if (tw > w) w = tw;
  }
  const float bw = w + 2 * pad, bh = lh * n + 2 * pad;
  int W, H;
  gfx_view_size(&a->g, &W, &H);
  /* up and to the right of the pointer, so the cells being measured stay visible */
  float x = u->mx + 18 * g->scale, y = u->my - bh - 14 * g->scale;
  if (u->touch) {
    /* a finger covers what is under it, so the numbers sit well above it */
    x = u->mx - bw * 0.5f;
    y = u->my - bh - 64 * g->scale;
  }
  if (x + bw > W - 4) x = u->touch ? W - bw - 4 : u->mx - bw - 18 * g->scale;
  if (x < 4) x = 4;
  if (y < 4) y = u->my + (u->touch ? 70 : 22) * g->scale;
  if (y + bh > H - 4) y = H - bh - 4;
  gfx_fill_rect(g, g->theme.bg, x, y, bw, bh);
  gfx_stroke_rect(g, g->theme.fg, x, y, bw, bh, fmaxf(1.0f, u->line * 1.5f));
  for (int i = 0; i < n; i++) gfx_text(g, lines[i], x + pad, y + pad + i * lh, i == 0 ? g->theme.fg : (i == n - 1 ? g->theme.fg : g->theme.dim));
  gfx_text_scale(g, 1.0f);
}

static void board_frame(App *a) {
  gfx *g = &a->g;
  ui_state *u = &a->ui;
  ad_view *v = &a->view;
  layout_view(a);
  int bh[AD_MAX_BOARD];
  const int nb = board_habits(a, bh);
  const bool live = !a->modal; /* the board reacts to the mouse and wheel */

  if (nb == 0) {
    const char *msg = "No habits yet. Use the Habits button, bottom-left, to add one.";
    gfx_text_center(g, msg, v->x, v->y, v->w, v->h, g->theme.dim);
    return;
  }

  /* scrolling */
  if (scroll_step(a)) a->redraw = true;
  if (live && (u->wheel_x != 0 || u->wheel_y != 0) && !ad_rect_has(a->banner_rect, u->mx, u->my)) {
    scroll_cancel(a);
    const float step = v->pitch * 1.5f;
    if (v->layout == AD_LAYOUT_HORIZONTAL) v->scroll += (u->wheel_x != 0 ? u->wheel_x : -u->wheel_y) * step;
    else v->scroll += -u->wheel_y * step;
    ad_view_update(v);
  }
  /* a finger dragging the dates or the symbols, or two fingers anywhere */
  if (live && (u->pan_x != 0 || u->pan_y != 0) && ad_rect_has((ad_rect){v->x, v->y, v->w, v->h}, u->mx, u->my) &&
      !ad_rect_has(a->banner_rect, u->mx, u->my)) {
    scroll_cancel(a);
    v->scroll -= v->layout == AD_LAYOUT_HORIZONTAL ? u->pan_x : u->pan_y;
    ad_view_update(v);
  }

  ad_day first, last;
  ad_view_visible_days(v, &first, &last);
  const ad_model *m = &a->model;

  int hover_row = -1;
  ad_day hover_day = 0;
  bool hover_cell = live && u->mouse_in && ad_view_hit_cell(v, u->mx, u->my, &hover_row, &hover_day);
  if (hover_cell && hover_day < m->habits[bh[hover_row]].start) hover_cell = false;
  if (ad_rect_has(a->banner_rect, u->mx, u->my)) hover_cell = false;

  /* A press on a cell starts a gesture. Letting go on the same cell is a
   * click (fill or skip). Dragging to other cells is the measure tool, and
   * never changes a cell. */
  if (hover_cell && !u->consumed_click && (u->lpress || u->rpress) && !a->drag_active) {
    a->cell_focus = true;
    a->focus_row = hover_row;
    a->focus_day = hover_day;
    a->kb_visible = false;
    u->focus = 0;
    a->drag_active = true;
    a->drag_button = u->lpress ? SDL_BUTTON_LEFT : SDL_BUTTON_RIGHT;
    a->drag_row = hover_row;
    a->drag_a = a->drag_b = hover_day;
    a->dragged = false;
  }
  if (a->drag_active) {
    int hr;
    ad_day hd;
    if (!live || a->drag_row >= nb) {
      a->drag_active = false;
    } else {
      if (u->mouse_in && ad_view_hit_cell(v, u->mx, u->my, &hr, &hd)) {
        const ad_day st = m->habits[bh[a->drag_row]].start;
        a->drag_b = hd < st ? st : hd;
        if (a->drag_b != a->drag_a) a->dragged = true;
      }
      /* A finger can't right-click: holding it still on a cell skips the day instead. */
      if (u->touch && a->use_fingers && !a->dragged && a->drag_button == SDL_BUTTON_LEFT && ad_touch_active(&a->touch) &&
          ad_touch_held_ms(&a->touch, SDL_GetTicks()) >= AD_TOUCH_LONG_PRESS_MS) {
        click_cell(a, bh[a->drag_row], a->drag_a, false);
        ad_touch_consume(&a->touch);
        a->drag_active = false;
      }
      const bool released = a->drag_active && (a->drag_button == SDL_BUTTON_LEFT ? u->lrelease : u->rrelease);
      if (released) {
        if (!a->dragged) click_cell(a, bh[a->drag_row], a->drag_a, a->drag_button == SDL_BUTTON_LEFT);
        a->drag_active = false;
      }
    }
  }
  const bool measuring = a->drag_active && a->dragged;
  const ad_day sel_lo = a->drag_a < a->drag_b ? a->drag_a : a->drag_b;
  const ad_day sel_hi = a->drag_a < a->drag_b ? a->drag_b : a->drag_a;
  if (a->cell_focus && a->focus_row >= nb) a->cell_focus = false;

  /* Cells and headers are clipped so they slide under the symbol column. */
  const bool horiz = v->layout == AD_LAYOUT_HORIZONTAL;
  SDL_Rect clip = {(int)(v->x + (horiz ? v->pitch : 0)), (int)v->y, (int)(v->w - (horiz ? v->pitch : 0)), (int)v->h};
  gfx_clip(g, &clip);
  for (ad_day d = first; d <= last; d++) {
    int y, mo, dd;
    ad_day_to_ymd(d, &y, &mo, &dd);
    ad_rect hr;
    if (!ad_view_cell_rect(v, 0, d, &hr)) continue;
    int chunk, col;
    ad_view_chunk_of(v, d, &chunk, &col);
    /* header text: months (horizontal) or the first day of each line (vertical) */
    const float ty = ad_view_chunk_top(v, chunk) + (v->head_h - gfx_text_height(g)) * 0.5f;
    char buf[48];
    if (horiz && (dd == 1 || d == v->origin)) {
      if (mo == 1 || d == v->origin) SDL_snprintf(buf, sizeof buf, "%s %d", ad_month_short(mo), y);
      else SDL_snprintf(buf, sizeof buf, "%s", ad_month_short(mo));
      gfx_text(g, buf, hr.x + v->pitch * 0.19f, ty, g->theme.dim);
    } else if (!horiz && col == 0) {
      SDL_snprintf(buf, sizeof buf, "%d %s %d", dd, ad_month_short(mo), y);
      gfx_text(g, buf, hr.x + v->pitch * 0.19f, ty, g->theme.dim);
    }
    for (int r = 0; r < v->rows; r++) {
      const ad_habit *h = &m->habits[bh[r]];
      if (d < h->start) continue;
      ad_rect rc;
      ad_view_cell_rect(v, r, d, &rc);
      if (rc.y + rc.h < v->y || rc.y > v->y + v->h) continue;
      if (measuring && r == a->drag_row && d >= sel_lo && d <= sel_hi)
        gfx_fill_rect(g, gfx_alpha(g->theme.fg, g->high_contrast ? 70 : 38), rc.x + 1, rc.y + 1, rc.w - 2, rc.h - 2);
      draw_cell(a, rc, ad_habit_get(h, d), d == m->today, hover_cell && r == hover_row && d == hover_day,
                a->cell_focus && a->kb_visible && u->focus == 0 && r == a->focus_row && d == a->focus_day);
    }
  }
  gfx_clip(g, NULL);

  /* the symbol column */
  for (int c = 0; c < v->chunks; c++) {
    const float top = ad_view_chunk_top(v, c);
    if (top + v->chunk_h < v->y || top > v->y + v->h) continue;
    SDL_Rect lc = {(int)v->x, (int)v->y, (int)v->pitch, (int)v->h};
    gfx_clip(g, &lc);
    for (int r = 0; r < v->rows; r++) {
      ad_rect lr;
      if (ad_view_label_rect(v, r, c, &lr)) draw_label_cell(a, lr, m->habits[bh[r]].symbol);
    }
    gfx_clip(g, NULL);
  }

  /* tooltips */
  int lrow;
  if (measuring) {
    draw_measure_tooltip(a, ad_measure_range(&m->habits[bh[a->drag_row]], sel_lo, sel_hi, m->today));
  } else if (live && u->mouse_in && !u->touch && ad_view_hit_label(v, u->mx, u->my, &lrow)) {
    ui_tooltip(u, m->habits[bh[lrow]].name, NULL, u->mx, u->my);
  } else if (hover_cell && !a->drag_active && !u->touch) {
    char buf[64];
    format_long_date(hover_day, buf, sizeof buf);
    ui_tooltip(u, buf, hover_day == m->today ? "Today" : NULL, u->mx, u->my);
  }

  /* A finger can't hover: a tap on a symbol or a cell shows its tooltip for a moment instead. */
  if (live && u->touch && u->lrelease && !a->dragged) {
    int trow;
    ad_day tday;
    if (ad_view_hit_label(v, u->mx, u->my, &trow)) {
      SDL_strlcpy(a->tip1, m->habits[bh[trow]].name, sizeof a->tip1);
      a->tip2[0] = 0;
      a->tip_until = SDL_GetTicks() + 2500;
    } else if (ad_view_hit_cell(v, u->mx, u->my, &trow, &tday) && tday >= m->habits[bh[trow]].start) {
      format_long_date(tday, a->tip1, sizeof a->tip1);
      SDL_strlcpy(a->tip2, tday == m->today ? "Today" : "", sizeof a->tip2);
      a->tip_until = SDL_GetTicks() + 1800;
    }
    a->tip_x = u->mx;
    a->tip_y = u->my - 84 * g->scale; /* above the finger */
  }
  if (a->tip_until > SDL_GetTicks() && !a->drag_active) {
    ui_tooltip(u, a->tip1, a->tip2[0] ? a->tip2 : NULL, a->tip_x, a->tip_y);
  }

  /* With the keyboard there is no hover, so say what the focused cell is. */
  if (a->cell_focus && a->kb_visible && u->focus == 0 && !a->modal && !ad_model_in_setup(m)) {
    static const char *const STATE[3] = {"empty", "filled", "skipped"};
    char date[64], line[200];
    format_long_date(a->focus_day, date, sizeof date);
    const ad_habit *h = &m->habits[bh[a->focus_row]];
    SDL_snprintf(line, sizeof line, "%s, %s: %s%s", h->name, date, STATE[ad_habit_get(h, a->focus_day)], a->focus_day == m->today ? " (today)" : (ad_model_is_sealed(m, a->focus_day) ? " (sealed)" : (a->focus_day < m->today ? " (can still change)" : "")));
    int W, H;
    gfx_view_size(&a->g, &W, &H);
    gfx_text_center(g, line, 0, H - corner_bar_h(a), (float)W, corner_bar_h(a), g->theme.dim);
  }
}

/* ---- hotkeys ------------------------------------------------------------- */

static bool ad_key_from_event(const ui_key *k, ad_key *out) {
  memset(out, 0, sizeof *out);
  const SDL_Keycode c = k->key;
  if (c >= 'a' && c <= 'z') {
    out->key[0] = (char)(c - 'a' + 'A');
  } else if (c > 32 && c < 127) {
    out->key[0] = (char)c;
  } else if (c == SDLK_RETURN || c == SDLK_KP_ENTER) strcpy(out->key, "Enter");
  else if (c == SDLK_SPACE) strcpy(out->key, "Space");
  else if (c == SDLK_LEFT) strcpy(out->key, "Left");
  else if (c == SDLK_RIGHT) strcpy(out->key, "Right");
  else if (c == SDLK_UP) strcpy(out->key, "Up");
  else if (c == SDLK_DOWN) strcpy(out->key, "Down");
  else if (c == SDLK_TAB) strcpy(out->key, "Tab");
  else if (c == SDLK_ESCAPE) strcpy(out->key, "Escape");
  else if (c == SDLK_BACKSPACE) strcpy(out->key, "Backspace");
  else if (c == SDLK_DELETE) strcpy(out->key, "Delete");
  else if (c == SDLK_HOME) strcpy(out->key, "Home");
  else if (c == SDLK_END) strcpy(out->key, "End");
  else if (c == SDLK_PAGEUP) strcpy(out->key, "PageUp");
  else if (c == SDLK_PAGEDOWN) strcpy(out->key, "PageDown");
  else if (c == SDLK_INSERT) strcpy(out->key, "Insert");
  else if (c >= SDLK_F1 && c <= SDLK_F12) SDL_snprintf(out->key, sizeof out->key, "F%d", (int)(c - SDLK_F1) + 1);
  else return false;
  if (k->mod & SDL_KMOD_CTRL) out->mods |= AD_MOD_CTRL;
  if (k->mod & SDL_KMOD_ALT) out->mods |= AD_MOD_ALT;
  if (k->mod & SDL_KMOD_SHIFT) out->mods |= AD_MOD_SHIFT;
  if (k->mod & SDL_KMOD_GUI) out->mods |= AD_MOD_CMD;
  return true;
}

static ad_binding binding_for(const App *a, ad_action act) {
  if (a->model.settings.hotkey_set[act]) return a->model.settings.hotkey[act];
  return ad_hotkey_default(act);
}

/* Was a key bound to this action pressed? Consumes the key press. */
static bool action_pressed(App *a, ad_action act) {
  ui_state *u = &a->ui;
  const ad_binding b = binding_for(a, act);
  for (int i = 0; i < u->nkeys; i++) {
    ui_key *k = &u->keys[i];
    ad_key ak;
    if (k->used || !ad_key_from_event(k, &ak) || !ad_binding_has(&b, &ak)) continue;
    const bool arrow = act <= AD_ACT_DOWN;
    if (k->repeat && !arrow) continue; /* holding a key down must not toggle cells */
    k->used = true;
    return true;
  }
  return false;
}

/* ---- laying buttons out so they fit a narrow screen -------------------------- */

/* Buttons go left to right and start a new line when the next one would not fit. */
typedef struct {
  float x0, y0, x, y, w, h, gap;
} Flow;

static void flow_begin(Flow *f, float x, float y, float w, float h, float gap) {
  f->x0 = f->x = x;
  f->y0 = f->y = y;
  f->w = w;
  f->h = h;
  f->gap = gap;
}

static ad_rect flow_next(Flow *f, float bw) {
  if (f->x > f->x0 && f->x + bw > f->x0 + f->w + 0.5f) {
    f->x = f->x0;
    f->y += f->h + f->gap;
  }
  ad_rect r = {f->x, f->y, bw, f->h};
  f->x += bw + f->gap;
  return r;
}

static float flow_height(const Flow *f) { return f->y - f->y0 + f->h; }

/* ---- banners and the fatal screen -------------------------------------- */

static void banners_frame(App *a) {
  ui_state *u = &a->ui;
  gfx *g = &a->g;
  a->banner_rect = (ad_rect){0, 0, 0, 0};
  int w, h;
  gfx_view_size(&a->g, &w, &h);
  const float pad = 12 * g->scale;
  const char *text = a->save_error[0] ? a->save_error : (a->notice[0] ? a->notice : NULL);
  if (!text) return;
  const float bw = fminf(w - 2 * pad, 720 * g->scale);
  const float btn_w = 84 * g->scale;
  const float th = ui_wrapped_text(u, text, 0, 0, bw - 3 * pad - btn_w, g->theme.fg, false);
  const float bh = fmaxf(th, 34 * g->scale) + 2 * pad;
  ad_rect r = {(w - bw) * 0.5f, 10 * g->scale, bw, bh};
  a->banner_rect = r;
  ui_panel(u, r);
  ui_wrapped_text(u, text, r.x + pad, r.y + pad, bw - 3 * pad - btn_w, g->theme.fg, true);
  ad_rect b = {r.x + bw - pad - btn_w, r.y + (bh - 34 * g->scale) * 0.5f, btn_w, 34 * g->scale};
  if (a->save_error[0]) {
    if (ui_button(u, ID_ERR_RETRY, b, "Retry", UI_BTN_NORMAL)) commit(a);
  } else if (ui_button(u, ID_NOTICE_OK, b, "OK", UI_BTN_NORMAL)) {
    a->notice[0] = 0;
  }
}

/* "Started earlier?": pick a start day up to ten years back. Returns the height used. */
static float back_row(App *a, float x, float y, float w, int *days, int which) {
  ui_state *u = &a->ui;
  gfx *g = &a->g;
  const float s = g->scale, lh = gfx_text_height(g);
  char buf[96];
  if (*days == 0) {
    SDL_snprintf(buf, sizeof buf, "Started: today");
  } else {
    char d[64];
    format_long_date(a->model.today - *days, d, sizeof d);
    SDL_snprintf(buf, sizeof buf, "Started: %s (%d day%s ago)", d, *days, *days == 1 ? "" : "s");
  }
  gfx_text_fit(g, buf, x, y, w, *days ? g->theme.fg : g->theme.dim);
  static const char *const L[6] = {"-1 day", "-1 week", "-1 month", "+1 day", "+1 week", "+1 month"};
  static const int D[6] = {1, 7, 30, -1, -7, -30};
  const float bh = roundf(34 * s);
  Flow f;
  flow_begin(&f, x, y + lh + 6 * s, w, bh, 6 * s);
  for (int i = 0; i < 6; i++) {
    ad_rect r = flow_next(&f, ui_button_width(u, L[i]) * 0.8f);
    const int next = *days + D[i];
    const int flags = (next < 0 || next > AD_BACKFILL_MAX_DAYS) ? UI_BTN_DISABLED : 0;
    if (ui_button(u, ID_BACK_BASE + which * 8 + i, r, L[i], flags)) *days = next;
  }
  return lh + 6 * s + flow_height(&f);
}

/* Begin setting up a habit with past days: show its first day and its row. */
static void begin_setup(App *a, int habit) {
  int bh[AD_MAX_BOARD];
  const int nb = board_habits(a, bh);
  for (int r = 0; r < nb; r++) {
    if (bh[r] != habit) continue;
    layout_view(a);
    ad_view_center_on(&a->view, a->model.habits[habit].start);
    a->cell_focus = true;
    a->focus_row = r;
    a->focus_day = a->model.habits[habit].start;
    a->kb_visible = false;
  }
}

static void setup_bar_frame(App *a) {
  ui_state *u = &a->ui;
  gfx *g = &a->g;
  int W, H;
  gfx_view_size(&a->g, &W, &H);
  const float s = g->scale;
  const char *name = "";
  for (int i = 0; i < a->model.n_habits; i++)
    if (a->model.habits[i].setup) name = a->model.habits[i].name;
  char text[200];
  SDL_snprintf(text, sizeof text, "Filling in the past for \"%s\": click the days you did it, right-click the ones you skipped. Today and later work as always. Press Done and days older than three days ago are sealed.", name);
  const float bw = ui_button_width(u, "Done");
  const bool narrow = W < 720 * s;
  if (narrow) {
    /* a phone: the sentence across the width, the button under it, all above the two corner buttons */
    const float pwid = W - 16 * s, tw = pwid - 24 * s;
    const float th = ui_wrapped_text(u, text, 0, 0, tw, g->theme.fg, false);
    const float ph = 8 * s + th + 8 * s + 36 * s + 8 * s;
    ad_rect r = {8 * s, H - corner_bar_h(a) - ph - 2 * s, pwid, ph};
    ui_panel(u, r);
    ui_wrapped_text(u, text, r.x + 12 * s, r.y + 8 * s, tw, g->theme.fg, true);
    ad_rect b = {r.x + r.w - 12 * s - bw, r.y + 8 * s + th + 8 * s, bw, 36 * s};
    if (ui_button(u, ID_SETUP_DONE, b, "Done", UI_BTN_PRIMARY)) {
      ad_model_finish_setup(&a->model);
      commit(a);
    }
    return;
  }
  const float avail = W - 2 * (170 * s) - bw - 24 * s;
  const float tw = fmaxf(avail, 160 * s);
  const float th = ui_wrapped_text(u, text, 0, 0, tw, g->theme.fg, false);
  const float ph = fmaxf(th, 36 * s) + 16 * s;
  ad_rect r = {(W - (tw + bw + 40 * s)) * 0.5f, H - ph - 8 * s, tw + bw + 40 * s, ph};
  ui_panel(u, r);
  ui_wrapped_text(u, text, r.x + 12 * s, r.y + 8 * s, tw, g->theme.fg, true);
  ad_rect b = {r.x + r.w - 12 * s - bw, r.y + (ph - 36 * s) * 0.5f, bw, 36 * s};
  if (ui_button(u, ID_SETUP_DONE, b, "Done", UI_BTN_PRIMARY)) {
    ad_model_finish_setup(&a->model);
    commit(a);
  }
}

/* ---- the habit pop-up ---------------------------------------------------- */

typedef enum { ACT_NONE, ACT_ADD, ACT_RENAME_SAVE, ACT_ARCHIVE, ACT_RESTORE, ACT_DELETE, ACT_SYMBOL, ACT_PROMPT_ARCHIVE, ACT_PROMPT_DELETE } ActKind;

typedef struct {
  ActKind kind;
  int habit;
  int symbol;
} Action;

static void popup_close(App *a) {
  a->popup_open = false;
  a->modal = false;
  a->edit = EDIT_NONE;
  a->full_prompt = false;
  a->popup_msg[0] = 0;
  a->ui.focus = 0;
}

static void popup_open_now(App *a) {
  a->popup_open = true;
  a->edit = EDIT_NONE;
  a->full_prompt = false;
  a->popup_msg[0] = 0;
  a->popup_scroll = 0;
  a->ui.focus = ID_POP_NAME;
  a->ui.focus_visible = false;
  a->ui.text[0] = 0; /* the key that opened it must not be typed into the field */
}

static float pop_row_h(App *a) { return fmaxf(roundf(42 * a->g.scale), gfx_text_height(&a->g) + 16 * a->g.scale); }

/* One habit in the list. `mode`: 0 board, 1 archived, 2 "the board is full" prompt. */
static void habit_row(App *a, float x, float *y, float w, int hi, int mode, Action *act) {
  ui_state *u = &a->ui;
  gfx *g = &a->g;
  ad_habit *h = &a->model.habits[hi];
  const float rh = pop_row_h(a), gap = 8 * g->scale;
  const float cell = roundf(rh * 0.72f);
  const int id0 = ID_HABIT_ROWS + hi * 16;
  const bool renaming = a->edit == EDIT_RENAME && a->edit_habit == hi;
  const bool deleting = a->edit == EDIT_DELETE && a->edit_habit == hi;
  const float cy = *y;

  symbol_cell(a, x, cy + (rh - cell) * 0.5f, cell, h->symbol);

  /* the buttons, right to left */
  const char *labels[4];
  int ids[4], kinds[4], n = 0;
  if (renaming) {
    labels[n] = "Save"; ids[n] = id0 + 1; kinds[n++] = ACT_RENAME_SAVE;
    labels[n] = "Cancel"; ids[n] = id0 + 2; kinds[n++] = ACT_NONE;
  } else if (deleting) {
    labels[n] = "Delete"; ids[n] = id0 + 1; kinds[n++] = (mode == 2) ? ACT_PROMPT_DELETE : ACT_DELETE;
    labels[n] = "Keep"; ids[n] = id0 + 2; kinds[n++] = ACT_NONE;
  } else if (mode == 0) {
    labels[n] = "Rename"; ids[n] = id0 + 3; kinds[n++] = -1;
    labels[n] = "Symbol"; ids[n] = id0 + 4; kinds[n++] = -2;
    labels[n] = "Archive"; ids[n] = id0 + 5; kinds[n++] = ACT_ARCHIVE;
    labels[n] = "Delete"; ids[n] = id0 + 6; kinds[n++] = -3;
  } else if (mode == 1) {
    labels[n] = "Restore"; ids[n] = id0 + 7; kinds[n++] = ACT_RESTORE;
    labels[n] = "Delete"; ids[n] = id0 + 6; kinds[n++] = -3;
  } else {
    labels[n] = "Archive"; ids[n] = id0 + 5; kinds[n++] = ACT_PROMPT_ARCHIVE;
    labels[n] = "Delete"; ids[n] = id0 + 6; kinds[n++] = -3;
  }
  const bool narrow = w < 520 * g->scale;
  const float nx0 = x + cell + gap * 1.5f;
  float bx = x + w;
  const float bh = roundf(rh * 0.78f), by = cy + (rh - bh) * 0.5f;
  Flow bf; /* narrow: the buttons sit under the name, wrapping if they must */
  flow_begin(&bf, nx0, cy + rh, x + w - nx0, bh, gap * 0.6f);
  for (int k = 0; k < n; k++) {
    const int i = narrow ? k : n - 1 - k;
    const float bw = ui_button_width(u, labels[i]);
    if (!narrow) bx -= bw;
    ad_rect br = narrow ? flow_next(&bf, bw) : (ad_rect){bx, by, bw, bh};
    int flags = UI_BTN_NORMAL;
    if (kinds[i] == ACT_RESTORE && ad_model_board_count(&a->model) >= AD_MAX_BOARD) flags = UI_BTN_DISABLED;
    if (ui_button(u, ids[i], br, labels[i], flags)) {
      if (kinds[i] == -1) {
        a->edit = EDIT_RENAME;
        a->edit_habit = hi;
        SDL_strlcpy(a->edit_buf, h->name, sizeof a->edit_buf);
        a->popup_msg[0] = 0;
        u->focus = id0;
        u->cursor = (int)strlen(a->edit_buf);
      } else if (kinds[i] == -2) {
        a->edit = (a->edit == EDIT_SYMBOL && a->edit_habit == hi) ? EDIT_NONE : EDIT_SYMBOL;
        a->edit_habit = hi;
        a->popup_msg[0] = 0;
      } else if (kinds[i] == -3) {
        a->edit = EDIT_DELETE;
        a->edit_habit = hi;
        a->popup_msg[0] = 0;
      } else if (kinds[i] == ACT_NONE) {
        a->edit = EDIT_NONE;
        a->popup_msg[0] = 0;
      } else {
        act->kind = (ActKind)kinds[i];
        act->habit = hi;
      }
    }
    if (!narrow) bx -= gap * 0.6f;
  }

  /* the name, or the field that edits it */
  const float nx = nx0, nw = narrow ? x + w - nx : bx - nx - gap * 0.5f;
  if (renaming) {
    ad_rect fr = {nx, cy + (rh - bh) * 0.5f, nw, bh};
    const int r = ui_text_field(u, id0, fr, a->edit_buf, sizeof a->edit_buf, AD_NAME_MAX_CHARS, "Habit name");
    if (r == 1) {
      act->kind = ACT_RENAME_SAVE;
      act->habit = hi;
    } else if (r == 2) {
      a->edit = EDIT_NONE;
    }
  } else if (deleting) {
    gfx_text_fit(g, "Delete for good? There is no undo.", nx, cy + (rh - gfx_text_height(g)) * 0.5f, nw, g->theme.fg);
  } else {
    gfx_text_fit(g, h->name, nx, cy + (rh - gfx_text_height(g)) * 0.5f, nw, mode == 1 ? g->theme.dim : g->theme.fg);
  }
  *y += narrow ? rh + flow_height(&bf) + gap * 0.8f : rh;

  /* the symbol chooser opens under its row */
  if (a->edit == EDIT_SYMBOL && a->edit_habit == hi && mode == 0) {
    const int per = narrow ? 6 : AD_SYM_COUNT;
    const float sz = roundf(fminf(rh * 0.9f, (w - cell) / (per + 1)));
    float sx = x + cell + gap * 1.5f;
    for (int sy = 0; sy < AD_SYM_COUNT; sy++) {
      if (sy == per) {
        sx = x + cell + gap * 1.5f;
        *y += sz + gap * 0.6f;
      }
      bool used = false;
      for (int j = 0; j < a->model.n_habits; j++)
        if (j != hi && !a->model.habits[j].archived && a->model.habits[j].symbol == (ad_symbol)sy) used = true;
      ad_rect sr = {sx, *y + gap * 0.5f, sz, sz};
      const int flags = (h->symbol == (ad_symbol)sy ? UI_BTN_SELECTED : 0) | (used ? UI_BTN_DISABLED : 0);
      if (ui_icon_button(u, id0 + 8 + (sy % 8), sr, GFX_MASK_SYMBOL, sy, flags) && !used) {
        act->kind = ACT_SYMBOL;
        act->habit = hi;
        act->symbol = sy;
      }
      sx += sz + gap * 0.6f;
      if (sy == 11) break;
    }
    *y += sz + gap * 1.5f;
  }
}

static void apply_action(App *a, const Action *act) {
  ad_name_result nr = AD_NAME_OK;
  ad_habit_result r;
  switch (act->kind) {
    case ACT_NONE: break;
    case ACT_RENAME_SAVE:
      r = ad_model_rename(&a->model, act->habit, a->edit_buf, &nr);
      if (r == AD_HABIT_OK) {
        a->edit = EDIT_NONE;
        a->popup_msg[0] = 0;
        commit(a);
      } else {
        SDL_snprintf(a->popup_msg, sizeof a->popup_msg, "%s", ad_habit_result_message(r, nr));
      }
      break;
    case ACT_SYMBOL:
      r = ad_model_set_symbol(&a->model, act->habit, (ad_symbol)act->symbol);
      if (r == AD_HABIT_OK) commit(a);
      else SDL_snprintf(a->popup_msg, sizeof a->popup_msg, "%s", ad_habit_result_message(r, nr));
      break;
    case ACT_ARCHIVE:
      if (ad_model_archive(&a->model, act->habit) == AD_HABIT_OK) commit(a);
      a->edit = EDIT_NONE;
      break;
    case ACT_RESTORE: {
      int idx;
      r = ad_model_restore(&a->model, act->habit, &idx);
      if (r == AD_HABIT_OK) commit(a);
      else SDL_snprintf(a->popup_msg, sizeof a->popup_msg, "%s", ad_habit_result_message(r, nr));
      a->edit = EDIT_NONE;
      break;
    }
    case ACT_DELETE:
      if (ad_model_delete(&a->model, act->habit) == AD_HABIT_OK) commit(a);
      a->edit = EDIT_NONE;
      break;
    case ACT_PROMPT_ARCHIVE:
    case ACT_PROMPT_DELETE: {
      /* make room, then add the habit the person was trying to create */
      const bool ok = act->kind == ACT_PROMPT_ARCHIVE ? ad_model_archive(&a->model, act->habit) == AD_HABIT_OK : ad_model_delete(&a->model, act->habit) == AD_HABIT_OK;
      a->edit = EDIT_NONE;
      if (ok) {
        int idx = -1;
        r = ad_model_create_from(&a->model, a->pending_name, a->model.today - a->pending_back, &idx, &nr);
        if (r == AD_HABIT_OK) {
          a->new_name[0] = 0;
          a->new_back = 0;
        } else SDL_snprintf(a->popup_msg, sizeof a->popup_msg, "%s", ad_habit_result_message(r, nr));
        commit(a);
        if (r == AD_HABIT_OK && a->model.habits[idx].setup) {
          popup_close(a);
          begin_setup(a, idx);
        }
      }
      a->full_prompt = false;
      break;
    }
    case ACT_ADD: {
      int idx = -1;
      if (ad_model_in_setup(&a->model)) ad_model_finish_setup(&a->model); /* one at a time */
      r = ad_model_create_from(&a->model, a->new_name, a->model.today - a->new_back, &idx, &nr);
      if (r == AD_HABIT_OK) {
        a->new_name[0] = 0;
        a->popup_msg[0] = 0;
        commit(a);
        if (a->model.habits[idx].setup) {
          a->new_back = 0;
          popup_close(a);
          begin_setup(a, idx);
        }
      } else if (r == AD_HABIT_BOARD_FULL) {
        /* the ninth habit: ask which one to make room by */
        SDL_strlcpy(a->pending_name, a->new_name, sizeof a->pending_name);
        a->pending_back = a->new_back;
        a->full_prompt = true;
        a->edit = EDIT_NONE;
        a->popup_msg[0] = 0;
      } else {
        SDL_snprintf(a->popup_msg, sizeof a->popup_msg, "%s", ad_habit_result_message(r, nr));
      }
      break;
    }
  }
}

static void habit_popup_frame(App *a) {
  ui_state *u = &a->ui;
  gfx *g = &a->g;
  int W, H;
  gfx_view_size(&a->g, &W, &H);
  const float s = g->scale, pad = 18 * s;
  const float margin = 28 * s;
  const float pw = fminf(W - 2 * margin, 700 * s);
  const float bottom = H - 52 * s - 10 * s;
  const float title_h = gfx_text_height(g) + 2 * pad * 0.8f;
  const float max_h = bottom - 16 * s;
  float content_h = a->popup_content_h > 0 ? a->popup_content_h : 320 * s;
  float ph = title_h + content_h + pad;
  if (ph > max_h) ph = max_h;
  ad_rect panel = {margin, bottom - ph, pw, ph};
  a->popup_rect = panel;
  ui_panel(u, panel);

  /* title row: fixed, not scrolled */
  char title[64];
  SDL_snprintf(title, sizeof title, "Habits  (%d of %d on the board)", ad_model_board_count(&a->model), AD_MAX_BOARD);
  gfx_text(g, title, panel.x + pad, panel.y + pad * 0.8f, g->theme.fg);
  const float cb = ui_button_width(u, "Close");
  ad_rect close = {panel.x + pw - pad - cb, panel.y + pad * 0.5f, cb, gfx_text_height(g) + pad * 0.6f};
  if (ui_button(u, ID_POP_CLOSE, close, "Close", UI_BTN_NORMAL)) {
    popup_close(a);
    return;
  }
  gfx_fill_rect(g, g->theme.dim, panel.x, panel.y + title_h, pw, fmaxf(1.0f, u->line * 0.5f));

  /* scrolling content */
  ad_rect view = {panel.x, panel.y + title_h + 2, pw, ph - title_h - 2};
  u->use_clip = true;
  u->clip = view;
  SDL_Rect clip = {(int)view.x + 1, (int)view.y, (int)view.w - 2, (int)view.h - 1};
  gfx_clip(g, &clip);
  if (u->mouse_in && ad_rect_has(view, u->mx, u->my) && u->wheel_y != 0) a->popup_scroll -= u->wheel_y * 48 * s;
  if (u->mouse_in && ad_rect_has(view, u->mx, u->my) && u->pan_y != 0) a->popup_scroll -= u->pan_y;
  const float max_scroll = fmaxf(0, a->popup_content_h + pad - view.h);
  if (a->popup_scroll > max_scroll) a->popup_scroll = max_scroll;
  if (a->popup_scroll < 0) a->popup_scroll = 0;

  const float x = panel.x + pad, w = pw - 2 * pad;
  float y = view.y + pad * 0.6f - a->popup_scroll;
  const float top = y;
  const float lh = gfx_text_height(g);
  Action act = {ACT_NONE, -1, 0};

  if (a->full_prompt) {
    char msg[300];
    SDL_snprintf(msg, sizeof msg, "The board holds %d habits and it is full. To add \"%s\", archive or delete one of these:", AD_MAX_BOARD, a->pending_name);
    y += ui_wrapped_text(u, msg, x, y, w, g->theme.fg, true) + 8 * s;
    for (int n = 0; n < AD_MAX_BOARD; n++) {
      const int hi = ad_model_board_habit(&a->model, n);
      if (hi < 0) break;
      habit_row(a, x, &y, w, hi, 2, &act);
    }
    y += 6 * s;
    ad_rect cr = {x, y, ui_button_width(u, "Never mind"), pop_row_h(a) * 0.78f};
    if (ui_button(u, ID_POP_CANCEL, cr, "Never mind", UI_BTN_NORMAL)) {
      a->full_prompt = false;
      a->edit = EDIT_NONE;
    }
    y += cr.h + 8 * s;
  } else {
    int nboard = 0;
    for (int n = 0; n < AD_MAX_BOARD; n++) {
      const int hi = ad_model_board_habit(&a->model, n);
      if (hi < 0) break;
      habit_row(a, x, &y, w, hi, 0, &act);
      nboard++;
    }
    if (nboard == 0) {
      gfx_text(g, "Nothing on the board yet.", x, y + 6 * s, g->theme.dim);
      y += lh + 14 * s;
    }
    y += 10 * s;

    /* create */
    y += ui_wrapped_text(u, "New habit. It starts today, unless you say it started earlier.", x, y, w, g->theme.dim, true) + 6 * s;
    const float fh = roundf(pop_row_h(a) * 0.8f), addw = ui_button_width(u, "Add");
    ad_rect fr = {x, y, w - addw - 8 * s, fh};
    const int fres = ui_text_field(u, ID_POP_NAME, fr, a->new_name, sizeof a->new_name, AD_NAME_MAX_CHARS, "Name, up to 40 characters");
    ad_rect ar = {x + w - addw, y, addw, fh};
    if (ui_button(u, ID_POP_ADD, ar, "Add", UI_BTN_PRIMARY) || fres == 1) {
      act.kind = ACT_ADD;
    }
    if (fres == 2) {
      if (a->new_name[0]) a->new_name[0] = 0;
      else {
        popup_close(a);
        return;
      }
    }
    y += fh + 8 * s;
    y += back_row(a, x, y, w, &a->new_back, 0) + 6 * s;
    if (a->popup_msg[0]) y += ui_wrapped_text(u, a->popup_msg, x, y, w, g->theme.fg, true) + 4 * s;

    /* archived */
    int narch = 0;
    for (int i = 0; i < a->model.n_habits; i++)
      if (a->model.habits[i].archived) narch++;
    y += 12 * s;
    char hdr[48];
    SDL_snprintf(hdr, sizeof hdr, "Archived (%d)", narch);
    gfx_text(g, hdr, x, y, g->theme.dim);
    y += lh + 6 * s;
    if (narch == 0) {
      y += ui_wrapped_text(u, "Archived habits keep their history and wait here.", x, y, w, g->theme.dim, true) - lh;
      y += lh + 8 * s;
    }
    for (int i = 0; i < a->model.n_habits; i++)
      if (a->model.habits[i].archived) habit_row(a, x, &y, w, i, 1, &act);
    if (narch > 0 && ad_model_board_count(&a->model) >= AD_MAX_BOARD) {
      y += ui_wrapped_text(u, "The board is full, so archived habits can't be restored yet.", x, y + 4 * s, w, g->theme.dim, true) + 8 * s;
    }
  }
  gfx_clip(g, NULL);
  u->use_clip = false;

  const float used = y - top + pad * 1.2f;
  if (fabsf(used - a->popup_content_h) > 1.0f) {
    a->popup_content_h = used;
    a->redraw = true;
  }

  /* keyboard focus moved out of sight: scroll to it */
  if (u->want_visible) {
    if (u->want_y0 < view.y) a->popup_scroll -= view.y - u->want_y0 + 8 * s;
    else if (u->want_y1 > view.y + view.h) a->popup_scroll += u->want_y1 - (view.y + view.h) + 8 * s;
  }

  /* clicking outside the pop-up closes it (but not on its own button) */
  if (u->lpress && !u->consumed_click && !ad_rect_has(panel, u->mx, u->my)) {
    popup_close(a);
    u->consumed_click = true;
    return;
  }
  apply_action(a, &act);
}

/* ---- the two corner buttons ----------------------------------------------- */

static void corner_buttons_frame(App *a) {
  ui_state *u = &a->ui;
  gfx *g = &a->g;
  int W, H;
  gfx_view_size(&a->g, &W, &H);
  const float s = g->scale;
  const float bh = 38 * s;
  ad_rect hb = {28 * s, H - 14 * s - bh, ui_button_width(u, "Habits"), bh};
  if (ui_button(u, ID_HABIT_BTN, hb, "Habits", a->popup_open ? UI_BTN_SELECTED : UI_BTN_NORMAL)) {
    if (a->popup_open) popup_close(a);
    else popup_open_now(a);
  }
  const float sw = ui_button_width(u, "Settings");
  ad_rect sb = {W - 28 * s - sw, H - 14 * s - bh, sw, bh};
  if (ui_button(u, ID_SETTINGS_BTN, sb, "Settings", a->settings_open ? UI_BTN_SELECTED : UI_BTN_NORMAL)) {
    if (a->settings_open) a->settings_open = false;
    else {
      popup_close(a);
      a->settings_open = true;
    }
    a->capture_action = -1;
    a->map_open = false;
  }
}

static void set_fatal(App *a, const char *title, const char *text, bool can_backup) {
  a->screen = SCREEN_FATAL;
  SDL_snprintf(a->fatal_title, sizeof a->fatal_title, "%s", title);
  SDL_snprintf(a->fatal_text, sizeof a->fatal_text, "%s", text);
  a->fatal_can_backup = can_backup;
}

static void fatal_frame(App *a) {
  ui_state *u = &a->ui;
  gfx *g = &a->g;
  int w, h;
  gfx_view_size(&a->g, &w, &h);
  const float s = g->scale;
  const float pw = fminf(w - 24 * s, 680 * s);
  const float pad = 20 * s;
  const float th = ui_wrapped_text(u, a->fatal_text, 0, 0, pw - 2 * pad, g->theme.fg, false);
  const float lh = gfx_text_height(g);
  const float bh = 38 * s;

  /* the buttons: Quit last, the rest in front of it; they wrap onto more lines on a narrow screen */
  const char *labels[5];
  int ids[5], n = 0;
  if (a->store.dir[0]) {
#ifdef __ANDROID__
    labels[n] = "Save a copy"; ids[n++] = ID_FATAL_FOLDER;
#else
    labels[n] = "Open data folder"; ids[n++] = ID_FATAL_FOLDER;
    labels[n] = "Copy file path"; ids[n++] = ID_FATAL_COPY;
#endif
  }
  if (a->fatal_can_backup) {
    labels[n] = "Use the backup"; ids[n++] = ID_FATAL_BACKUP;
  }
  labels[n] = "Quit"; ids[n++] = ID_FATAL_QUIT;
  Flow f;
  flow_begin(&f, 0, 0, pw - 2 * pad, bh, 10 * s);
  for (int i = 0; i < n; i++) flow_next(&f, ui_button_width(u, labels[i]));
  const float bhh = flow_height(&f);

  const float ph = pad * 2 + lh * 2 + th + 24 * s + bhh;
  ad_rect panel = {(w - pw) * 0.5f, fmaxf(12 * s, (h - ph) * 0.5f), pw, ph};
  ui_panel(u, panel);
  gfx_text_fit(g, a->fatal_title, panel.x + pad, panel.y + pad, pw - 2 * pad, g->theme.fg);
  ui_wrapped_text(u, a->fatal_text, panel.x + pad, panel.y + pad + lh * 2, pw - 2 * pad, g->theme.fg, true);

  flow_begin(&f, panel.x + pad, panel.y + ph - pad - bhh, pw - 2 * pad, bh, 10 * s);
  for (int i = 0; i < n; i++) {
    ad_rect b = flow_next(&f, ui_button_width(u, labels[i]));
    const bool quit = ids[i] == ID_FATAL_QUIT;
    if (!ui_button(u, ids[i], b, labels[i], quit ? UI_BTN_PRIMARY : UI_BTN_NORMAL)) continue;
    if (quit) {
      a->quit = true;
    } else if (ids[i] == ID_FATAL_BACKUP) {
      char msg[300];
      ad_open_status st = ad_store_use_backup(&a->store, &a->model, msg, sizeof msg);
      if (st == AD_OPEN_FROM_BACKUP) {
        a->screen = SCREEN_BOARD;
        SDL_snprintf(a->notice, sizeof a->notice, "%s", msg);
        ad_model_set_clock(&a->model, clock_day(a));
        ad_view_center_on(&a->view, a->model.today);
        return;
      }
      SDL_snprintf(a->fatal_text + strlen(a->fatal_text), sizeof a->fatal_text - strlen(a->fatal_text), "\n\n%s", msg);
    } else if (ids[i] == ID_FATAL_COPY) {
      copy_data_path(a);
    } else {
#ifdef __ANDROID__
      export_data(a);
#else
      open_data_folder(a);
#endif
    }
  }
  if (ui_take_key(u, SDLK_ESCAPE, 0)) a->quit = true;
  if (!u->focus) u->focus = ID_FATAL_QUIT;
}

/* ---- the time zone map ------------------------------------------------------- */

static int cmp_zone_order_ctx_dummy;

static const App *g_sort_app;
static int cmp_zone_order(const void *x, const void *y) {
  const int i = *(const int *)x, j = *(const int *)y;
  const App *a = g_sort_app;
  if (a->zone_std[i] != a->zone_std[j]) return a->zone_std[i] - a->zone_std[j];
  return strcmp(a->zones[i].name, a->zones[j].name);
}

static void map_free_textures(App *a) {
  if (a->map_tex) SDL_DestroyTexture(a->map_tex);
  if (a->map_hl) SDL_DestroyTexture(a->map_hl);
  a->map_tex = a->map_hl = NULL;
  a->map_tex_w = 0;
  a->map_hl_q = -9999;
}

static bool map_prepare(App *a) {
  if (a->map_loaded) return true;
  char mp[1100];
  if (!resource_path("map/world.txt", mp, sizeof mp) || !ad_map_load(mp, &a->map)) return false;
  a->zone_std = (int *)malloc(sizeof(int) * (size_t)a->nzones);
  a->zone_order = (int *)malloc(sizeof(int) * (size_t)a->nzones);
  if (!a->zone_std || !a->zone_order) return false;
  SDL_Time now;
  SDL_DateTime dt;
  int year = 2026;
  if (SDL_GetCurrentTime(&now) && SDL_TimeToDateTime(now, &dt, false)) year = dt.year;
  ad_zones_std_quarters(a->zoneinfo_dir, a->zones, a->nzones, year, a->zone_std);
  for (int i = 0; i < a->nzones; i++) a->zone_order[i] = i;
  g_sort_app = a;
  qsort(a->zone_order, (size_t)a->nzones, sizeof(int), cmp_zone_order);
  a->map_loaded = true;
  a->map_hl_q = -9999;
  return true;
}

static void map_open_now(App *a) {
  if (!map_prepare(a)) {
    SDL_snprintf(a->notice, sizeof a->notice, "The map could not be loaded. You can still pick a zone with the Previous and Next buttons.");
  }
  a->map_open = true;
  a->map_sel = ad_zones_find(a->zones, a->nzones, a->tz_name);
  a->ui.focus = ID_MAP_USE;
}

static int zone_pos(const App *a, int zone) {
  for (int i = 0; i < a->nzones; i++)
    if (a->zone_order[i] == zone) return i;
  return 0;
}

static void map_step(App *a, int dir) {
  if (!a->map_loaded || a->nzones == 0) return;
  int pos = a->map_sel >= 0 ? zone_pos(a, a->map_sel) : 0;
  pos = (pos + dir + a->nzones) % a->nzones;
  a->map_sel = a->zone_order[pos];
}

static void map_frame(App *a) {
  ui_state *u = &a->ui;
  gfx *g = &a->g;
  int W, H;
  gfx_view_size(&a->g, &W, &H);
  const float s = g->scale;
  const bool narrow = W < 700 * s;
  const float pad = (narrow ? 12 : 18) * s, lh = gfx_text_height(g);
  const float side = (narrow ? 8 : 28) * s;
  /* the map is twice as wide as it is tall; fit it in the window */
  float mw = fminf(W - 2 * side - 2 * pad, 1000 * s);
  float avail_h = H - 2 * 28 * s - 2 * pad - lh * 4 - 90 * s;
  if (mw / 2 > avail_h) mw = fmaxf(avail_h * 2, 240 * s);
  const float mh = mw / 2;
  const float pw = mw + 2 * pad;
  const float note_h = ui_wrapped_text(u, "Changing your time zone only affects days from now on. Sealed days stay sealed.", 0, 0, pw - 2 * pad, g->theme.dim, false);
  /* the four buttons: all on one line if they fit, else they wrap */
  static const char *const MAP_BTN[4] = {"Previous zone", "Next zone", "Cancel", "Use this time zone"};
  const float bh = 36 * s;
  Flow bf;
  flow_begin(&bf, 0, 0, pw - 2 * pad, bh, 8 * s);
  for (int i = 0; i < 4; i++) flow_next(&bf, ui_button_width(u, MAP_BTN[i]));
  const float btn_h = narrow ? flow_height(&bf) : bh;
  const float ph = pad * 0.7f + lh + 10 * s + mh + 12 * s + lh * 2.2f + note_h + 10 * s + btn_h + pad * 0.8f;
  ad_rect panel = {(W - pw) * 0.5f, fmaxf(10 * s, (H - ph) * 0.5f), pw, ph};
  ui_panel(u, panel);
  gfx_text(g, "Choose your time zone: click the map", panel.x + pad, panel.y + pad * 0.7f, g->theme.fg);
  ad_rect mr = {panel.x + pad, panel.y + pad * 0.7f + lh + 10 * s, mw, mh};
  a->map_rect = mr;

  const int iw = (int)mr.w, ih = (int)(mr.w / 2);
  if (a->map_loaded && (a->map_tex == NULL || a->map_tex_w != iw)) {
    map_free_textures(a);
    uint8_t *buf = (uint8_t *)calloc((size_t)iw * ih, 1);
    if (buf) {
      ad_map_fill(&a->map, 'L', INT32_MIN, iw, ih, buf, 34);
      ad_map_outline(&a->map, 'Z', iw, ih, buf, 110);
      ad_map_outline(&a->map, 'L', iw, ih, buf, 200);
      a->map_tex = gfx_alpha_texture(g, iw, ih, buf);
      a->map_tex_w = iw;
      free(buf);
    }
  }
  gfx_fill_rect(g, g->theme.bg, mr.x, mr.y, mr.w, mr.h);
  gfx_stroke_rect(g, g->theme.dim, mr.x - 1, mr.y - 1, mr.w + 2, mr.h + 2, 1);
  if (a->map_tex) {
    SDL_SetTextureColorMod(a->map_tex, g->theme.fg.r, g->theme.fg.g, g->theme.fg.b);
    SDL_FRect dst = {mr.x, mr.y, (float)iw, (float)ih};
    SDL_RenderTexture(g->ren, a->map_tex, NULL, &dst);
  }

  /* the region of the selected zone */
  int sel_q = -9999;
  if (a->map_sel >= 0 && a->map_loaded) sel_q = a->zone_std[a->map_sel];
  if (a->map_loaded && sel_q != a->map_hl_q) {
    if (a->map_hl) SDL_DestroyTexture(a->map_hl);
    a->map_hl = NULL;
    uint8_t *buf = (uint8_t *)calloc((size_t)iw * ih, 1);
    if (buf && sel_q != -9999) {
      ad_map_fill(&a->map, 'Z', sel_q, iw, ih, buf, g->high_contrast ? 110 : 70);
      a->map_hl = gfx_alpha_texture(g, iw, ih, buf);
    }
    free(buf);
    a->map_hl_q = sel_q;
  }
  if (a->map_hl) {
    SDL_SetTextureColorMod(a->map_hl, g->theme.fg.r, g->theme.fg.g, g->theme.fg.b);
    SDL_FRect dst = {mr.x, mr.y, (float)iw, (float)ih};
    SDL_RenderTexture(g->ren, a->map_hl, NULL, &dst);
  }

  /* hover and click */
  if (a->map_loaded && ui_hover(u, mr)) {
    double lon, lat;
    ad_map_to_lonlat(iw, ih, u->mx - mr.x, u->my - mr.y, &lon, &lat);
    int q;
    if (ad_map_band_at(&a->map, lon, lat, &q)) {
      char off[32], tip[48];
      ad_tz_format_offset(q * 900, off, sizeof off);
      SDL_snprintf(tip, sizeof tip, "%s", off);
      ui_tooltip(u, tip, NULL, u->mx, u->my);
    }
    if (u->lpress && !u->consumed_click) {
      u->consumed_click = true;
      int pick;
      if (ad_map_band_at(&a->map, lon, lat, &q)) pick = ad_zones_nearest_in(a->zones, a->nzones, a->zone_std, q, lat, lon);
      else pick = ad_zones_nearest(a->zones, a->nzones, lat, lon);
      if (pick >= 0) a->map_sel = pick;
    }
  }
  /* where the selected zone is */
  if (a->map_sel >= 0) {
    float px, py;
    ad_map_from_lonlat(iw, ih, a->zones[a->map_sel].lon, a->zones[a->map_sel].lat, &px, &py);
    const float d = roundf(12 * s);
    gfx_mask(g, GFX_MASK_SQUIRCLE_FILL, 0, 0, mr.x + px - d * 0.7f, mr.y + py - d * 0.7f, d * 1.4f, g->theme.bg);
    gfx_mask(g, GFX_MASK_SQUIRCLE_FILL, 0, 0, mr.x + px - d / 2, mr.y + py - d / 2, d, g->theme.fg);
  }

  /* what is selected */
  float y = mr.y + mr.h + 12 * s;
  char line[200];
  if (a->map_sel >= 0) {
    ad_tz *tz = ad_tz_load(a->zoneinfo_dir, a->zones[a->map_sel].name);
    char off[32] = "";
    char when[64] = "";
    if (tz) {
      const int64_t now = ad_plat_now();
      bool dst;
      const int o = ad_tz_offset(tz, now, &dst);
      ad_tz_format_offset(o, off, sizeof off);
      const int64_t local = now + o;
      const ad_day d = (ad_day)ad_floor_div(local, 86400);
      const int sec = (int)ad_floor_mod(local, 86400);
      int yy, mm, dd;
      ad_day_to_ymd(d, &yy, &mm, &dd);
      SDL_snprintf(when, sizeof when, "%s %d %s, %02d:%02d", ad_weekday_short(ad_day_weekday(d)), dd, ad_month_short(mm), sec / 3600, sec % 3600 / 60);
      SDL_snprintf(line, sizeof line, "%s   %s%s", a->zones[a->map_sel].name, off, dst ? ", daylight saving now" : "");
      ad_tz_free(tz);
    } else {
      SDL_snprintf(line, sizeof line, "%s", a->zones[a->map_sel].name);
    }
    gfx_text_fit(g, line, panel.x + pad, y, pw - 2 * pad, g->theme.fg);
    y += lh;
    if (when[0]) {
      char l2[120];
      SDL_snprintf(l2, sizeof l2, "It is %s there right now.", when);
      gfx_text(g, l2, panel.x + pad, y, g->theme.dim);
    }
  } else {
    gfx_text(g, "Nothing selected yet.", panel.x + pad, y, g->theme.dim);
  }
  y += lh * 1.2f;
  ui_wrapped_text(u, "Changing your time zone only affects days from now on. Sealed days stay sealed.", panel.x + pad, y, pw - 2 * pad, g->theme.dim, true);

  /* buttons */
  const float by = panel.y + ph - pad * 0.8f - btn_h;
  float bx = panel.x + pad;
  ad_rect pr = {bx, by, ui_button_width(u, "Previous zone"), bh};
  bx += pr.w + 8 * s;
  ad_rect nr = {bx, by, ui_button_width(u, "Next zone"), bh};
  const float uw = ui_button_width(u, "Use this time zone"), cw = ui_button_width(u, "Cancel");
  ad_rect cr = {panel.x + pw - pad - cw, by, cw, bh};
  ad_rect ur = {cr.x - 8 * s - uw, by, uw, bh};
  if (narrow) {
    flow_begin(&bf, panel.x + pad, by, pw - 2 * pad, bh, 8 * s);
    pr = flow_next(&bf, pr.w);
    nr = flow_next(&bf, nr.w);
    cr = flow_next(&bf, cw);
    ur = flow_next(&bf, uw);
  }
  if (ui_button(u, ID_MAP_PREV, pr, "Previous zone", UI_BTN_NORMAL)) map_step(a, -1);
  if (ui_button(u, ID_MAP_NEXT, nr, "Next zone", UI_BTN_NORMAL)) map_step(a, 1);
  if (ui_button(u, ID_MAP_CANCEL, cr, "Cancel", UI_BTN_NORMAL)) a->map_open = false;
  if (ui_button(u, ID_MAP_USE, ur, "Use this time zone", UI_BTN_PRIMARY | (a->map_sel < 0 ? UI_BTN_DISABLED : 0)) && a->map_sel >= 0) {
    SDL_strlcpy(a->model.settings.timezone, a->zones[a->map_sel].name, sizeof a->model.settings.timezone);
    apply_timezone(a);
    ad_model_set_clock(&a->model, clock_day(a));
    commit(a);
    a->map_open = false;
    a->redraw = true;
  }
  /* the keyboard: Left and Right walk through the zones in order of offset */
  if (ui_take_key(u, SDLK_LEFT, 0)) map_step(a, -1);
  if (ui_take_key(u, SDLK_RIGHT, 0)) map_step(a, 1);
  (void)cmp_zone_order_ctx_dummy;
}

/* ---- settings -------------------------------------------------------------- */

typedef struct {
  float x, y, w, rh, label_w, cx;
  float x0;      /* where controls start (and start again after wrapping) */
  int line;      /* which line of the row the controls are on */
  bool stacked;  /* a narrow screen: the label has a line of its own, above its controls */
  int id;
} SRow;

static void row_begin(App *a, SRow *r, float x, float y, float w, int id_base, const char *label) {
  gfx *g = &a->g;
  r->x = x;
  r->y = y;
  r->w = w;
  r->rh = roundf(fmaxf(40 * g->scale, gfx_text_height(g) + 14 * g->scale));
  r->stacked = w < 560 * g->scale;
  r->line = 0;
  r->id = id_base;
  if (r->stacked) {
    r->label_w = 0;
    r->x0 = r->cx = x;
    if (label[0]) {
      gfx_text_fit(g, label, x, y + (r->rh - gfx_text_height(g)) * 0.5f, w, g->theme.fg);
      r->line = 1;
    }
    return;
  }
  r->label_w = fminf(w * 0.34f, 230 * g->scale);
  r->x0 = r->cx = x + r->label_w;
  gfx_text_fit(g, label, x, y + (r->rh - gfx_text_height(g)) * 0.5f, r->label_w - 10 * g->scale, g->theme.fg);
}

/* Where the controls of a row sit vertically, and how tall the whole row has become. */
static float row_y(const SRow *r) { return r->y + r->line * r->rh; }
static float row_h(const SRow *r) { return r->rh * (float)(r->line + 1); }

/* Make room for a control `cw` wide: on a new line if it would not fit on this one. */
static void row_fit(SRow *r, float cw) {
  if (r->cx > r->x0 + 0.5f && r->cx + cw > r->x + r->w + 0.5f) {
    r->line++;
    r->cx = r->x0;
  }
}

static bool row_button(App *a, SRow *r, const char *label, int flags) {
  const float bh = roundf(r->rh * 0.8f);
  const float bw = ui_button_width(&a->ui, label);
  row_fit(r, bw);
  ad_rect br = {r->cx, row_y(r) + (r->rh - bh) * 0.5f, bw, bh};
  r->cx += br.w + 8 * a->g.scale;
  return ui_button(&a->ui, r->id++, br, label, flags);
}

static float row_text(App *a, SRow *r, const char *text, gfx_color c) {
  const float w = r->x + r->w - r->cx;
  const float used = fminf(gfx_text_width(&a->g, text), w);
  gfx_text_fit(&a->g, text, r->cx, row_y(r) + (r->rh - gfx_text_height(&a->g)) * 0.5f, w, c);
  r->cx += used + 10 * a->g.scale;
  return used;
}

static void settings_changed(App *a) {
  apply_settings(a);
  commit(a);
  a->redraw = true;
}

static void section_title(App *a, float x, float *y, float w, const char *title) {
  gfx *g = &a->g;
  *y += 14 * g->scale;
  gfx_text(g, title, x, *y, g->theme.fg);
  *y += gfx_text_height(g) + 4 * g->scale;
  gfx_fill_rect(g, g->theme.dim, x, *y, w, fmaxf(1.0f, a->ui.line * 0.5f));
  *y += 8 * g->scale;
}

static const char *base_name(const char *path) {
  const char *b = path;
  for (const char *p = path; *p; p++)
    if (*p == '/' || *p == '\\') b = p + 1;
  return b;
}

static void SDLCALL font_dialog_done(void *userdata, const char *const *files, int filter) {
  App *a = (App *)userdata;
  SDL_Event e;
  SDL_zero(e);
  e.type = a->font_event;
  if (!files) {
    e.user.code = 1; /* the chooser could not be shown */
  } else if (!files[0]) {
    return; /* cancelled */
  } else {
    e.user.data1 = SDL_strdup(files[0]);
  }
  SDL_PushEvent(&e);
}

static void choose_font(App *a) {
#ifdef __ANDROID__
  SDL_ShowOpenFileDialog(font_dialog_done, a, a->win, NULL, 0, NULL, false); /* the system picker shows every file */
#else
  static const SDL_DialogFileFilter filters[] = {{"Font files (.ttf, .otf)", "ttf;otf"}};
  SDL_ShowOpenFileDialog(font_dialog_done, a, a->win, filters, 1, NULL, false);
#endif
}

#ifdef __ANDROID__
/* Your data is in the app's private storage, where no other app or file
 * manager can reach it. Saving a copy lets you keep it, or read it elsewhere. */
static void SDLCALL export_dialog_done(void *userdata, const char *const *files, int filter) {
  App *a = (App *)userdata;
  if (!files || !files[0]) return; /* cancelled, or no chooser */
  SDL_Event e;
  SDL_zero(e);
  e.type = a->export_event;
  e.user.data1 = SDL_strdup(files[0]);
  SDL_PushEvent(&e);
}

static void export_data(App *a) {
  SDL_ShowSaveFileDialog(export_dialog_done, a, a->win, NULL, 0, "adderall.md");
}

static void export_to(App *a, const char *uri) {
  char *data;
  size_t len;
  if (!ad_plat_read_file(a->store.path, &data, &len, NULL)) {
    SDL_snprintf(a->notice, sizeof a->notice, "Adderall could not read its data file, so no copy was saved.");
    return;
  }
  if (SDL_SaveFile(uri, data, len)) SDL_snprintf(a->notice, sizeof a->notice, "Saved a copy of your data.");
  else SDL_snprintf(a->notice, sizeof a->notice, "Could not save the copy: %s", SDL_GetError());
  free(data);
}
#endif

static void capture_hotkey(App *a) {
  ui_state *u = &a->ui;
  for (int i = 0; i < u->nkeys; i++) {
    ui_key *k = &u->keys[i];
    if (k->used) continue;
    if (k->key == SDLK_ESCAPE) {
      k->used = true;
      a->capture_action = -1;
      a->set_msg[0] = 0;
      return;
    }
    ad_key ak;
    if (!ad_key_from_event(k, &ak)) continue; /* a bare Shift or Ctrl: wait for the real key */
    k->used = true;
    if (strcmp(ak.key, "Tab") == 0) {
      SDL_strlcpy(a->set_msg, "Tab is reserved for moving between buttons. Try another key.", sizeof a->set_msg);
      return;
    }
    for (int act = 0; act < AD_ACT_COUNT; act++) {
      if (act == a->capture_action) continue;
      const ad_binding b = binding_for(a, (ad_action)act);
      if (ad_binding_has(&b, &ak)) {
        char kn[40];
        ad_key_format(&ak, kn, sizeof kn);
        SDL_snprintf(a->set_msg, sizeof a->set_msg, "%s is already used to \"%s\". Change that one first.", kn, ad_action_label((ad_action)act));
        return;
      }
    }
    ad_settings *st = &a->model.settings;
    ad_binding b = a->capture_add ? binding_for(a, (ad_action)a->capture_action) : (ad_binding){0};
    if (!ad_binding_has(&b, &ak)) {
      if (b.n >= AD_MAX_BINDINGS) {
        SDL_strlcpy(a->set_msg, "An action can have up to 3 keys. Use Change to start over.", sizeof a->set_msg);
        return;
      }
      b.keys[b.n++] = ak;
    }
    st->hotkey[a->capture_action] = b;
    st->hotkey_set[a->capture_action] = true;
    /* back to the default? then there is nothing to remember */
    char x1[120], x2[120];
    const ad_binding d = ad_hotkey_default((ad_action)a->capture_action);
    ad_binding_format(&b, x1, sizeof x1);
    ad_binding_format(&d, x2, sizeof x2);
    if (strcmp(x1, x2) == 0) st->hotkey_set[a->capture_action] = false;
    a->capture_action = -1;
    a->set_msg[0] = 0;
    commit(a);
    return;
  }
}

static void settings_frame(App *a) {
  ui_state *u = &a->ui;
  gfx *g = &a->g;
  ad_settings *st = &a->model.settings;
  int W, H;
  gfx_view_size(&a->g, &W, &H);
  const float s = g->scale, pad = 20 * s, margin = 24 * s;
  const float pw = fminf(W - 2 * margin, 860 * s);
  ad_rect panel = {(W - pw) * 0.5f, margin, pw, H - 2 * margin};
  ui_panel(u, panel);
  const float title_h = gfx_text_height(g) + pad * 1.4f;
  gfx_text(g, "Settings", panel.x + pad, panel.y + pad * 0.7f, g->theme.fg);
  const float cb = ui_button_width(u, "Close");
  ad_rect close = {panel.x + pw - pad - cb, panel.y + pad * 0.45f, cb, gfx_text_height(g) + pad * 0.6f};
  if (!a->map_open && ui_button(u, ID_SET_CLOSE, close, "Close", UI_BTN_NORMAL)) {
    a->settings_open = false;
    a->capture_action = -1;
    a->ui.focus = 0;
    return;
  }
  gfx_fill_rect(g, g->theme.dim, panel.x, panel.y + title_h, pw, fmaxf(1.0f, u->line * 0.5f));

  ad_rect view = {panel.x, panel.y + title_h + 2, pw, panel.h - title_h - 2};
  u->use_clip = true;
  u->clip = view;
  if (a->map_open) u->use_clip = true, u->clip = (ad_rect){0, 0, 0, 0}; /* the map is on top: nothing underneath reacts */
  SDL_Rect clip = {(int)view.x + 1, (int)view.y, (int)view.w - 2, (int)view.h - 1};
  gfx_clip(g, &clip);
  if (!a->map_open && u->mouse_in && ad_rect_has(view, u->mx, u->my) && u->wheel_y != 0) a->set_scroll -= u->wheel_y * 56 * s;
  if (!a->map_open && u->mouse_in && ad_rect_has(view, u->mx, u->my) && u->pan_y != 0) a->set_scroll -= u->pan_y;
  const float max_scroll = fmaxf(0, a->set_content_h + pad - view.h);
  if (a->set_scroll > max_scroll) a->set_scroll = max_scroll;
  if (a->set_scroll < 0) a->set_scroll = 0;

  const float x = panel.x + pad, w = pw - 2 * pad;
  float y = view.y + pad * 0.4f - a->set_scroll;
  const float top = y;
  char buf[256];
  SRow r;

  /* --- time --- */
  section_title(a, x, &y, w, "Time");
  row_begin(a, &r, x, y, w, ID_SET_BASE + 0, "Time zone");
  {
    char off[32];
    bool dst;
    const int o = ad_tz_offset(a->tz, ad_plat_now(), &dst);
    ad_tz_format_offset(o, off, sizeof off);
    SDL_snprintf(buf, sizeof buf, "%s  (%s)%s", a->tz_name, off, st->timezone[0] ? "" : "  from your computer");
  }
  if (r.stacked) {
    /* a long zone name and offset wrap instead of being cut off */
    y += r.rh * (float)r.line;
    y += ui_wrapped_text(u, buf, x, y, w, g->theme.fg, true) + 8 * s;
  } else {
    row_text(a, &r, buf, g->theme.fg);
    y += row_h(&r);
  }
  row_begin(a, &r, x, y, w, ID_SET_BASE + 16, "");
  if (row_button(a, &r, "Choose on the map", UI_BTN_NORMAL)) map_open_now(a);
  if (st->timezone[0] && row_button(a, &r, "Follow my computer", UI_BTN_NORMAL)) {
    st->timezone[0] = 0;
    apply_timezone(a);
    ad_model_set_clock(&a->model, clock_day(a));
    commit(a);
  }
  y += row_h(&r);

  row_begin(a, &r, x, y, w, ID_SET_BASE + 32, "A new day begins at");
  {
    if (row_button(a, &r, "-1 h", st->daystart < 60 ? UI_BTN_DISABLED : 0)) st->daystart -= 60, settings_changed(a);
    if (row_button(a, &r, "-15 m", st->daystart < 15 ? UI_BTN_DISABLED : 0)) st->daystart -= 15, settings_changed(a);
    SDL_snprintf(buf, sizeof buf, "%02d:%02d", st->daystart / 60, st->daystart % 60);
    row_text(a, &r, buf, g->theme.fg);
    if (row_button(a, &r, "+15 m", st->daystart + 15 > AD_DAYSTART_MAX ? UI_BTN_DISABLED : 0)) st->daystart += 15, settings_changed(a);
    if (row_button(a, &r, "+1 h", st->daystart + 60 > AD_DAYSTART_MAX ? UI_BTN_DISABLED : 0)) st->daystart += 60, settings_changed(a);
  }
  y += row_h(&r);
  y += ui_wrapped_text(u, "A night owl can start the day at 04:00. Changing the time zone or this time only affects days from now on: sealed days stay sealed.", x, y, w, g->theme.dim, true) + 4 * s;

  /* --- board --- */
  section_title(a, x, &y, w, "Board");
  row_begin(a, &r, x, y, w, ID_SET_BASE + 48, "Layout");
  if (row_button(a, &r, "Horizontal", st->layout == AD_LAYOUT_HORIZONTAL ? UI_BTN_SELECTED : 0)) {
    st->layout = AD_LAYOUT_HORIZONTAL;
    settings_changed(a);
    layout_view(a);
    scroll_to_day(a, a->model.today, true);
  }
  if (row_button(a, &r, "Vertical", st->layout == AD_LAYOUT_VERTICAL ? UI_BTN_SELECTED : 0)) {
    st->layout = AD_LAYOUT_VERTICAL;
    settings_changed(a);
    layout_view(a);
    scroll_to_day(a, a->model.today, true);
  }
  y += row_h(&r);

  /* --- look --- */
  section_title(a, x, &y, w, "Look");
  row_begin(a, &r, x, y, w, ID_SET_BASE + 64, "Colors");
  if (row_button(a, &r, "Black on white", !st->dark ? UI_BTN_SELECTED : 0)) st->dark = false, settings_changed(a);
  if (row_button(a, &r, "White on black", st->dark ? UI_BTN_SELECTED : 0)) st->dark = true, settings_changed(a);
  y += row_h(&r);
  row_begin(a, &r, x, y, w, ID_SET_BASE + 80, "High contrast");
  if (row_button(a, &r, "Off", !st->high_contrast ? UI_BTN_SELECTED : 0)) st->high_contrast = false, settings_changed(a);
  if (row_button(a, &r, "On", st->high_contrast ? UI_BTN_SELECTED : 0)) st->high_contrast = true, settings_changed(a);
  y += row_h(&r);
  row_begin(a, &r, x, y, w, ID_SET_BASE + 96, "Animation");
  if (row_button(a, &r, "On", !st->reduced_motion ? UI_BTN_SELECTED : 0)) st->reduced_motion = false, settings_changed(a);
  if (row_button(a, &r, "Reduced: none", st->reduced_motion ? UI_BTN_SELECTED : 0)) st->reduced_motion = true, settings_changed(a);
  y += row_h(&r);
  row_begin(a, &r, x, y, w, ID_SET_BASE + 112, "Interface scale");
  if (row_button(a, &r, "-", st->scale <= 50 ? UI_BTN_DISABLED : 0)) st->scale = st->scale - 10 < 50 ? 50 : st->scale - 10, settings_changed(a);
  SDL_snprintf(buf, sizeof buf, "%d%%", st->scale);
  row_text(a, &r, buf, g->theme.fg);
  if (row_button(a, &r, "+", st->scale >= 300 ? UI_BTN_DISABLED : 0)) st->scale = st->scale + 10 > 300 ? 300 : st->scale + 10, settings_changed(a);
  y += row_h(&r);
  row_begin(a, &r, x, y, w, ID_SET_BASE + 128, "Text size");
  if (row_button(a, &r, "-", st->textsize <= 8 ? UI_BTN_DISABLED : 0)) st->textsize--, settings_changed(a);
  SDL_snprintf(buf, sizeof buf, "%d", st->textsize);
  row_text(a, &r, buf, g->theme.fg);
  if (row_button(a, &r, "+", st->textsize >= 48 ? UI_BTN_DISABLED : 0)) st->textsize++, settings_changed(a);
  y += row_h(&r);
  row_begin(a, &r, x, y, w, ID_SET_BASE + 144, "Font");
  row_text(a, &r, st->font[0] ? base_name(st->font) : "Inter (built in)", g->theme.fg);
  y += row_h(&r);
  row_begin(a, &r, x, y, w, ID_SET_BASE + 160, "");
  if (row_button(a, &r, "Choose a font file", UI_BTN_NORMAL)) choose_font(a);
  if (st->font[0] && row_button(a, &r, "Use the built-in font", UI_BTN_NORMAL)) {
    st->font[0] = 0;
    settings_changed(a);
  }
  y += row_h(&r);

  /* --- data --- */
  section_title(a, x, &y, w, "Your data");
  row_begin(a, &r, x, y, w, ID_SET_BASE + 176, "Data file");
  y += r.rh * ((float)r.line + 0.15f);
  y += ui_wrapped_text(u, a->store.path, x + r.label_w, y, w - r.label_w, g->theme.fg, true) + 6 * s;
  row_begin(a, &r, x, y, w, ID_SET_BASE + 192, "");
  if (row_button(a, &r, "Copy the path", UI_BTN_NORMAL)) copy_data_path(a);
#ifdef __ANDROID__
  if (row_button(a, &r, "Save a copy", UI_BTN_NORMAL)) export_data(a);
#else
  if (row_button(a, &r, "Open the folder", UI_BTN_NORMAL)) open_data_folder(a);
#endif
  y += row_h(&r);
  y += ui_wrapped_text(u, "Everything is in this one Markdown file. Adderall never sends it anywhere.", x, y, w, g->theme.dim, true) + 4 * s;

  /* --- hotkeys --- */
  section_title(a, x, &y, w, "Hotkeys");
  if (a->capture_action >= 0) {
    SDL_snprintf(buf, sizeof buf, "Press the key for \"%s\". Esc cancels.", ad_action_label((ad_action)a->capture_action));
    y += ui_wrapped_text(u, buf, x, y, w, g->theme.fg, true) + 4 * s;
  }
  if (a->set_msg[0]) y += ui_wrapped_text(u, a->set_msg, x, y, w, g->theme.fg, true) + 4 * s;
  for (int act = 0; act < AD_ACT_COUNT; act++) {
    row_begin(a, &r, x, y, w, ID_SET_BASE + 208 + act * 16, ad_action_label((ad_action)act));
    const ad_binding b = binding_for(a, (ad_action)act);
    char bs[120];
    ad_binding_format(&b, bs, sizeof bs);
    if (a->capture_action == act) SDL_snprintf(bs, sizeof bs, "...");
    row_text(a, &r, bs, st->hotkey_set[act] ? g->theme.fg : g->theme.dim);
    if (!r.stacked) {
      r.cx = x + w - (ui_button_width(u, "Change") + ui_button_width(u, "Add a key") + ui_button_width(u, "Reset") + 24 * s);
      if (r.cx < x + r.label_w + 80 * s) r.cx = x + r.label_w + 80 * s;
    }
    if (row_button(a, &r, "Change", a->capture_action == act && !a->capture_add ? UI_BTN_SELECTED : 0)) {
      a->capture_action = act;
      a->capture_add = false;
      a->set_msg[0] = 0;
    }
    if (row_button(a, &r, "Add a key", b.n >= AD_MAX_BINDINGS ? UI_BTN_DISABLED : (a->capture_action == act && a->capture_add ? UI_BTN_SELECTED : 0))) {
      a->capture_action = act;
      a->capture_add = true;
      a->set_msg[0] = 0;
    }
    if (row_button(a, &r, "Reset", st->hotkey_set[act] ? 0 : UI_BTN_DISABLED)) {
      st->hotkey_set[act] = false;
      if (a->capture_action == act) a->capture_action = -1;
      commit(a);
    }
    y += row_h(&r);
  }
  y += ui_wrapped_text(u, "Tab and Esc are reserved. Moving around the cells uses the arrow keys by default, and everything here works without a mouse except the measure tool.", x, y, w, g->theme.dim, true) + 4 * s;

  /* --- about --- */
  section_title(a, x, &y, w, "About");
  SDL_snprintf(buf, sizeof buf, "Adderall %s. No network, no accounts, no telemetry. It will absolutely, definitely change your life.", ADDERALL_VERSION);
  y += ui_wrapped_text(u, buf, x, y, w, g->theme.dim, true) + 6 * s;

  gfx_clip(g, NULL);
  u->use_clip = false;
  const float used = y - top + pad * 1.2f;
  if (fabsf(used - a->set_content_h) > 1.0f) {
    a->set_content_h = used;
    a->redraw = true;
  }
  if (u->want_visible && !a->map_open) {
    if (u->want_y0 < view.y) a->set_scroll -= view.y - u->want_y0 + 8 * s;
    else if (u->want_y1 > view.y + view.h) a->set_scroll += u->want_y1 - (view.y + view.h) + 8 * s;
  }
  if (a->capture_action >= 0 && !a->map_open) capture_hotkey(a);
  if (a->map_open) map_frame(a);
}

/* ---- first launch --------------------------------------------------------- */

static void first_frame(App *a) {
  ui_state *u = &a->ui;
  gfx *g = &a->g;
  int W, H;
  gfx_view_size(&a->g, &W, &H);
  const float s = g->scale, pad = 24 * s, lh = gfx_text_height(g);
  const float pw = fminf(W - 24 * s, 620 * s);
  const float fh = 42 * s;
  /* the panel is as tall as what was drawn last frame; the first frame guesses and draws again */
  const float ph = fminf(a->first_h > 0 ? a->first_h : 560 * s, H - 24 * s);
  ad_rect panel = {(W - pw) * 0.5f, fmaxf(12 * s, (H - ph) * 0.5f), pw, ph};
  ui_panel(u, panel);
  const float x = panel.x + pad, w = pw - 2 * pad;
  float y = panel.y + pad;
  gfx_text_fit(g, "Welcome to Adderall", x, y, w, g->theme.fg);
  y += lh * 1.4f;
  y += ui_wrapped_text(u, "A grid of squares is not going to change your life. But it is a start.", x, y, w, g->theme.dim, true) + 14 * s;

  y += ui_wrapped_text(u, "Your first habit (or skip, and start with an empty board):", x, y, w, g->theme.fg, true) + 6 * s;
  ad_rect fr = {x, y, w, fh};
  const int fres = ui_text_field(u, ID_FIRST_NAME, fr, a->first_name, sizeof a->first_name, AD_NAME_MAX_CHARS, "For example: Drink water");
  y += fh + 6 * s;
  if (a->popup_msg[0]) y += ui_wrapped_text(u, a->popup_msg, x, y, w, g->theme.fg, true);
  y += 12 * s;

  y += ui_wrapped_text(u, "How should your board be laid out? (You can change it later.)", x, y, w, g->theme.fg, true) + 6 * s;
  {
    /* side by side if they fit, else one above the other */
    const char *t1 = "Horizontal: a line to the right", *t2 = "Vertical: wraps downward";
    const bool side = w >= 520 * s;
    const float lw = side ? (w - 10 * s) / 2 : w;
    ad_rect l1 = {x, y, lw, fh}, l2 = side ? (ad_rect){x + lw + 10 * s, y, lw, fh} : (ad_rect){x, y + fh + 8 * s, lw, fh};
    if (ui_button(u, ID_FIRST_HORIZ, l1, t1, a->first_layout == AD_LAYOUT_HORIZONTAL ? UI_BTN_SELECTED : 0)) a->first_layout = AD_LAYOUT_HORIZONTAL;
    if (ui_button(u, ID_FIRST_VERT, l2, t2, a->first_layout == AD_LAYOUT_VERTICAL ? UI_BTN_SELECTED : 0)) a->first_layout = AD_LAYOUT_VERTICAL;
    y += (side ? fh : 2 * fh + 8 * s) + 14 * s;
  }
  y += ui_wrapped_text(u, "Already been at it? Say when it started and you can fill in the past next:", x, y, w, g->theme.fg, true) + 6 * s;
  y += back_row(a, x, y, w, &a->first_back, 1) + 18 * s;

  const float sw = ui_button_width(u, "Start"), kw = ui_button_width(u, "Skip");
  ad_rect start = {x + w - sw, y, sw, fh}, skip = {x + w - sw - 10 * s - kw, y, kw, fh};
  bool go = ui_button(u, ID_FIRST_START, start, "Start", UI_BTN_PRIMARY) || fres == 1;
  const bool skipped = ui_button(u, ID_FIRST_SKIP, skip, "Skip", UI_BTN_NORMAL);
  y += fh + pad;
  if (fabsf((y - panel.y) - a->first_h) > 1.0f) {
    a->first_h = y - panel.y;
    a->redraw = true;
  }
  if (!u->focus && !a->use_fingers) u->focus = ID_FIRST_NAME; /* on a phone, the keyboard waits until the field is tapped */
  if (go && !a->first_name[0]) {
    SDL_strlcpy(a->popup_msg, "Type a name, or choose Skip.", sizeof a->popup_msg);
    go = false;
  }
  if (go || skipped) {
    ad_name_result nr;
    int first_idx = -1;
    if (go) {
      int idx = -1;
      const ad_habit_result r = ad_model_create_from(&a->model, a->first_name, a->model.today - a->first_back, &idx, &nr);
      if (r == AD_HABIT_OK) first_idx = idx;
      if (r != AD_HABIT_OK) {
        SDL_snprintf(a->popup_msg, sizeof a->popup_msg, "%s", ad_habit_result_message(r, nr));
        return;
      }
    }
    a->model.settings.layout = a->first_layout;
    a->popup_msg[0] = 0;
    a->screen = SCREEN_BOARD;
    a->ui.focus = 0;
    commit(a);
    layout_view(a);
    ad_view_center_on(&a->view, a->model.today);
    if (first_idx >= 0 && a->model.habits[first_idx].setup) begin_setup(a, first_idx);
  }
}

/* ---- the frame ---------------------------------------------------------- */

/* Move the focused cell. dir: 0 left, 1 right, 2 up, 3 down. */
static void move_focus(App *a, int dir) {
  int bh[AD_MAX_BOARD];
  const int nb = board_habits(a, bh);
  if (nb == 0) return;
  layout_view(a);
  ad_view *v = &a->view;
  if (!a->cell_focus) {
    a->cell_focus = true;
    a->focus_row = 0;
    a->focus_day = a->model.today;
    if (a->focus_day < a->model.habits[bh[0]].start) a->focus_day = a->model.habits[bh[0]].start;
    a->kb_visible = true;
    scroll_to_day(a, a->focus_day, false);
    return; /* the first press only shows where the focus is */
  }
  ad_day starts[AD_MAX_BOARD];
  for (int i = 0; i < nb; i++) starts[i] = a->model.habits[bh[i]].start;
  int row = a->focus_row;
  ad_day day = a->focus_day;
  ad_view_move(v, starts, dir, &row, &day);
  a->focus_row = row;
  a->focus_day = day;
  a->kb_visible = true;
  scroll_to_day(a, day, false);
}

static void board_hotkeys(App *a) {
  ui_state *u = &a->ui;
  if (u->text_active) {
    return; /* typing in a field: letters are letters */
  }
  if (a->settings_open) {
    if (a->capture_action >= 0) return; /* the next key press is for the hotkey being changed */
    if (action_pressed(a, AD_ACT_SETTINGS)) {
      a->settings_open = false;
      a->map_open = false;
      return;
    }
    if (ui_take_key(u, SDLK_ESCAPE, 0)) {
      if (a->map_open) a->map_open = false;
      else a->settings_open = false;
    }
    return;
  }
  if (action_pressed(a, AD_ACT_SETTINGS)) {
    popup_close(a);
    a->settings_open = true;
    a->capture_action = -1;
    return;
  }
  if (action_pressed(a, AD_ACT_HABITS)) {
    if (a->popup_open) popup_close(a);
    else popup_open_now(a);
    return;
  }
  if (a->popup_open) {
    if (ui_take_key(u, SDLK_ESCAPE, 0)) {
      if (a->edit != EDIT_NONE || a->full_prompt) {
        a->edit = EDIT_NONE;
        a->full_prompt = false;
      } else popup_close(a);
    }
    return;
  }
  if (ui_take_key(u, SDLK_ESCAPE, 0)) u->focus = 0;
  if (action_pressed(a, AD_ACT_LAYOUT)) {
    a->model.settings.layout = a->model.settings.layout == AD_LAYOUT_HORIZONTAL ? AD_LAYOUT_VERTICAL : AD_LAYOUT_HORIZONTAL;
    commit(a);
    layout_view(a);
    ad_view_center_on(&a->view, a->model.today);
  }
  if (action_pressed(a, AD_ACT_TODAY)) {
    layout_view(a);
    scroll_to_day(a, a->model.today, true);
    if (a->cell_focus) a->focus_day = a->model.today;
  }
  if (u->focus != 0) return; /* a button has the keyboard: Enter and Space are for it */
  if (action_pressed(a, AD_ACT_LEFT)) move_focus(a, 0);
  if (action_pressed(a, AD_ACT_RIGHT)) move_focus(a, 1);
  if (action_pressed(a, AD_ACT_UP)) move_focus(a, 2);
  if (action_pressed(a, AD_ACT_DOWN)) move_focus(a, 3);
  if (a->cell_focus && a->kb_visible) {
    int bh[AD_MAX_BOARD];
    const int nb = board_habits(a, bh);
    if (a->focus_row < nb) {
      if (action_pressed(a, AD_ACT_FILL)) click_cell(a, bh[a->focus_row], a->focus_day, true);
      if (action_pressed(a, AD_ACT_SKIP)) click_cell(a, bh[a->focus_row], a->focus_day, false);
    }
  }
}

static void frame(App *a) {
  if (a->screen == SCREEN_BOARD) {
    bool need = false;
    update_clock(a, &need);
    if (need) commit(a);
  }
  gfx_refresh_scale(&a->g);
  gfx_begin_frame(&a->g);
  ui_begin_frame(&a->ui);
  a->modal = a->popup_open || a->settings_open;
  if (a->screen == SCREEN_FATAL) {
    fatal_frame(a);
  } else if (a->screen == SCREEN_FIRST) {
    first_frame(a);
  } else {
    board_hotkeys(a);
    board_frame(a);
    corner_buttons_frame(a);
    if (a->popup_open) habit_popup_frame(a);
    if (a->settings_open) settings_frame(a);
    if (ad_model_in_setup(&a->model) && !a->settings_open) setup_bar_frame(a);
    banners_frame(a);
  }
  ui_end_frame(&a->ui);
  gfx_end_frame(&a->g);
}

static void queue_key(ui_state *u, const SDL_KeyboardEvent *k) {
  if (u->nkeys < UI_MAX_KEYS) u->keys[u->nkeys++] = (ui_key){k->key, k->mod, k->repeat, false};
}

/* A finger landed on a cell that a press can start a gesture on? */
static bool touch_on_cell(App *a, float x, float y) {
  if (a->screen != SCREEN_BOARD || a->modal || ad_rect_has(a->banner_rect, x, y)) return false;
  int bh[AD_MAX_BOARD], row;
  ad_day day;
  const int nb = board_habits(a, bh);
  if (!ad_view_hit_cell(&a->view, x, y, &row, &day) || row >= nb) return false;
  return day >= a->model.habits[bh[row]].start;
}

/* Fingers become the clicks, scrolling and wheel the rest of the program knows. */
static void finger_event(App *a, const SDL_Event *e) {
  ui_state *u = &a->ui;
  int W, H;
  SDL_GetWindowSizeInPixels(a->win, &W, &H);
  const float x = e->tfinger.x * (float)W - (float)a->g.vx, y = e->tfinger.y * (float)H - (float)a->g.vy;
  const int64_t id = (int64_t)e->tfinger.fingerID;
  ad_touch_out o;
  memset(&o, 0, sizeof o);
  a->touch.slop = 10 * a->g.scale;
  switch (e->type) {
    case SDL_EVENT_FINGER_DOWN: ad_touch_down(&a->touch, id, x, y, SDL_GetTicks(), touch_on_cell(a, x, y), &o); break;
    case SDL_EVENT_FINGER_MOTION: ad_touch_move(&a->touch, id, x, y, &o); break;
    case SDL_EVENT_FINGER_UP: ad_touch_up(&a->touch, id, false, &o); break;
    default: ad_touch_up(&a->touch, id, true, &o); break;
  }
  u->touch = true;
  if (o.has_pointer) {
    u->mx = o.x;
    u->my = o.y;
    u->mouse_in = true;
    u->mouse_moved = true;
  }
  u->pan_x += o.pan_x;
  u->pan_y += o.pan_y;
  if (o.cancel) {
    a->drag_active = false;
    a->dragged = false;
    u->lpress = u->ldown = false;
  }
  if (o.press) u->lpress = u->ldown = true;
  if (o.release) {
    u->lrelease = true;
    u->ldown = false;
  }
  if (o.drop_pointer) u->drop_pointer = true;
  a->redraw = true;
}

#ifdef __ANDROID__
/* The system back button: close what is open, else leave the app. */
static void back_pressed(App *a) {
  ui_state *u = &a->ui;
  if (a->screen != SCREEN_BOARD) {
    SDL_SendAndroidBackButton();
    return;
  }
  if (a->notice[0]) {
    a->notice[0] = 0;
    return;
  }
  if (a->popup_open || a->settings_open || a->map_open || u->focus != 0 || a->capture_action >= 0) {
    if (u->nkeys < UI_MAX_KEYS) u->keys[u->nkeys++] = (ui_key){SDLK_ESCAPE, 0, false, false};
    return;
  }
  SDL_SendAndroidBackButton();
}
#endif

static void handle_event(App *a, const SDL_Event *e) {
  ui_state *u = &a->ui;
  const float d = a->g.density;
  switch (e->type) {
    case SDL_EVENT_QUIT: a->quit = true; break;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE: u->mouse_in = false; break;
    case SDL_EVENT_MOUSE_MOTION:
      u->mx = e->motion.x * d - a->g.vx;
      u->my = e->motion.y * d - a->g.vy;
      u->mouse_in = true;
      u->mouse_moved = true;
      u->touch = false;
      break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
      u->mx = e->button.x * d - a->g.vx;
      u->my = e->button.y * d - a->g.vy;
      u->mouse_in = true;
      u->touch = false;
      if (e->button.button == SDL_BUTTON_LEFT) u->lpress = u->ldown = true;
      if (e->button.button == SDL_BUTTON_RIGHT) u->rpress = u->rdown = true;
      break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
      if (e->button.button == SDL_BUTTON_LEFT) {
        u->lrelease = true;
        u->ldown = false;
      }
      if (e->button.button == SDL_BUTTON_RIGHT) {
        u->rrelease = true;
        u->rdown = false;
      }
      break;
    case SDL_EVENT_MOUSE_WHEEL: {
      float dy = e->wheel.y, dx = e->wheel.x;
      if (e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED) {
        dy = -dy;
        dx = -dx;
      }
      u->wheel_x += dx;
      u->wheel_y += dy;
      break;
    }
    case SDL_EVENT_KEY_DOWN:
#ifdef __ANDROID__
      if (e->key.key == SDLK_AC_BACK) {
        back_pressed(a);
        break;
      }
#endif
      queue_key(u, &e->key);
      break;
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
      if (a->use_fingers && e->tfinger.touchID != SDL_MOUSE_TOUCHID) finger_event(a, e);
      break;
    case SDL_EVENT_RENDER_DEVICE_RESET:
    case SDL_EVENT_RENDER_TARGETS_RESET:
      /* the graphics were lost (a phone does this when the app is put away): draw everything again */
      gfx_clear_caches(&a->g);
      map_free_textures(a);
      a->redraw = true;
      break;
    case SDL_EVENT_DID_ENTER_FOREGROUND:
      /* a phone may have thrown the graphics memory away while the app was put aside: make every picture again */
      gfx_clear_caches(&a->g);
      map_free_textures(a);
      a->redraw = true;
      break;
    case SDL_EVENT_WINDOW_SAFE_AREA_CHANGED:
    case SDL_EVENT_WINDOW_RESIZED:
      a->redraw = true;
      break;
    case SDL_EVENT_USER:
    default:
      if (a->font_event && e->type == a->font_event) {
        if (e->user.code == 1) {
          SDL_snprintf(a->notice, sizeof a->notice, "The file chooser could not be opened on this system.");
        } else if (e->user.data1) {
          char *path = (char *)e->user.data1;
#ifdef __ANDROID__
          char local[AD_PATH_MAX];
          if (strncmp(path, "content://", 10) == 0) {
            /* the system picker gives a temporary address, not a path: keep our own copy */
            if (!android_import_font(path, a->store.dir, local, sizeof local)) {
              SDL_snprintf(a->notice, sizeof a->notice, "Could not read that font file.");
              SDL_free(path);
              break;
            }
            SDL_free(path);
            path = SDL_strdup(local);
          }
#endif
          if (strlen(path) >= sizeof a->model.settings.font) {
            SDL_snprintf(a->notice, sizeof a->notice, "That file path is too long.");
          } else {
            char old[sizeof a->model.settings.font];
            SDL_strlcpy(old, a->model.settings.font, sizeof old);
            SDL_strlcpy(a->model.settings.font, path, sizeof a->model.settings.font);
            apply_settings(a);
            /* apply_settings falls back to the built-in font and says why when the file is no good */
            const bool rejected = strcmp(a->g.font_path, path) != 0;
            if (rejected) {
              SDL_strlcpy(a->model.settings.font, old, sizeof a->model.settings.font);
              apply_settings(a);
            }
            commit(a);
#ifdef __ANDROID__
            /* our own copies of picked fonts live in the data folder: drop the one no longer used */
            const size_t dl = strlen(a->store.dir);
            if (rejected && strncmp(path, a->store.dir, dl) == 0) ad_plat_remove(path);
            else if (!rejected && strcmp(old, path) != 0 && strncmp(old, a->store.dir, dl) == 0) ad_plat_remove(old);
#endif
          }
          SDL_free(path);
        }
      } else if (a->export_event && e->type == a->export_event && e->user.data1) {
#ifdef __ANDROID__
        export_to(a, (const char *)e->user.data1);
#endif
        SDL_free(e->user.data1);
      }
      break;
    case SDL_EVENT_TEXT_INPUT:
      SDL_strlcat(u->text, e->text.text, sizeof u->text);
      u->editing[0] = 0; /* what was being composed has just been committed */
      break;
    case SDL_EVENT_TEXT_EDITING: SDL_strlcpy(u->editing, e->edit.text ? e->edit.text : "", sizeof u->editing); break;
    case SDL_EVENT_SCREEN_KEYBOARD_SHOWN:
    case SDL_EVENT_SCREEN_KEYBOARD_HIDDEN:
      u->reveal_until = SDL_GetTicks() + 1200; /* the page changes size: keep the field in view */
      a->redraw = true;
      break;
  }
}

/* ---- entry ------------------------------------------------------------- */

int app_run(int argc, char **argv) {
  App a;
  memset(&a, 0, sizeof a);
  const char *shot = NULL;
  const char *data_dir = SDL_getenv("ADDERALL_DATA_DIR");
  int win_w = 1000, win_h = 600;
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) shot = argv[++i];
    else if (strcmp(argv[i], "--size") == 0 && i + 1 < argc) sscanf(argv[++i], "%dx%d", &win_w, &win_h);
    else if (strcmp(argv[i], "--data-dir") == 0 && i + 1 < argc) data_dir = argv[++i];
  }
  if (data_dir && !data_dir[0]) data_dir = NULL;

#ifdef __ANDROID__
  /* A phone: fingers are handled by touch.c (so SDL must not also pretend they are a mouse), and the back button
   * is ours to answer. The data lives in the app's own private folder. */
  a.use_fingers = true;
  SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
  SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
  SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
  static char android_dir[AD_PATH_MAX];
  if (!data_dir && android_data_dir(android_dir, sizeof android_dir)) data_dir = android_dir;
#endif
  ad_touch_init(&a.touch, 10);

  if (!SDL_Init(SDL_INIT_VIDEO)) {
    fprintf(stderr, "Adderall: could not start SDL: %s\n", SDL_GetError());
    return 1;
  }
  if (!TTF_Init()) {
    fprintf(stderr, "Adderall: could not start text drawing: %s\n", SDL_GetError());
    SDL_Quit();
    return 1;
  }
  if (!SDL_CreateWindowAndRenderer("Adderall", win_w, win_h, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY, &a.win, &a.ren)) {
    fprintf(stderr, "Adderall: could not open a window: %s\n", SDL_GetError());
    TTF_Quit();
    SDL_Quit();
    return 1;
  }
#ifndef __ANDROID__
  SDL_SetWindowMinimumSize(a.win, 480, 320);
#endif
  SDL_SetRenderVSync(a.ren, 1);
  gfx_init(&a.g, a.win, a.ren);
  a.ui.g = &a.g;
  if (!resource_path("fonts/Inter-Regular.otf", a.bundled_font, sizeof a.bundled_font) ||
      !gfx_set_font(&a.g, a.bundled_font, NULL, 16)) {
    fprintf(stderr, "Adderall: could not load the bundled font.\n");
    return 1;
  }

  /* open the data file */
  char msg[400];
  ad_parse_error perr;
  const ad_open_status st = ad_store_open(&a.store, data_dir, &a.model, &perr, msg, sizeof msg);
  a.store_open = true;
  {
    char zf[1100];
    if (resource_path("zoneinfo/zone.tab", zf, sizeof zf)) {
      zf[strlen(zf) - strlen("/zone.tab")] = 0;
      SDL_snprintf(a.zoneinfo_dir, sizeof a.zoneinfo_dir, "%s", zf);
      a.nzones = ad_zones_load(a.zoneinfo_dir, &a.zones);
    }
    if (a.nzones == 0) {
      fprintf(stderr, "Adderall: could not find its bundled time zone data.\n");
      return 1;
    }
    apply_timezone(&a);
    ad_model_set_clock(&a.model, clock_day(&a));
  }
  a.capture_action = -1;
  a.map_sel = -1;
  a.map_hl_q = -9999;
  a.font_event = SDL_RegisterEvents(2);
  a.export_event = a.font_event ? a.font_event + 1 : 0;
  apply_settings(&a);
#ifdef __ANDROID__
  a.first_layout = AD_LAYOUT_VERTICAL; /* a tall, narrow screen suits lines that wrap downward */
#else
  a.first_layout = AD_LAYOUT_HORIZONTAL;
#endif
  switch (st) {
    case AD_OPEN_OK: break;
    case AD_OPEN_FRESH: a.screen = SCREEN_FIRST; break;
    case AD_OPEN_FROM_BACKUP: SDL_snprintf(a.notice, sizeof a.notice, "%s", msg); break;
    case AD_OPEN_LOCKED: set_fatal(&a, "Adderall is already running", msg, false); break;
    case AD_OPEN_IO_ERROR: set_fatal(&a, "Adderall can't open its data", msg, false); break;
    case AD_OPEN_PARSE_ERROR: {
      char why[300], text[1200];
      ad_parse_error_describe(&perr, why, sizeof why);
      if (msg[0]) SDL_snprintf(text, sizeof text, "%s\n\n%s", msg, why);
#ifdef __ANDROID__
      else if (perr.status == AD_PARSE_LINE)
        SDL_snprintf(text, sizeof text, "Adderall can't read line %d of your data file, so it has left the file exactly as it is.\n\n    %s\n\nProblem: %s.\n\nYou can save a copy of the file to look at on a computer, or use the backup if there is one.", perr.line, perr.text, perr.message);
#endif
      else if (perr.status == AD_PARSE_LINE)
        SDL_snprintf(text, sizeof text, "Adderall can't read line %d of your data file, so it has left the file exactly as it is.\n\n    %s\n\nProblem: %s.\n\nFix that line in a text editor, or move the file away, then start Adderall again.", perr.line, perr.text, perr.message);
      else SDL_snprintf(text, sizeof text, "%s\n\nYour data file has been left exactly as it is.", why);
      set_fatal(&a, "Your data file needs a look", text, ad_plat_file_exists(a.store.backup));
      break;
    }
  }

  layout_view(&a);
  ad_view_center_on(&a.view, a.model.today);

  if (shot) {
    frame(&a);
    frame(&a);
    SDL_Surface *s = SDL_RenderReadPixels(a.ren, NULL);
    if (s) {
      SDL_SaveBMP(s, shot);
      SDL_DestroySurface(s);
    }
  } else {
    while (!a.quit) {
      SDL_Event e;
      const Uint64 now = SDL_GetTicks();
      const int wait = a.anim_on ? 8 : (ad_touch_active(&a.touch) ? 30 : (a.tip_until > now ? 100 : 500));
      if (SDL_WaitEventTimeout(&e, wait)) {
        do handle_event(&a, &e);
        while (SDL_PollEvent(&e));
      }
      frame(&a);
      for (int again = 0; a.redraw && again < 3; again++) {
        a.redraw = false;
        frame(&a);
      }
      if (a.ui.text_active != SDL_TextInputActive(a.win)) {
        if (a.ui.text_active) SDL_StartTextInput(a.win);
        else SDL_StopTextInput(a.win);
      }
    }
  }

  if (a.store_open) ad_store_close(&a.store);
  map_free_textures(&a);
  if (a.map_loaded) ad_map_free(&a.map);
  free(a.zone_std);
  free(a.zone_order);
  ad_tz_free(a.tz);
  free(a.zones);
  ad_model_free(&a.model);
  gfx_shutdown(&a.g);
  SDL_DestroyRenderer(a.ren);
  SDL_DestroyWindow(a.win);
  TTF_Quit();
  SDL_Quit();
  return 0;
}
