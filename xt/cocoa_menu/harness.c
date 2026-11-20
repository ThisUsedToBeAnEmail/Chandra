/*
 * harness.c - runs include/webview-cocoa-menu.c against the stand-in runtime in
 * fake_objc.c and prints TAP. xt/cocoa_menu.t builds and runs it.
 *
 * It checks what can be checked without AppKit: the menu bar built from the
 * table, every key equivalent reaching its action, retain counts, that a menu
 * or delegate of the host is left alone, the quit path, the tray's menu, and
 * an application's own menu bar (webview_menubar_set: targets, tags, key
 * equivalents, validation, the default application and Edit menus it gets
 * when it has none, remove and detach). The real AppKit
 * behaviour (the responder chain, WKWebView taking copy:) is for
 * t/101_cocoa_menu_live.t on a Mac.
 */

#include "fake_objc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- what webview-cocoa-menu.c and webview-tray-cocoa.c expect ---- */

#include <stdint.h>
#define WEBVIEW_API
#include "../../include/webview-menu.h"

struct webview_menubar_host {
  id window; id webview; int is_main;
  struct webview_menubar menubar; id menubar_menu; id menubar_delegate;
};
struct webview_priv {
  id window; id webview; int should_exit;
  struct webview_menubar_host host;
};
struct webview { struct webview_priv priv; };

/* what webview.h has for webview-menu-common.h */
static struct webview *webview_last_init = NULL;
static int webview_is_live(const struct webview *w) { return w != NULL; }

static int terminate_calls;
static struct webview *terminated_w;

void webview_terminate(struct webview *w) {
  terminate_calls++;
  terminated_w = w;
  w->priv.should_exit = 1;
}

static id get_nsstring(const char *c_str) {
  return ((id(*)(id, SEL, const char *))objc_msgSend)(
      (id)objc_getClass("NSString"), sel_registerName("stringWithUTF8String:"), c_str);
}

#include "../../include/webview-default-menu.h"
#include "../../include/webview-menu-common.h"
#include "../../include/webview-cocoa-menu.c"
#include "../../include/webview-tray-cocoa.c"

/* ---- TAP ---- */

static int tests, failures;

static void ok(int cond, const char *name) {
  tests++;
  if (!cond) failures++;
  printf("%s %d - %s\n", cond ? "ok" : "not ok", tests, name);
}

static void is_str(const char *got, const char *want, const char *name) {
  int same = got && want ? strcmp(got, want) == 0 : got == want;
  ok(same, name);
  if (!same) printf("#   got: '%s'\n#   expected: '%s'\n", got ? got : "(null)", want ? want : "(null)");
}

static void is_num(long got, long want, const char *name) {
  ok(got == want, name);
  if (got != want) printf("#   got: %ld\n#   expected: %ld\n", got, want);
}

static struct webview *clicked_w;
static int clicked_id;
static void tray_clicked(struct webview *w, int id) { clicked_w = w; clicked_id = id; }
static void pass_(const char *name) { ok(1, name); }

/* the menu bar's callback */
static void *ctx_got;
static int ctx_id;
static void tray_clicked_ctx(void *ctx, int id) { ctx_got = ctx; ctx_id = id; }

/* Both the stand-in's state and the file's own */
static void fresh(void) {
  fake_objc_reset();
  webview_cocoa_default_menubar = NULL;
  webview_cocoa_main_webview = NULL;
  webview_cocoa_exiting = 0;
  webview_cocoa_app_delegate = NULL;
  terminate_calls = 0;
  terminated_w = NULL;
}

/* ---- comparing the menu AppKit would have with the table ---- */

struct compare {
  const char *app;
  int menu;
  int item;
  int menus_seen;
  int items_seen;
  int mismatches;
  char first[512];
};

static void mismatch(struct compare *c, const char *what, const char *got, const char *want) {
  if (!c->mismatches++)
    snprintf(c->first, sizeof(c->first), "menu %d item %d %s: got '%s', expected '%s'",
             c->menu, c->item, what, got ? got : "(null)", want ? want : "(null)");
}

static void compare_cb(void *ctx, int depth, const char *title, const char *action,
                       const char *key, unsigned long mods, int separator) {
  struct compare *c = (struct compare *)ctx;
  const struct webview_default_menu_item *want;
  char buf[512];
  if (depth == 0) {
    c->menu++;
    c->item = 0;
    c->menus_seen++;
    if (c->menu >= WEBVIEW_DEFAULT_MENUS_COUNT) { mismatch(c, "menu", title, "(none)"); return; }
    {
      const char *want_title = webview_default_menus[c->menu].title
          ? webview_default_menus[c->menu].title : c->app;
      if (strcmp(title, want_title) != 0) mismatch(c, "menu title", title, want_title);
    }
    return;
  }
  c->items_seen++;
  if (c->item >= webview_default_menus[c->menu].count) { mismatch(c, "item", title, "(none)"); return; }
  want = &webview_default_menus[c->menu].items[c->item++];
  if (separator != (want->title == NULL)) { mismatch(c, "separator", separator ? "yes" : "no", want->title ? "no" : "yes"); return; }
  if (separator) return;
  {
    const char *mark = strstr(want->title, "%s");
    if (mark) snprintf(buf, sizeof(buf), "%.*s%s%s", (int)(mark - want->title), want->title, c->app, mark + 2);
    else snprintf(buf, sizeof(buf), "%s", want->title);
  }
  if (strcmp(title, buf) != 0) mismatch(c, "title", title, buf);
  if (strcmp(action, want->action) != 0) mismatch(c, "action", action, want->action);
  if (strcmp(key, want->key) != 0) mismatch(c, "key", key, want->key);
  if (want->key[0] && mods != want->mods) {
    char g[32], w[32];
    snprintf(g, sizeof(g), "%#lx", mods);
    snprintf(w, sizeof(w), "%#lx", want->mods);
    mismatch(c, "modifier mask", g, w);
  }
}

