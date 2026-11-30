#include "android.h"

#include <SDL3/SDL.h>
#include <jni.h>
#include <stdlib.h>
#include <string.h>

#include "platform.h"

#define MAX_FONT_BYTES (64u * 1024u * 1024u)

bool android_data_dir(char *out, size_t cap) {
  const char *base = SDL_GetAndroidInternalStoragePath();
  if (!base || !*base) return false;
  return SDL_snprintf(out, cap, "%s/adderall", base) < (int)cap;
}

/* Make the folder that will hold `path`. */
static bool make_parent(const char *path) {
  char dir[AD_PATH_MAX];
  if (SDL_strlcpy(dir, path, sizeof dir) >= sizeof dir) return false;
  char *slash = strrchr(dir, '/');
  if (!slash) return true;
  *slash = 0;
  return ad_plat_mkdir_p(dir);
}

/* One asset, written out to `dest`. */
static bool unpack(const char *asset, const char *dest) {
  size_t n = 0;
  void *data = SDL_LoadFile(asset, &n);
  if (!data) return false;
  const bool ok = make_parent(dest) && ad_plat_write_durable(dest, data, n);
  SDL_free(data);
  return ok;
}

bool android_resource_root(char *out, size_t cap) {
  const char *base = SDL_GetAndroidInternalStoragePath();
  if (!base || !*base) return false;
  char root[AD_PATH_MAX], stamp[AD_PATH_MAX];
  if (SDL_snprintf(root, sizeof root, "%s/res/", base) >= (int)sizeof root) return false;
  SDL_snprintf(stamp, sizeof stamp, "%sFILES.txt", root);

  /* data/FILES.txt is written by the build: one "path<TAB>size" line per bundled file. */
  size_t mlen = 0;
  char *manifest = (char *)SDL_LoadFile("data/FILES.txt", &mlen);
  if (!manifest) return false;

  bool ok = true;
  char *old = NULL;
  size_t olen = 0;
  const bool fresh = ad_plat_read_file(stamp, &old, &olen, NULL) && olen == mlen && memcmp(old, manifest, mlen) == 0;
  free(old);
  if (!fresh) {
    /* The stamp is written last, so a half-finished unpack is simply done again next time. */
    ad_plat_remove(stamp);
    char *copy = (char *)malloc(mlen + 1);
    if (!copy) {
      SDL_free(manifest);
      return false;
    }
    memcpy(copy, manifest, mlen);
    copy[mlen] = 0;
    for (char *line = strtok(copy, "\r\n"); line && ok; line = strtok(NULL, "\r\n")) {
      char *tab = strchr(line, '\t');
      if (tab) *tab = 0;
      if (!*line || strstr(line, "..")) continue; /* never write outside our own folder */
      char asset[AD_PATH_MAX], dest[AD_PATH_MAX];
      SDL_snprintf(asset, sizeof asset, "data/%s", line);
      SDL_snprintf(dest, sizeof dest, "%sdata/%s", root, line);
      ok = unpack(asset, dest);
    }
    free(copy);
    if (ok) ok = ad_plat_write_durable(stamp, manifest, mlen);
  }
  SDL_free(manifest);
  if (!ok) return false;
  return SDL_strlcpy(out, root, cap) < cap;
}

bool android_import_font(const char *uri, const char *dir, char *out, size_t cap) {
  size_t n = 0;
  void *data = SDL_LoadFile(uri, &n);
  if (!data) return false;
  bool ok = n > 0 && n <= MAX_FONT_BYTES;
  if (ok) {
    /* a new name each time: the font in use is cached by its path */
    SDL_snprintf(out, cap, "%s/fonts/font-%llu.ttf", dir, (unsigned long long)SDL_GetTicks() + (unsigned long long)ad_plat_now() * 1000ull);
    ok = make_parent(out) && ad_plat_write_durable(out, data, n);
  }
  SDL_free(data);
  return ok;
}

/* ---- the on-screen keyboard -------------------------------------------------- */

/* Written by the Android UI thread (AdderallActivity.java), read by the program's own thread. */
static SDL_AtomicInt keyboard_px;

JNIEXPORT void JNICALL Java_io_github_doggydoggywhatnow_adderall_AdderallActivity_nativeKeyboardHeight(JNIEnv *env, jclass cls, jint pixels) {
  (void)env;
  (void)cls;
  SDL_SetAtomicInt(&keyboard_px, pixels > 0 ? (int)pixels : 0);
}

int android_keyboard_height(void) { return SDL_GetAtomicInt(&keyboard_px); }
