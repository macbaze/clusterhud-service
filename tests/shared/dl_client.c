/* dl_client - a client that reaches the library only through dlopen("libclusterhud.so"), as an app does that carries no
 * clusterhud code of its own (iDriveDeck's ShiftDeck worker). Resolves every public name of include/clusterhud.h, then claims
 * the HUD's SIDE area and sends one drawing of two text lines. Usage: dl_client <library> [app]. Exit 0 when the drawing went
 * out and the area info said the area takes drawings; 2 a missing name; 3 the service never answered; 4 a refusal. */
#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "clusterhud.h"

static const char *const k_names[] = {
  "chs_open", "chs_close", "chs_fd", "chs_poll", "chs_caps", "chs_area_info", "chs_bitmap_probe", "chs_last_limit",
  "chs_claim", "chs_release", "chs_urgent", "chs_guidance", "chs_from_iap2", "chs_from_android_auto", "chs_from_androidx",
  "chs_draw", "chs_bitmap", "chs_video", "chs_pref_get", "chs_pref_set"};

static void nap(void) { struct timespec ts = {0, 20000000}; nanosleep(&ts, 0); }

int main(int argc, char **argv)
{
  chs_t *(*op)(const char *, uint32_t);
  void (*cl)(chs_t *);
  int (*po)(chs_t *, struct chs_event *);
  int (*claim)(chs_t *, uint8_t, uint8_t, uint8_t, uint32_t);
  int (*info)(chs_t *, uint8_t, uint8_t, struct chs_area_info *);
  int (*draw)(chs_t *, uint8_t, uint8_t, const struct chs_drawing *);
  static struct chs_drawing d;
  struct chs_area_info ai;
  struct chs_event ev;
  void *lib;
  unsigned i;
  int rc = CHS_E_PENDING, tries;
  chs_t *c;

  if (argc < 2) return 1;
  lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if (!lib) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 2; }
  for (i = 0; i < sizeof k_names / sizeof k_names[0]; i++)
    if (!dlsym(lib, k_names[i])) { fprintf(stderr, "missing %s\n", k_names[i]); return 2; }
  *(void **)&op = dlsym(lib, "chs_open");
  *(void **)&cl = dlsym(lib, "chs_close");
  *(void **)&po = dlsym(lib, "chs_poll");
  *(void **)&claim = dlsym(lib, "chs_claim");
  *(void **)&info = dlsym(lib, "chs_area_info");
  *(void **)&draw = dlsym(lib, "chs_draw");

  c = op(argc > 2 ? argv[2] : "dltest", CHS_ABI);
  if (!c) return 1;
  claim(c, CHS_DISPLAY_HUD, CHS_AREA_SIDE, CHS_KIND_DRAWING, 0);
  for (tries = 0; tries < 250 && rc == CHS_E_PENDING; tries++) {
    rc = info(c, CHS_DISPLAY_HUD, CHS_AREA_SIDE, &ai);
    if (rc == CHS_E_PENDING) { while (po(c, &ev) > 0) { } nap(); }
  }
  if (rc != CHS_OK) { fprintf(stderr, "area info: %d\n", rc); cl(c); return 3; }
  printf("area %ux%u roles 0x%x chars %u kinds 0x%x\n", ai.width, ai.height, ai.text_roles, ai.text_chars, ai.installed & ai.allowed);
  if (!(ai.installed & ai.allowed & CHS_KIND_DRAWING) || !(ai.text_roles & (1u << CHS_TEXT_LINE1))) { cl(c); return 4; }
  memset(&d, 0, sizeof d);
  d.bar = CHS_DRAW_NO_BAR;
  d.n_text = 2;
  d.text[0].role = CHS_TEXT_LINE1;
  snprintf(d.text[0].text, sizeof d.text[0].text, "6200 RPM");
  d.text[1].role = CHS_TEXT_LINE2;
  snprintf(d.text[1].text, sizeof d.text[1].text, "100 km/h");
  rc = draw(c, CHS_DISPLAY_HUD, CHS_AREA_SIDE, &d);
  printf("draw %d\n", rc);
  for (tries = 0; tries < 50; tries++) {     /* about a second: the service picks it up at its next tick */
    while ((rc = po(c, &ev)) > 0) {
      printf("event %d display %u area %u detail %u app %s\n", ev.type, ev.display, ev.area, ev.detail, ev.app);
      if (ev.type == CHS_EV_REFUSED) { cl(c); return 4; }
    }
    nap();
  }
  cl(c);
  return 0;
}