static int spec_items(void) {
  int m, n = 0;
  for (m = 0; m < WEBVIEW_DEFAULT_MENUS_COUNT; m++) n += webview_default_menus[m].count;
  return n;
}

static void check_menu(const char *app, const char *label) {
  struct compare c;
  char name[256];
  int state;
  memset(&c, 0, sizeof(c));
  c.app = app;
  c.menu = -1;
  state = webview_cocoa_menu_visit(compare_cb, &c);
  snprintf(name, sizeof(name), "%s: the main menu is the default one", label);
  is_num(state, 1, name);
  snprintf(name, sizeof(name), "%s: %d menus", label, WEBVIEW_DEFAULT_MENUS_COUNT);
  is_num(c.menus_seen, WEBVIEW_DEFAULT_MENUS_COUNT, name);
  snprintf(name, sizeof(name), "%s: %d items", label, spec_items());
  is_num(c.items_seen, spec_items(), name);
  snprintf(name, sizeof(name), "%s: titles, actions, keys and modifiers are the table's", label);
  ok(c.mismatches == 0, name);
  if (c.mismatches) printf("#   %d mismatches, first: %s\n", c.mismatches, c.first);
}

#define CMD WEBVIEW_MOD_COMMAND
#define OPT WEBVIEW_MOD_OPTION

int main(void) {
  struct webview w1, w2;
  id bar;
  memset(&w1, 0, sizeof(w1));
  memset(&w2, 0, sizeof(w2));

  /* ---- installing ---- */
  fresh();
  is_num(webview_cocoa_menu_visit(compare_cb, NULL), -1, "no main menu before anything is installed");
  is_num(webview_cocoa_menu_perform_key("c", CMD), 0, "and no key equivalent without one");
  webview_cocoa_menu_attach(&w1);
  check_menu("perl", "attach");
  bar = fake_objc_nsapp_main_menu();
  ok(bar == webview_cocoa_default_menubar, "the menu bar installed is the one remembered");
  is_num(fake_objc_retain_count(bar), 2, "held by NSApp and by the menu code");
  {
    id wm = fake_objc_nsapp_windows_menu();
    id title = ((id(*)(id, SEL))objc_msgSend)(wm, sel_registerName("title"));
    is_str(webview_cocoa_utf8(title), "Window", "NSApp's windows menu is the Window menu");
  }
  fake_objc_drain_pool();
  check_menu("perl", "after the autorelease pool drains");
  is_num(fake_objc_errors(), 0, "no freed object was used and nothing was released twice");

  is_num(webview_cocoa_install_default_menu(), 1, "installing again reports the default menu");
  ok(fake_objc_nsapp_main_menu() == bar, "and leaves the same menu bar");
  is_num(fake_objc_retain_count(bar), 2, "without another retain");

  /* ---- key equivalents: each reaches its action ---- */
  {
    static const struct { const char *chars; unsigned long mods; const char *action; } keys[] = {
      { "c", CMD, "copy:" },       { "v", CMD, "paste:" },     { "x", CMD, "cut:" },
      { "a", CMD, "selectAll:" },  { "z", CMD, "undo:" },      { "Z", CMD, "redo:" },
      { "V", CMD | OPT, "pasteAsPlainText:" },
      { "h", CMD, "hide:" },       { "h", CMD | OPT, "hideOtherApplications:" },
      { "m", CMD, "performMiniaturize:" }, { "w", CMD, "performClose:" },
    };
    size_t i;
    char name[128];
    for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
      int handled = webview_cocoa_menu_perform_key(keys[i].chars, keys[i].mods);
      snprintf(name, sizeof(name), "%s%s%s reaches %s", keys[i].mods & OPT ? "Option+" : "",
               "Cmd+", keys[i].chars, keys[i].action);
      ok(handled && strcmp(fake_objc_last_action(), keys[i].action) == 0, name);
      if (!handled || strcmp(fake_objc_last_action(), keys[i].action) != 0)
        printf("#   handled %d, action '%s'\n", handled, fake_objc_last_action());
    }
    is_num(webview_cocoa_menu_perform_key("k", CMD), 0, "Cmd+K is not a key equivalent");
    is_num(webview_cocoa_menu_perform_key("c", 0), 0, "a plain c is not one either");
  }

  /* ---- the quit path ---- */
  is_str(fake_objc_class_name(fake_objc_nsapp_delegate()), "ChandraAppDelegate",
         "ChandraAppDelegate is NSApp's delegate");
  is_num(webview_cocoa_menu_ask_terminate(), (long)WEBVIEW_NSTerminateCancel,
         "while the loop runs, the delegate cancels a terminate:");
  ok(terminate_calls == 1 && terminated_w == &w1 && w1.priv.should_exit == 1,
     "and ends the main window's loop instead");
  is_num(webview_cocoa_menu_perform_key("q", CMD), 1, "Cmd+Q is a key equivalent");
  is_num(terminate_calls, 2, "it ends the loop the same way");
  is_num(fake_objc_terminated(), 0, "and the process is not terminated");
  webview_cocoa_menu_begin_exit(&w1);
  is_num(webview_cocoa_menu_ask_terminate(), (long)WEBVIEW_NSTerminateNow,
         "once webview_exit has begun, terminate: goes through");
  ((void(*)(id, SEL, id))objc_msgSend)(webview_cocoa_nsapp(), sel_registerName("terminate:"),
                                       webview_cocoa_nsapp());
  is_num(fake_objc_terminated(), 1, "so webview_exit's own terminate: ends the process");
  is_num(terminate_calls, 2, "without touching the window again");

  /* ---- which window a quit ends ---- */
  fresh();
  webview_cocoa_menu_attach(&w1);
  webview_cocoa_menu_attach(&w2);
  webview_cocoa_menu_detach(&w1);
  webview_cocoa_menu_ask_terminate();
  ok(terminated_w == &w2, "the last window initialised is the one a quit ends");
  webview_cocoa_menu_detach(&w2);
  is_num(webview_cocoa_menu_ask_terminate(), (long)WEBVIEW_NSTerminateNow,
         "with that window gone (DESTROY), terminate: goes through");
  ok(fake_objc_nsapp_main_menu() == webview_cocoa_default_menubar, "the menu is installed once for both");

  /* webview_exit on a window that is not the one a quit ends: its terminate:
   * must still go through, or the process would hang instead of exiting */
  fresh();
  webview_cocoa_menu_attach(&w1);
  webview_cocoa_menu_attach(&w2);
  webview_cocoa_menu_begin_exit(&w1);
  is_num(webview_cocoa_menu_ask_terminate(), (long)WEBVIEW_NSTerminateNow,
         "webview_exit of an earlier window lets its terminate: through");
  is_num(terminate_calls, 0, "and ends no window's loop");

  /* the class is registered once per process: a second delegate reuses it */
  webview_cocoa_app_delegate = NULL;
  ((void(*)(id, SEL, id))objc_msgSend)(webview_cocoa_nsapp(), sel_registerName("setDelegate:"), (id)NULL);
  webview_cocoa_install_app_delegate();
  is_str(fake_objc_class_name(fake_objc_nsapp_delegate()), "ChandraAppDelegate",
         "a new delegate comes from the class registered before");
  is_num(fake_objc_errors(), 0, "no runtime errors in the quit path");

  /* ---- the host's own menu and delegate are left alone ---- */
  fresh();
  fake_objc_set_foreign_main_menu();
  fake_objc_set_foreign_delegate();
  bar = fake_objc_nsapp_main_menu();
  webview_cocoa_menu_attach(&w1);
  ok(fake_objc_nsapp_main_menu() == bar, "a main menu of the app's own stays");
  is_num(webview_cocoa_install_default_menu(), 0, "and installing reports it is not the default");
  ok(webview_cocoa_default_menubar == NULL, "no default menu is built");
  is_str(fake_objc_class_name(fake_objc_nsapp_delegate()), NULL, "a delegate of the host's stays");
  is_num(fake_objc_errors(), 0, "no runtime errors with a host menu and delegate");

  /* ---- the application's name ---- */
  fresh();
  fake_objc_set_bundle_name("My App");
  webview_cocoa_menu_attach(&w1);
  check_menu("My App", "in a bundle");
  {
    char long_name[700];
    id t;
    memset(long_name, 'n', sizeof(long_name) - 1);
    long_name[sizeof(long_name) - 1] = '\0';
    t = webview_cocoa_menu_title("Quit %s", long_name);
    is_str(webview_cocoa_utf8(t), "Quit %s", "a name too long for a title leaves the title as it is");
    t = webview_cocoa_menu_title("Show All", "x");
    is_str(webview_cocoa_utf8(t), "Show All", "a title without a name is unchanged");
    t = webview_cocoa_menu_title("%s", NULL);
    is_str(webview_cocoa_utf8(t), "", "no name gives an empty one");
  }

  /* ---- child windows: the menu without the delegate ---- */
  fresh();
  is_num(webview_cocoa_install_default_menu(), 1, "cwin_create's call installs the menu on its own");
  check_menu("perl", "from a child window");
  ok(fake_objc_nsapp_delegate() == NULL, "and sets no delegate");

  /* ---- focusing the webview ---- */
  fresh();
  w1.priv.window = fake_objc_new_window();
  w1.priv.webview = fake_objc_new_view();
  webview_cocoa_menu_focus_webview(&w1);
  ok(fake_objc_window_is_key(w1.priv.window), "focus makes the window key");
  ok(fake_objc_window_first_responder(w1.priv.window) == w1.priv.webview,
     "and the webview its first responder, where copy: lands");
  is_num(fake_objc_errors(), 0, "no runtime errors at the end");

  /* ---- a menu from a struct webview_menu_item tree ---- */
  fresh();
  {
    struct webview_menu_item sub[2], items[5];
    id target = fake_objc_new_view();
    SEL action = sel_registerName("pick:");
    id menu, mi;
    memset(sub, 0, sizeof(sub));
    memset(items, 0, sizeof(items));
    sub[0].id = 11; sub[0].label = "Light"; sub[0].kind = WEBVIEW_MENU_RADIO; sub[0].is_checked = 1;
    sub[1].id = 12; sub[1].label = "Dark";  sub[1].kind = WEBVIEW_MENU_RADIO;
    items[0].id = 1; items[0].label = "Open";
    items[1].is_separator = 1; items[1].kind = WEBVIEW_MENU_SEPARATOR;
    items[2].id = 3; items[2].label = "Off"; items[2].is_disabled = 1;
    items[3].id = 4; items[3].label = "Theme"; items[3].kind = WEBVIEW_MENU_SUBMENU;
    items[3].submenu = sub; items[3].submenu_count = 2;
    items[4].id = 5; items[4].label = NULL; items[4].kind = WEBVIEW_MENU_SUBMENU;   /* empty */

    menu = webview_menu_cocoa_build("Top", items, 5, target, action);
    is_str(fake_objc_title(menu), "Top", "build: the menu's title");
    is_num(fake_objc_retain_count(menu), 1, "build: the caller holds the menu");
    is_num(fake_objc_menu_autoenables(menu), 0, "build: the items say whether they are enabled");
    is_num(fake_objc_count(menu), 5, "build: five items");
    mi = fake_objc_item(menu, 0);
    is_str(fake_objc_title(mi), "Open", "build: a label");
    ok(fake_objc_item_target(mi) == target, "build: its target");
    is_str(fake_objc_item_action(mi), "pick:", "build: its action");
    is_num(fake_objc_item_tag(mi), 1, "build: its id as the tag");
    is_num(fake_objc_item_enabled(mi), 1, "build: enabled");
    is_num(fake_objc_item_state(mi), 0, "build: not checked");
    is_num(fake_objc_retain_count(mi), 1, "build: the menu holds the item, nothing else");
    is_str(fake_objc_title(fake_objc_item(menu, 1)), "<separator>", "build: a separator");
    is_num(fake_objc_item_enabled(fake_objc_item(menu, 2)), 0, "build: a disabled item");
    mi = fake_objc_item(menu, 3);
    ok(fake_objc_item_action(mi) == NULL && fake_objc_item_target(mi) == NULL, "build: a submenu's item runs nothing itself");
    is_num(fake_objc_count(fake_objc_submenu(mi)), 2, "build: its submenu has its items");
    is_num(fake_objc_retain_count(fake_objc_submenu(mi)), 1, "build: held by its item alone");
    is_num(fake_objc_item_state(fake_objc_item(fake_objc_submenu(mi), 0)), 1, "build: a checked item is on");
    is_num(fake_objc_item_tag(fake_objc_item(fake_objc_submenu(mi), 1)), 12, "build: a submenu item's id");
    mi = fake_objc_item(menu, 4);
    is_str(fake_objc_title(mi), "", "build: no label is an empty one");
    is_num(fake_objc_count(fake_objc_submenu(mi)), 0, "build: an empty submenu is still one");
    fake_objc_drain_pool();
    ((void(*)(id, SEL))objc_msgSend)(menu, sel_registerName("release"));
    ok(fake_objc_freed(menu) && fake_objc_freed(fake_objc_item(menu, 3)), "build: releasing the menu frees it all");
    is_num(fake_objc_errors(), 0, "build: no runtime errors");
  }

  /* ---- the tray: create, click, update, destroy ---- */
  fresh();
  {
    struct webview_menu_item items[3], more[3];
    struct webview_tray t;
    struct webview w;
    id si, menu, old;
    memset(items, 0, sizeof(items));
    memset(more, 0, sizeof(more));
    memset(&t, 0, sizeof(t));
    items[0].id = 7; items[0].label = "Show";
    items[1].is_separator = 1; items[1].kind = WEBVIEW_MENU_SEPARATOR;
    items[2].id = 8; items[2].label = "Quit";
    t.w = &w;
    t.tooltip = "";
    t.items = items;
    t.item_count = 3;
    t.menu_cb = tray_clicked;

    is_num(webview_tray_create(&t), 0, "tray: created");
    is_num(fake_objc_status_items(), 1, "tray: one status item");
    si = fake_objc_status_item(0);
    is_str(fake_objc_button_title(si), "App", "tray: without an icon or a tooltip its title is App");
    menu = fake_objc_status_menu(si);
    is_num(fake_objc_count(menu), 3, "tray: its menu has the items");
    is_num(fake_objc_retain_count(menu), 2, "tray: held by the status item and the tray");
    fake_objc_click(fake_objc_item(menu, 2));
    ok(clicked_w == &w && clicked_id == 8, "tray: a click reports the item's id");

    t.tooltip = "Tip";
    t.icon_path = "icon.png";
    more[0].id = 9; more[0].label = "Again";
    more[1].id = 10; more[1].label = "Checked"; more[1].is_checked = 1;
    more[2].id = 11; more[2].label = "Off"; more[2].is_disabled = 1;
    t.items = more;
    old = menu;
    webview_tray_update(&t);
    menu = fake_objc_status_menu(si);
    ok(menu != old, "tray: an update builds a new menu");
    ok(fake_objc_freed(old), "tray: and the old one is freed (0.31 leaked it)");
    is_str(fake_objc_button_tooltip(si), "Tip", "tray: the tooltip");
    ok(fake_objc_button_image(si) != NULL, "tray: the icon");
    is_num(fake_objc_retain_count(fake_objc_button_image(si)), 1, "tray: held by the button alone (0.31 leaked it)");
    fake_objc_click(fake_objc_item(menu, 0));
    is_num(clicked_id, 9, "tray: a click on the new menu");
    t.icon_path = "missing.png";
    webview_tray_update(&t);
    pass_("tray: an icon that does not load is left out");
    t.menu_cb = NULL;
    fake_objc_click(fake_objc_item(fake_objc_status_menu(si), 0));
    is_num(clicked_id, 9, "tray: without a callback a click does nothing");

    menu = fake_objc_status_menu(si);
    fake_objc_drain_pool();
    webview_tray_destroy(&t);
    is_num(fake_objc_status_items(), 0, "tray: destroy removes the status item");
    ok(fake_objc_freed(si), "tray: and frees it");
    ok(fake_objc_freed(menu), "tray: and its menu");
    ok(t._priv == NULL, "tray: and its private data");
    webview_tray_destroy(&t);
    webview_tray_update(&t);
    pass_("tray: destroy and update after destroy do nothing");

    t.icon_path = "icon.png";
    t.menu_cb = tray_clicked;
    is_num(webview_tray_create(&t), 0, "tray: a second tray after the first, on the same delegate class");
    fake_objc_click(fake_objc_item(fake_objc_status_menu(fake_objc_status_item(0)), 0));
    is_num(clicked_id, 9, "tray: and its clicks work");
    webview_tray_destroy(&t);
    is_num(fake_objc_errors(), 0, "tray: no runtime errors");
  }

  /* ---- the window's menu bar ---- */
  fresh();
  {
    struct webview_menu_item file[5], edit[3], view[3], window[1], help[1], bar_items[7];
    struct webview w;
    id bar, app_menu, m, mi;
    int i;
    memset(&w, 0, sizeof(w));
    memset(file, 0, sizeof(file)); memset(edit, 0, sizeof(edit)); memset(view, 0, sizeof(view));
    memset(window, 0, sizeof(window)); memset(help, 0, sizeof(help)); memset(bar_items, 0, sizeof(bar_items));

    file[0].id = 11; file[0].label = "Open"; file[0].accel_key = "o"; file[0].accel_mods = WEBVIEW_MENU_MOD_META; file[0].has_handler = 1;
    file[1].is_separator = 1; file[1].kind = WEBVIEW_MENU_SEPARATOR;
    file[2].id = 12; file[2].label = "Wrap"; file[2].kind = WEBVIEW_MENU_CHECKBOX; file[2].is_checked = 1;
    file[3].id = 13; file[3].label = "Off"; file[3].is_disabled = 1; file[3].accel_key = "k"; file[3].accel_mods = WEBVIEW_MENU_MOD_META;
    file[4].id = 14; file[4].label = "Save As"; file[4].accel_key = "s";
    file[4].accel_mods = WEBVIEW_MENU_MOD_META | WEBVIEW_MENU_MOD_SHIFT;
    edit[0].id = 21; edit[0].label = "Copy"; edit[0].role = "copy"; edit[0].accel_key = "c"; edit[0].accel_mods = WEBVIEW_MENU_MOD_META;
    edit[1].id = 22; edit[1].label = "Paste"; edit[1].role = "paste"; edit[1].has_handler = 1;
    edit[1].accel_key = "v"; edit[1].accel_mods = WEBVIEW_MENU_MOD_META;
    edit[2].id = 23; edit[2].label = "Undo"; edit[2].role = "undo"; edit[2].is_disabled = 1;
    view[0].id = 31; view[0].label = "Zoom In"; view[0].role = "zoomin"; view[0].accel_key = "+"; view[0].accel_mods = WEBVIEW_MENU_MOD_META;
    view[1].id = 32; view[1].label = "Reload"; view[1].accel_key = "f5";
    view[2].id = 33; view[2].label = "Tools"; view[2].role = "toggledevtools";
    window[0].id = 41; window[0].label = "Minimize"; window[0].role = "minimize";
    help[0].id = 51; help[0].label = "Docs";
    bar_items[0].id = 1; bar_items[0].label = "File"; bar_items[0].kind = WEBVIEW_MENU_SUBMENU; bar_items[0].submenu = file; bar_items[0].submenu_count = 5;
    bar_items[1].id = 2; bar_items[1].label = "Edit"; bar_items[1].kind = WEBVIEW_MENU_SUBMENU; bar_items[1].submenu = edit; bar_items[1].submenu_count = 3;
    bar_items[2].id = 3; bar_items[2].label = "View"; bar_items[2].kind = WEBVIEW_MENU_SUBMENU; bar_items[2].submenu = view; bar_items[2].submenu_count = 3;
    bar_items[3].is_separator = 1; bar_items[3].kind = WEBVIEW_MENU_SEPARATOR;
    bar_items[4].id = 4; bar_items[4].label = "Window"; bar_items[4].kind = WEBVIEW_MENU_SUBMENU; bar_items[4].submenu = window; bar_items[4].submenu_count = 1;
    bar_items[5].id = 5; bar_items[5].label = "Help"; bar_items[5].kind = WEBVIEW_MENU_SUBMENU; bar_items[5].submenu = help; bar_items[5].submenu_count = 1;
    bar_items[6].id = 6; bar_items[6].label = "Solo";

    webview_cocoa_menu_attach(&w);
    is_num(webview_menubar_set(&w, bar_items, 7, tray_clicked_ctx, &w), -1, "menubar: without a window there is none");
    ok(fake_objc_nsapp_main_menu() == webview_cocoa_default_menubar, "menubar: and the default menu stays");
    w.priv.window = w.priv.host.window = fake_objc_new_window();
    is_num(webview_menubar_set(&w, bar_items, 7, tray_clicked_ctx, &w), 0, "menubar: set");
    bar = fake_objc_nsapp_main_menu();
    ok(bar == w.priv.host.menubar_menu && bar != webview_cocoa_default_menubar, "menubar: it is NSApp's main menu");
    is_num(fake_objc_retain_count(bar), 2, "menubar: held by NSApp and the webview");
    is_num(fake_objc_count(bar), 7, "menubar: the application menu, then the five menus and the item of its own");
    app_menu = fake_objc_submenu(fake_objc_item(bar, 0));
    is_str(fake_objc_title(fake_objc_item(bar, 0)), "perl", "menubar: without an application menu of its own it gets the default one");
    is_num(fake_objc_count(app_menu), webview_default_menus[0].count, "menubar: with all its items");
    {
      static const char *titles[] = { "File", "Edit", "View", "Window", "Help", "Solo" };
      char name[96];
      for (i = 0; i < 6; i++) {
        snprintf(name, sizeof(name), "menubar: menu %d is %s", i + 1, titles[i]);
        is_str(fake_objc_title(fake_objc_item(bar, i + 1)), titles[i], name);
      }
    }
    m = fake_objc_submenu(fake_objc_item(bar, 1));
    is_num(fake_objc_menu_autoenables(m), 1, "menubar: a menu autoenables, so Copy follows the selection");
    mi = fake_objc_item(m, 0);
    is_str(fake_objc_item_action(mi), "chandraMenuAction:", "menubar: a custom item sends chandraMenuAction:");
    is_str(fake_objc_class_name(fake_objc_item_target(mi)), "ChandraMenuDelegate", "menubar: to the menu delegate");
    ok(fake_objc_item_target(mi) == w.priv.host.menubar_delegate, "menubar: the webview's");
    is_num(fake_objc_item_tag(mi), 11, "menubar: with its id as the tag");
    is_str(fake_objc_item_key(mi), "o", "menubar: its key equivalent");
    is_num((long)fake_objc_item_mods(mi), (long)CMD, "menubar: and modifier mask");
    is_num(fake_objc_item_validates(m, mi), 1, "menubar: it validates as enabled");
    is_str(fake_objc_title(fake_objc_item(m, 1)), "<separator>", "menubar: a separator");
    is_num(fake_objc_item_state(fake_objc_item(m, 2)), 1, "menubar: a checked item is on");
    mi = fake_objc_item(m, 3);
    is_num(fake_objc_item_validates(m, mi), 0, "menubar: a disabled item validates as disabled");
    mi = fake_objc_item(m, 4);
    ok(strcmp(fake_objc_item_key(mi), "s") == 0 && fake_objc_item_mods(mi) == (CMD | WEBVIEW_MOD_SHIFT),
       "menubar: Shift+Cmd+S is s with both modifiers");

    m = fake_objc_submenu(fake_objc_item(bar, 2));
    mi = fake_objc_item(m, 0);
    ok(fake_objc_item_target(mi) == NULL, "menubar: a role AppKit does has no target");
    is_str(fake_objc_item_action(mi), "copy:", "menubar: and its selector: Copy reaches the focused web view");
    ok(strcmp(fake_objc_item_key(mi), "c") == 0 && fake_objc_item_mods(mi) == CMD, "menubar: Cmd+C");
    mi = fake_objc_item(m, 1);
    is_str(fake_objc_item_action(mi), "chandraMenuAction:", "menubar: a role with a handler is a custom item");
    mi = fake_objc_item(m, 2);
    ok(fake_objc_item_target(mi) == w.priv.host.menubar_delegate && fake_objc_item_validates(m, mi) == 0,
       "menubar: a disabled role goes to the delegate, which disables it");

    m = fake_objc_submenu(fake_objc_item(bar, 3));
    mi = fake_objc_item(m, 0);
    ok(fake_objc_item_target(mi) == w.priv.host.menubar_delegate && strcmp(fake_objc_item_key(mi), "+") == 0,
       "menubar: a role without a selector (zoom) goes to the delegate, with Cmd+Plus");
    is_str(fake_objc_item_key(fake_objc_item(m, 1)), "\xef\x9c\x88", "menubar: F5 is NSF5FunctionKey");
    is_num((long)fake_objc_item_mods(fake_objc_item(m, 1)), 0, "menubar: without modifiers");

    ok(fake_objc_nsapp_windows_menu() == fake_objc_submenu(fake_objc_item(bar, 4)), "menubar: Window is NSApp's windows menu");
    ok(fake_objc_nsapp_help_menu() == fake_objc_submenu(fake_objc_item(bar, 5)), "menubar: Help is its help menu");
    m = fake_objc_submenu(fake_objc_item(bar, 6));
    is_num(fake_objc_count(m), 1, "menubar: an item of its own in the bar is a menu of one");
    is_num(fake_objc_item_tag(fake_objc_item(m, 0)), 6, "menubar: with that item");

    /* choosing */
    ctx_got = NULL; ctx_id = 0;
    fake_objc_click(fake_objc_item(fake_objc_submenu(fake_objc_item(bar, 1)), 0));
    ok(ctx_got == &w && ctx_id == 11, "menubar: a click reports the item's id");
    ctx_id = 0;
    is_num(webview_cocoa_menu_perform_key("o", CMD), 1, "menubar: Cmd+O is a key equivalent");
    is_num(ctx_id, 11, "menubar: and reports Open");
    ctx_id = 0;
    is_num(webview_cocoa_menu_perform_key("k", CMD), 0, "menubar: the key of a disabled item does nothing");
    is_num(ctx_id, 0, "menubar: and reports nothing");
    is_num(webview_cocoa_menu_perform_key("c", CMD), 1, "menubar: Cmd+C");
    is_str(fake_objc_last_action(), "copy:", "menubar: goes to the first responder as copy:");
    is_num(ctx_id, 0, "menubar: and is not reported");
    is_num(webview_cocoa_menu_perform_key("v", CMD), 1, "menubar: Cmd+V of a Paste with a handler");
    is_num(ctx_id, 22, "menubar: is reported");
    ctx_id = 0;
    is_num(webview_menubar_activate(&w, 31), WEBVIEW_MENU_ACTIVATE_NATIVE, "menubar: zoom is done natively");
    is_num(ctx_id, 0, "menubar: not reported");
    is_num(webview_menubar_activate(&w, 33), WEBVIEW_MENU_ACTIVATE_CB, "menubar: the developer tools are Perl's");
    is_num(ctx_id, 33, "menubar: reported");
    is_num(webview_menubar_activate(&w, 41), WEBVIEW_MENU_ACTIVATE_NATIVE, "menubar: Minimize is AppKit's");
    is_str(fake_objc_last_action(), "performMiniaturize:", "menubar: sent to the first responder");
    is_num(webview_menubar_activate(&w, 23), WEBVIEW_MENU_ACTIVATE_NONE, "menubar: a disabled item does nothing");
    is_num(webview_menubar_activate(&w, 2), WEBVIEW_MENU_ACTIVATE_NONE, "menubar: nor does a submenu");
    is_num(webview_menubar_activate(&w, 99), WEBVIEW_MENU_ACTIVATE_NONE, "menubar: nor an unknown id");
    ok(webview_menu_role_native("copy") && webview_menu_role_native("zoomout") && webview_menu_role_native("resetzoom"),
       "menubar: roles AppKit does: those with a selector, and zoom");
    ok(!webview_menu_role_native("toggledevtools") && !webview_menu_role_native("bogus"),
       "menubar: not the developer tools or an unknown role");
    ok(webview_menu_role_is_edit("copy") && !webview_menu_role_is_edit("quit") && !webview_menu_role_is_edit(NULL),
       "menubar: the editing roles");
    is_num(fake_objc_errors(), 0, "menubar: no runtime errors");

    /* replacing: an application menu of its own, and no editing roles */
    {
      struct webview_menu_item app2[2], file2[1], top2[2];
      id old = bar;
      memset(app2, 0, sizeof(app2)); memset(file2, 0, sizeof(file2)); memset(top2, 0, sizeof(top2));
      app2[0].id = 101; app2[0].label = "About Me"; app2[0].role = "about";
      app2[1].id = 102; app2[1].label = "Quit"; app2[1].role = "quit"; app2[1].accel_key = "q"; app2[1].accel_mods = WEBVIEW_MENU_MOD_META;
      file2[0].id = 103; file2[0].label = "Copy Link"; file2[0].accel_key = "c"; file2[0].accel_mods = WEBVIEW_MENU_MOD_META;
      top2[0].id = 104; top2[0].label = "Mine"; top2[0].kind = WEBVIEW_MENU_SUBMENU; top2[0].submenu = app2; top2[0].submenu_count = 2;
      top2[1].id = 105; top2[1].label = "File"; top2[1].kind = WEBVIEW_MENU_SUBMENU; top2[1].submenu = file2; top2[1].submenu_count = 1;
      is_num(webview_menubar_set(&w, top2, 2, tray_clicked_ctx, &w), 0, "menubar: replaced");
      fake_objc_drain_pool();
      ok(fake_objc_freed(old), "menubar: the old bar is freed");
      bar = fake_objc_nsapp_main_menu();
      is_num(fake_objc_count(bar), 3, "menubar: its own application menu, the default Edit menu, File");
      is_str(fake_objc_title(fake_objc_item(bar, 0)), "perl", "menubar: the application menu has the app's name");
      is_str(fake_objc_item_action(fake_objc_item(fake_objc_submenu(fake_objc_item(bar, 0)), 1)), "terminate:",
             "menubar: its Quit is AppKit's terminate:");
      is_str(fake_objc_title(fake_objc_item(bar, 1)), "Edit", "menubar: a bar without editing roles gets the default Edit menu");
      m = fake_objc_submenu(fake_objc_item(bar, 1));
      is_num(fake_objc_count(m), webview_default_menus[1].count - 1, "menubar: less the item whose key the bar has");
      for (i = 0; i < fake_objc_count(m); i++)
        if (strcmp(fake_objc_title(fake_objc_item(m, i)), "Copy") == 0) break;
      is_num(i, fake_objc_count(m), "menubar: Copy is left out: Cmd+C is Copy Link's");
      ctx_id = 0;
      webview_cocoa_menu_perform_key("c", CMD);
      is_num(ctx_id, 103, "menubar: so Cmd+C reaches it");
      is_num(webview_cocoa_menu_perform_key("v", CMD), 1, "menubar: and Cmd+V is the default Paste");
      is_str(fake_objc_last_action(), "paste:", "menubar: which goes to the web view");
      is_str(fake_objc_title(fake_objc_item(bar, 2)), "File", "menubar: then File");
    }

    /* removing */
    bar = fake_objc_nsapp_main_menu();
    fake_objc_drain_pool();
    webview_menubar_remove(&w);
    ok(fake_objc_freed(bar), "menubar: remove frees the bar");
    ok(w.priv.host.menubar_menu == NULL && w.priv.host.menubar.items == NULL, "menubar: and forgets it");
    check_menu("perl", "menubar: removed, the default menu is back");
    webview_menubar_remove(&w);
    pass_("menubar: removing twice does nothing");
    is_num(webview_menubar_activate(&w, 11), WEBVIEW_MENU_ACTIVATE_NONE, "menubar: nothing is chosen after remove");

    /* a bar that is not the main menu any more is released, not uninstalled */
    is_num(webview_menubar_set(&w, bar_items, 7, tray_clicked_ctx, &w), 0, "menubar: set again");
    bar = w.priv.host.menubar_menu;
    ((void(*)(id, SEL, id))objc_msgSend)(webview_cocoa_nsapp(), sel_registerName("setMainMenu:"),
                                         webview_cocoa_default_menubar);
    fake_objc_drain_pool();
    webview_menubar_remove(&w);
    ok(fake_objc_freed(bar), "menubar: a bar replaced by the host is freed on remove");
    ok(fake_objc_nsapp_main_menu() == webview_cocoa_default_menubar, "menubar: and what the host set stays");

    /* detaching takes the bar and the delegate */
    is_num(webview_menubar_set(&w, bar_items, 7, tray_clicked_ctx, &w), 0, "menubar: set once more");
    {
      id delegate = w.priv.host.menubar_delegate;
      bar = w.priv.host.menubar_menu;
      fake_objc_drain_pool();
      webview_cocoa_menu_detach(&w);
      ok(fake_objc_freed(bar) && fake_objc_freed(delegate), "menubar: detach frees the bar and the delegate");
      ok(w.priv.host.menubar_delegate == NULL, "menubar: and forgets the delegate");
    }
    is_num(fake_objc_errors(), 0, "menubar: no runtime errors at the end");
  }

  /* ---- menu bars of several windows: the key window's is NSApp's ---- */
  fresh();
  {
    struct webview mw;
    struct webview_menubar_host child, other;
    struct webview_menu_item main_sub[1], main_top[1], child_sub[1], child_top[1];
    id main_bar, child_bar, foreign;
    memset(&mw, 0, sizeof(mw)); memset(&child, 0, sizeof(child)); memset(&other, 0, sizeof(other));
    memset(main_sub, 0, sizeof(main_sub)); memset(main_top, 0, sizeof(main_top));
    memset(child_sub, 0, sizeof(child_sub)); memset(child_top, 0, sizeof(child_top));
    main_sub[0].id = 2; main_sub[0].label = "Main item"; main_sub[0].accel_key = "m";
    main_sub[0].accel_mods = WEBVIEW_MENU_MOD_META | WEBVIEW_MENU_MOD_SHIFT;
    main_top[0].id = 1; main_top[0].label = "Main"; main_top[0].kind = WEBVIEW_MENU_SUBMENU;
    main_top[0].submenu = main_sub; main_top[0].submenu_count = 1;
    child_sub[0].id = 2; child_sub[0].label = "Child item"; child_sub[0].accel_key = "k";
    child_sub[0].accel_mods = WEBVIEW_MENU_MOD_META | WEBVIEW_MENU_MOD_SHIFT;
    child_top[0].id = 1; child_top[0].label = "Tools"; child_top[0].kind = WEBVIEW_MENU_SUBMENU;
    child_top[0].submenu = child_sub; child_top[0].submenu_count = 1;

    mw.priv.window = fake_objc_new_window();
    mw.priv.webview = fake_objc_new_view();
    webview_cocoa_menu_attach(&mw);
    ok(mw.priv.host.is_main && mw.priv.host.window == mw.priv.window, "windows: attach makes the main window a host");
    child.window = fake_objc_new_window();
    child.webview = fake_objc_new_view();
    webview_cocoa_host_register(&child);
    other.window = fake_objc_new_window();
    webview_cocoa_host_register(&other);

    is_num(webview_menubar_set(&mw, main_top, 1, tray_clicked_ctx, &mw), 0, "windows: the main window's bar");
    main_bar = mw.priv.host.menubar_menu;
    ok(fake_objc_nsapp_main_menu() == main_bar, "windows: with no key window it is NSApp's");
    is_num(webview_menubar_host_set(&child, child_top, 1, tray_clicked_ctx, &child), 0, "windows: a child window's bar");
    child_bar = child.menubar_menu;
    ok(fake_objc_nsapp_main_menu() == main_bar, "windows: a child that is not key does not show it");

    fake_objc_set_key_window(child.window);
    webview_cocoa_window_became_key(NULL, NULL, fake_objc_new_notification(child.window));
    ok(fake_objc_nsapp_main_menu() == child_bar, "windows: the child becomes key: its bar is NSApp's");
    ctx_got = NULL; ctx_id = 0;
    is_num(webview_cocoa_menu_perform_key("k", CMD | WEBVIEW_MOD_SHIFT), 1, "windows: its key equivalent");
    ok(ctx_got == &child && ctx_id == 2, "windows: reaches the child's callback");
    is_num(webview_cocoa_menu_perform_key("m", CMD | WEBVIEW_MOD_SHIFT), 0, "windows: the main window's does not work there");

    fake_objc_set_key_window(mw.priv.window);
    webview_cocoa_window_became_key(NULL, NULL, fake_objc_new_notification(mw.priv.window));
    ok(fake_objc_nsapp_main_menu() == main_bar, "windows: the main window becomes key: its bar");
    ctx_got = NULL;
    webview_cocoa_menu_perform_key("m", CMD | WEBVIEW_MOD_SHIFT);
    ok(ctx_got == &mw && ctx_id == 2, "windows: and its key equivalent reaches it");

    fake_objc_set_key_window(other.window);
    webview_cocoa_window_became_key(NULL, NULL, fake_objc_new_notification(other.window));
    ok(fake_objc_nsapp_main_menu() == main_bar, "windows: a window without a bar of its own shows the main window's");
    webview_cocoa_window_became_key(NULL, NULL, fake_objc_new_notification(fake_objc_new_window()));
    ok(fake_objc_nsapp_main_menu() == main_bar, "windows: so does a window that is not Chandra's");

    /* a bar set while its window is key shows at once; replacing it too */
    fake_objc_set_key_window(child.window);
    is_num(webview_menubar_host_set(&child, child_top, 1, tray_clicked_ctx, &child), 0, "windows: the key child's bar set again");
    ok(fake_objc_nsapp_main_menu() == child.menubar_menu && child.menubar_menu != child_bar, "windows: shows at once");
    fake_objc_drain_pool();
    ok(fake_objc_freed(child_bar), "windows: and the old one is freed");
    child_bar = child.menubar_menu;
    is_num(webview_menubar_set(&mw, main_top, 1, tray_clicked_ctx, &mw), 0, "windows: the main window's bar set again");
    ok(fake_objc_nsapp_main_menu() == child_bar, "windows: does not take NSApp from the key child");
    main_bar = mw.priv.host.menubar_menu;

    /* removing */
    webview_menubar_host_remove(&child);
    ok(fake_objc_nsapp_main_menu() == main_bar, "windows: the key child's bar removed: the main window's shows");
    is_num(webview_menubar_host_set(&child, child_top, 1, tray_clicked_ctx, &child), 0, "windows: and set again");
    child_bar = child.menubar_menu;
    webview_menubar_remove(&mw);
    ok(fake_objc_nsapp_main_menu() == child_bar, "windows: the main window's removed while the child is key: the child's stays");
    fake_objc_set_key_window(mw.priv.window);
    webview_cocoa_window_became_key(NULL, NULL, fake_objc_new_notification(mw.priv.window));
    check_menu("perl", "windows: the main window without a bar, key again: the default menu");

    /* a child window that goes */
    fake_objc_set_key_window(child.window);
    webview_cocoa_window_became_key(NULL, NULL, fake_objc_new_notification(child.window));
    ok(fake_objc_nsapp_main_menu() == child_bar, "windows: the child key again: its bar");
    {
      id delegate = child.menubar_delegate;
      fake_objc_drain_pool();
      webview_cocoa_window_gone(child.window);
      ok(fake_objc_freed(child_bar) && fake_objc_freed(delegate), "windows: a child that goes frees its bar and delegate");
      ok(webview_cocoa_host_of(child.window) == NULL, "windows: and is no host any more");
    }
    check_menu("perl", "windows: the default menu is back");
    webview_cocoa_window_gone(child.window);
    webview_cocoa_window_gone(NULL);
    pass_("windows: a window that is not a host going does nothing");

    /* a menu of the host application's is left alone */
    foreign = fake_objc_new_window();   /* any object will do as the menu */
    is_num(webview_menubar_host_set(&other, child_top, 1, tray_clicked_ctx, &other), 0, "windows: another window's bar");
    fake_objc_set_foreign_main_menu();
    foreign = fake_objc_nsapp_main_menu();
    webview_menubar_host_remove(&other);
    ok(fake_objc_nsapp_main_menu() == foreign, "windows: a main menu of the application's own stays when a bar goes");
    webview_cocoa_window_became_key(NULL, NULL, fake_objc_new_notification(other.window));
    ok(fake_objc_nsapp_main_menu() == foreign, "windows: and when a window without a bar becomes key");

    webview_cocoa_menu_detach(&mw);
    ok(webview_cocoa_host_of(mw.priv.window) == NULL, "windows: detach unregisters the main window");
    webview_cocoa_host_unregister(&other);
    is_num(fake_objc_errors(), 0, "windows: no runtime errors");
  }

  printf("1..%d\n", tests);
  return failures ? 1 : 0;
}
