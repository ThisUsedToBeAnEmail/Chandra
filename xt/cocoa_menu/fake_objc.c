/*
 * fake_objc.c - see fake_objc.h. Models the parts of AppKit the menus use:
 * NSApplication (main, windows and help menus, delegate, terminate:,
 * sendAction:to:from:), NSMenu (key equivalents, validateMenuItem:),
 * NSMenuItem, NSString, NSBundle, NSProcessInfo, NSEvent and classes made at
 * run time. Retain counts follow AppKit's rules for these objects (a menu
 * retains its items, an item its submenu, NSApp its main and windows menus but
 * not its delegate), and an autorelease pool can be drained, so a missing
 * retain or an extra release shows up as an error.
 */

#include "fake_objc.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct fake_sel { char *name; };

enum { K_CLASS = 1, K_STRING, K_MENU, K_ITEM, K_APP, K_BUNDLE, K_PROCINFO,
       K_EVENT, K_INSTANCE, K_PROTOCOL, K_WINDOW, K_STATUSBAR, K_STATUSITEM, K_BUTTON, K_IMAGE,
       K_NOTE };

#define MAX_METHODS 8
#define MAX_ITEMS 64

struct fake_method { SEL sel; IMP imp; };

struct fake_obj {
  int kind;
  int refcount;
  int freed;
  char *name;              /* class name, string value, menu or item title */
  struct fake_obj *isa;    /* K_INSTANCE: its class */
  /* K_CLASS */
  struct fake_method methods[MAX_METHODS];
  int nmethods;
  int registered;
  int builtin;
  /* K_MENU */
  struct fake_obj *items[MAX_ITEMS];
  int nitems;
  /* K_ITEM */
  SEL action;
  char *key;
  unsigned long mods;
  struct fake_obj *submenu;
  int separator;
  /* K_EVENT */
  unsigned long ev_mods;
  /* K_WINDOW */
  struct fake_obj *first_responder;
  int key_window;
  /* K_ITEM: target, tag, enabled, state; K_MENU: autoenables */
  struct fake_obj *target;
  long tag;
  int enabled;
  long state;
  int autoenables;
  /* K_STATUSITEM: its button and menu; K_BUTTON: tooltip, title, image */
  struct fake_obj *button;
  struct fake_obj *menu;
  char *tooltip;
  char *title;
  struct fake_obj *image;
  /* associated objects */
  const void *assoc_key[4];
  struct fake_obj *assoc_val[4];
  struct fake_obj *next_all;
};

static struct fake_sel sels[512];
static int nsels;

static struct fake_obj *all_objs;       /* every object, for reset */
static struct fake_obj *pool[4096];     /* autoreleased, not drained yet */
static int npool;
static struct fake_obj *classes[64];
static int nclasses;
static struct fake_obj *app, *bundle, *procinfo, *protocol_obj, *status_bar;
static struct fake_obj *status_items[16];
static int nstatus;
static struct fake_obj *app_main_menu, *app_windows_menu, *app_help_menu, *app_delegate;
static struct fake_obj *app_key_window;
static char *bundle_name;
static char last_action[128];
static int terminated;
static int errors;

static const unsigned long CMD = 1UL << 20;

/* ---------------------------------------------------------------- helpers */

static void fail(const char *fmt, const char *a, const char *b) {
  fprintf(stderr, "# fake_objc: ");
  fprintf(stderr, fmt, a, b);
  fprintf(stderr, "\n");
  errors++;
}

static struct fake_obj *new_obj(int kind, const char *name) {
  struct fake_obj *o = calloc(1, sizeof(*o));
  o->kind = kind;
  o->refcount = 1;
  o->name = name ? strdup(name) : NULL;
  o->next_all = all_objs;
  all_objs = o;
  return o;
}

static struct fake_obj *autoreleased(struct fake_obj *o) {
  if (npool < (int)(sizeof(pool) / sizeof(pool[0]))) pool[npool++] = o;
  return o;
}

static void obj_release(struct fake_obj *o);

static void obj_free(struct fake_obj *o) {
  int i;
  o->freed = 1;
  if (o->kind == K_MENU)
    for (i = 0; i < o->nitems; i++) obj_release(o->items[i]);
  if (o->kind == K_ITEM && o->submenu) obj_release(o->submenu);
  if (o->kind == K_STATUSITEM) { obj_release(o->menu); obj_release(o->button); }
  if (o->kind == K_BUTTON) obj_release(o->image);
}

static void obj_retain(struct fake_obj *o) {
  if (!o) return;
  if (o->freed) { fail("retain of a freed %s %s", o->name ? o->name : "?", ""); return; }
  o->refcount++;
}

static void obj_release(struct fake_obj *o) {
  if (!o) return;
  if (o->freed) { fail("release of a freed %s %s", o->name ? o->name : "?", ""); return; }
  if (--o->refcount == 0) obj_free(o);
}

static struct fake_obj *string(const char *s) {
  return autoreleased(new_obj(K_STRING, s));
}

static struct fake_obj *builtin_class(const char *name) {
  static const char *known[] = { "NSApplication", "NSMenu", "NSMenuItem", "NSString",
                                 "NSBundle", "NSProcessInfo", "NSEvent", "NSObject",
                                 "NSStatusBar", "NSImage" };
  int i;
  for (i = 0; i < nclasses; i++)
    if (classes[i]->builtin && strcmp(classes[i]->name, name) == 0) return classes[i];
  for (i = 0; i < (int)(sizeof(known) / sizeof(known[0])); i++) {
    if (strcmp(known[i], name) == 0) {
      struct fake_obj *c = new_obj(K_CLASS, name);
      c->builtin = 1;
      c->registered = 1;
      classes[nclasses++] = c;
      return c;
    }
  }
  return NULL;
}

static IMP find_method(struct fake_obj *cls, SEL sel) {
  int i;
  for (i = 0; cls && i < cls->nmethods; i++)
    if (cls->methods[i].sel == sel) return cls->methods[i].imp;
  return NULL;
}

/* terminate: asks the delegate, as NSApplication does */
static void app_terminate(void) {
  if (app_delegate) {
    IMP imp = app_delegate->kind == K_INSTANCE
        ? find_method(app_delegate->isa, sel_registerName("applicationShouldTerminate:"))
        : NULL;
    if (imp) {
      unsigned long reply =
          ((unsigned long (*)(id, SEL, id))imp)(app_delegate,
              sel_registerName("applicationShouldTerminate:"), app);
      if (reply == 1) terminated++;
      return;
    }
  }
  terminated++;
}

/* Whether AppKit would let an item act: a menu that autoenables asks the
 * item's target (validateMenuItem:), one that does not goes by the item */
static int item_enabled(struct fake_obj *menu, struct fake_obj *it) {
  if (!menu->autoenables) return it->enabled;
  if (it->target && it->target->kind == K_INSTANCE) {
    IMP imp = find_method(it->target->isa, sel_registerName("validateMenuItem:"));
    if (imp) return ((BOOL (*)(id, SEL, id))imp)(it->target, sel_registerName("validateMenuItem:"), it) != 0;
  }
  return 1;
}

/* An item's action: to its target, or with none to the first responder,
 * which here only records it (and NSApp takes terminate:) */
static void send_action(struct fake_obj *it) {
  snprintf(last_action, sizeof(last_action), "%s", it->action ? sel_getName(it->action) : "");
  if (it->target && it->action && it->target->kind == K_INSTANCE) {
    IMP imp = find_method(it->target->isa, it->action);
    if (imp) ((void (*)(id, SEL, id))imp)(it->target, it->action, it);
    return;
  }
  if (it->action && strcmp(sel_getName(it->action), "terminate:") == 0) app_terminate();
}

static int perform_key(struct fake_obj *menu, const char *chars, unsigned long mods) {
  int i;
  for (i = 0; i < menu->nitems; i++) {
    struct fake_obj *it = menu->items[i];
    if (it->separator) continue;
    if (it->submenu && perform_key(it->submenu, chars, mods)) return 1;
    if (it->key && it->key[0] && strcmp(it->key, chars) == 0 && it->mods == mods) {
      if (!item_enabled(menu, it)) return 0;
      send_action(it);
      return 1;
    }
  }
  return 0;
}

/* ----------------------------------------------------------- the runtime */

SEL sel_registerName(const char *name) {
  int i;
  for (i = 0; i < nsels; i++)
    if (strcmp(sels[i].name, name) == 0) return &sels[i];
  sels[nsels].name = strdup(name);
  return &sels[nsels++];
}

const char *sel_getName(SEL sel) { return sel ? sel->name : "<null>"; }

id objc_getClass(const char *name) {
  int i;
  for (i = 0; i < nclasses; i++)
    if (!classes[i]->builtin && classes[i]->registered && strcmp(classes[i]->name, name) == 0)
      return classes[i];
  return builtin_class(name);
}

Class objc_allocateClassPair(Class super, const char *name, size_t extra) {
  int i;
  struct fake_obj *c;
  (void)super; (void)extra;
  for (i = 0; i < nclasses; i++)
    if (strcmp(classes[i]->name, name) == 0) return NULL; /* taken, as the runtime says */
  c = new_obj(K_CLASS, name);
  classes[nclasses++] = c;
  return c;
}

void objc_registerClassPair(Class cls) { cls->registered = 1; }

BOOL class_addMethod(Class cls, SEL name, IMP imp, const char *types) {
  (void)types;
  if (find_method(cls, name) || cls->nmethods >= MAX_METHODS) return 0;
  cls->methods[cls->nmethods].sel = name;
  cls->methods[cls->nmethods].imp = imp;
  cls->nmethods++;
  return 1;
}

BOOL class_addProtocol(Class cls, Protocol *proto) { (void)cls; return proto ? 1 : 0; }

Protocol *objc_getProtocol(const char *name) {
  if (strcmp(name, "NSApplicationDelegate") != 0) return NULL;
  if (!protocol_obj) protocol_obj = new_obj(K_PROTOCOL, name);
  return protocol_obj;
}

#define IS(s) (strcmp(sel, (s)) == 0)
#define RET(v) do { r = (id)(v); goto out; } while (0)

static id fake_msgSend(id self, SEL op, ...) {
  va_list ap;
  const char *sel = sel_getName(op);
  id r = NULL;
  va_start(ap, op);
  if (!self) goto out; /* a message to nil does nothing and returns 0 */
  if (self->freed) { fail("-%s sent to a freed %s", sel, self->name ? self->name : "object"); goto out; }

  /* every object */
  if (IS("retain"))      { obj_retain(self); RET(self); }
  if (IS("release"))     { obj_release(self); goto out; }
  if (IS("autorelease")) { RET(autoreleased(self)); }

  switch (self->kind) {
  case K_CLASS:
    if (strcmp(self->name, "NSApplication") == 0 && IS("sharedApplication")) {
      if (!app) app = new_obj(K_APP, "NSApp");
      RET(app);
    }
    if (strcmp(self->name, "NSString") == 0 && IS("stringWithUTF8String:"))
      RET(string(va_arg(ap, const char *)));
    if (strcmp(self->name, "NSBundle") == 0 && IS("mainBundle")) {
      if (!bundle) bundle = new_obj(K_BUNDLE, "mainBundle");
      RET(bundle);
    }
    if (strcmp(self->name, "NSProcessInfo") == 0 && IS("processInfo")) {
      if (!procinfo) procinfo = new_obj(K_PROCINFO, "processInfo");
      RET(procinfo);
    }
    if (strcmp(self->name, "NSMenu") == 0 && IS("alloc")) {
      struct fake_obj *m = new_obj(K_MENU, NULL);
      m->autoenables = 1;   /* NSMenu's default */
      RET(m);
    }
    if (strcmp(self->name, "NSMenuItem") == 0 && IS("alloc")) RET(new_obj(K_ITEM, NULL));
    if (strcmp(self->name, "NSMenuItem") == 0 && IS("separatorItem")) {
      struct fake_obj *it = new_obj(K_ITEM, "<separator>");
      it->separator = 1;
      RET(autoreleased(it));
    }
    if (strcmp(self->name, "NSEvent") == 0 &&
        IS("keyEventWithType:location:modifierFlags:timestamp:windowNumber:context:"
           "characters:charactersIgnoringModifiers:isARepeat:keyCode:")) {
      struct fake_obj *ev, *chars;
      unsigned long mods;
      (void)va_arg(ap, unsigned long);      /* type */
      (void)va_arg(ap, CGPoint);            /* location, not read */
      mods = va_arg(ap, unsigned long);
      (void)va_arg(ap, double);             /* timestamp, not read */
      (void)va_arg(ap, long);               /* window number */
      (void)va_arg(ap, id);                 /* context */
      chars = va_arg(ap, id);
      ev = new_obj(K_EVENT, chars ? chars->name : "");
      ev->ev_mods = mods;
      RET(autoreleased(ev));
    }
    if (strcmp(self->name, "NSStatusBar") == 0 && IS("systemStatusBar")) {
      if (!status_bar) status_bar = new_obj(K_STATUSBAR, "systemStatusBar");
      RET(status_bar);
    }
    if (strcmp(self->name, "NSImage") == 0 && IS("alloc")) RET(new_obj(K_IMAGE, "NSImage"));
    if (!self->builtin && IS("alloc")) {
      struct fake_obj *o = new_obj(K_INSTANCE, self->name);
      o->isa = self;
      RET(o);
    }
    if (!self->builtin && IS("new")) {
      struct fake_obj *o = new_obj(K_INSTANCE, self->name);
      o->isa = self;
      RET(o);
    }
    break;

  case K_STRING:
    if (IS("UTF8String")) RET(self->name);
    break;

  case K_BUNDLE:
    if (IS("objectForInfoDictionaryKey:")) {
      id key = va_arg(ap, id);
      if (bundle_name && key && strcmp(key->name, "CFBundleName") == 0) RET(string(bundle_name));
      RET(NULL);
    }
    break;

  case K_PROCINFO:
    if (IS("processName")) RET(string("perl"));
    break;

  case K_MENU:
    if (IS("initWithTitle:")) {
      id t = va_arg(ap, id);
      free(self->name);
      self->name = strdup(t ? t->name : "");
      RET(self);
    }
    if (IS("addItem:")) {
      id it = va_arg(ap, id);
      obj_retain(it);
      self->items[self->nitems++] = it;
      goto out;
    }
    if (IS("numberOfItems")) RET((intptr_t)self->nitems);
    if (IS("itemAtIndex:")) {
      long i = va_arg(ap, long);
      RET(i >= 0 && i < self->nitems ? self->items[i] : NULL);
    }
    if (IS("title")) RET(string(self->name));
    if (IS("setAutoenablesItems:")) { self->autoenables = va_arg(ap, int); goto out; }
    if (IS("performKeyEquivalent:")) {
      id ev = va_arg(ap, id);
      RET((intptr_t)perform_key(self, ev->name, ev->ev_mods));
    }
    break;

  case K_ITEM:
    if (IS("initWithTitle:action:keyEquivalent:")) {
      id t = va_arg(ap, id);
      SEL a = va_arg(ap, SEL);
      id k = va_arg(ap, id);
      free(self->name);
      self->name = strdup(t ? t->name : "");
      self->action = a;
      self->key = strdup(k ? k->name : "");
      self->mods = CMD; /* NSMenuItem's default modifier mask */
      self->enabled = 1;
      RET(self);
    }
    if (IS("setKeyEquivalentModifierMask:")) { self->mods = va_arg(ap, unsigned long); goto out; }
    if (IS("setSubmenu:")) {
      id m = va_arg(ap, id);
      obj_retain(m);
      if (self->submenu) obj_release(self->submenu);
      self->submenu = m;
      goto out;
    }
    if (IS("submenu")) RET(self->submenu);
    if (IS("title")) RET(string(self->separator ? "" : self->name));
    if (IS("action")) RET(self->action);
    if (IS("keyEquivalent")) RET(string(self->key ? self->key : ""));
    if (IS("keyEquivalentModifierMask")) RET((uintptr_t)self->mods);
    if (IS("isSeparatorItem")) RET((intptr_t)self->separator);
    if (IS("setTarget:")) { self->target = va_arg(ap, id); goto out; }   /* weak, as AppKit's */
    if (IS("setTag:")) { self->tag = va_arg(ap, long); goto out; }
    if (IS("tag")) RET(self->tag);
    if (IS("setEnabled:")) { self->enabled = va_arg(ap, int); goto out; }
    if (IS("setState:")) { self->state = va_arg(ap, long); goto out; }
    break;

  case K_APP:
    if (IS("mainMenu")) RET(app_main_menu);
    if (IS("setMainMenu:")) {
      id m = va_arg(ap, id);
      obj_retain(m);
      if (app_main_menu) obj_release(app_main_menu);
      app_main_menu = m;
      goto out;
    }
    if (IS("setWindowsMenu:")) {
      id m = va_arg(ap, id);
      obj_retain(m);
      if (app_windows_menu) obj_release(app_windows_menu);
      app_windows_menu = m;
      goto out;
    }
    if (IS("setHelpMenu:")) {
      id m = va_arg(ap, id);
      obj_retain(m);
      if (app_help_menu) obj_release(app_help_menu);
      app_help_menu = m;
      goto out;
    }
    if (IS("sendAction:to:from:")) {
      SEL a = va_arg(ap, SEL);
      snprintf(last_action, sizeof(last_action), "%s", sel_getName(a));
      if (strcmp(sel_getName(a), "terminate:") == 0) app_terminate();
      RET(1);
    }
    if (IS("delegate")) RET(app_delegate);
    if (IS("setDelegate:")) { app_delegate = va_arg(ap, id); goto out; } /* weak */
    if (IS("keyWindow")) RET(app_key_window);
    if (IS("activateIgnoringOtherApps:")) goto out;
    if (IS("terminate:")) { app_terminate(); goto out; }
    break;

  case K_STATUSBAR:
    if (IS("statusItemWithLength:")) {
      struct fake_obj *si = new_obj(K_STATUSITEM, "NSStatusItem");  /* held by the bar */
      si->button = new_obj(K_BUTTON, "NSStatusBarButton");
      status_items[nstatus++] = si;
      RET(si);
    }
    if (IS("removeStatusItem:")) {
      id si = va_arg(ap, id);
      int i, k = 0;
      for (i = 0; i < nstatus; i++) if (status_items[i] != si) status_items[k++] = status_items[i];
      if (k < nstatus) obj_release(si);
      nstatus = k;
      goto out;
    }
    break;

  case K_STATUSITEM:
    if (IS("button")) RET(self->button);
    if (IS("setMenu:")) {
      id m = va_arg(ap, id);
      obj_retain(m);
      if (self->menu) obj_release(self->menu);
      self->menu = m;
      goto out;
    }
    break;

  case K_BUTTON:
    if (IS("setToolTip:")) { id t = va_arg(ap, id); free(self->tooltip); self->tooltip = strdup(t->name); goto out; }
    if (IS("setTitle:")) { id t = va_arg(ap, id); free(self->title); self->title = strdup(t->name); goto out; }
    if (IS("setImage:")) {
      id im = va_arg(ap, id);
      obj_retain(im);
      if (self->image) obj_release(self->image);
      self->image = im;
      goto out;
    }
    break;

  case K_IMAGE:
    if (IS("initWithContentsOfFile:")) {
      id path = va_arg(ap, id);
      if (strstr(path->name, "missing")) { obj_release(self); RET(NULL); }
      RET(self);
    }
    if (IS("setTemplate:") || IS("setSize:")) goto out;
    break;

  case K_WINDOW:
    if (IS("makeKeyAndOrderFront:")) {
      if (app_key_window) app_key_window->key_window = 0;
      self->key_window = 1;
      app_key_window = self;
      goto out;
    }
    if (IS("makeFirstResponder:")) { self->first_responder = va_arg(ap, id); RET(1); }
    if (IS("windowNumber")) RET(1);
    break;

  case K_NOTE:
    if (IS("object")) RET(self->target);
    break;

  case K_INSTANCE: {
    IMP imp = find_method(self->isa, op);
    if (!imp && IS("init")) RET(self);
    if (imp) {
      id arg = va_arg(ap, id);
      RET(((uintptr_t (*)(id, SEL, id))imp)(self, op, arg));
    }
    break;
  }
  }
  fail("unhandled -[%s %s]", self->name ? self->name : "?", sel);
out:
  va_end(ap);
  return r;
}

id (*const objc_msgSend)(id self, SEL op, ...) = fake_msgSend;

/* ------------------------------------------------------------ for harness */

void fake_objc_reset(void) {
  /* objects are only marked, never freed, so a stale pointer is caught */
  struct fake_obj *o;
  for (o = all_objs; o; o = o->next_all) o->freed = 1;
  nclasses = 0;
  npool = 0;
  app = bundle = procinfo = protocol_obj = NULL;
  app_main_menu = app_windows_menu = app_help_menu = app_delegate = NULL;
  app_key_window = NULL;
  status_bar = NULL;
  nstatus = 0;
  free(bundle_name);
  bundle_name = NULL;
  last_action[0] = '\0';
  terminated = 0;
  errors = 0;
}

void fake_objc_drain_pool(void) {
  int i;
  for (i = 0; i < npool; i++) obj_release(pool[i]);
  npool = 0;
}

void fake_objc_set_bundle_name(const char *name) {
  free(bundle_name);
  bundle_name = name ? strdup(name) : NULL;
}

void fake_objc_set_foreign_main_menu(void) {
  app_main_menu = new_obj(K_MENU, "foreign");
}

void fake_objc_set_foreign_delegate(void) {
  app_delegate = new_obj(K_PROTOCOL, "foreign delegate");
}

const char *fake_objc_last_action(void) { return last_action; }
int fake_objc_terminated(void) { return terminated; }
int fake_objc_retain_count(id obj) { return obj && !obj->freed ? obj->refcount : 0; }
int fake_objc_errors(void) { return errors; }
id fake_objc_nsapp_main_menu(void) { return app_main_menu; }
id fake_objc_nsapp_windows_menu(void) { return app_windows_menu; }
id fake_objc_nsapp_help_menu(void) { return app_help_menu; }
const char *fake_objc_item_key(id item) { return item->key; }
unsigned long fake_objc_item_mods(id item) { return item->mods; }
int fake_objc_item_validates(id menu, id item) { return item_enabled(menu, item); }
id fake_objc_nsapp_delegate(void) { return app_delegate; }
const char *fake_objc_class_name(id obj) {
  return obj && obj->kind == K_INSTANCE ? obj->isa->name : NULL;
}

id fake_objc_new_window(void) { return new_obj(K_WINDOW, "NSWindow"); }
void fake_objc_set_key_window(id w) {
  if (app_key_window) app_key_window->key_window = 0;
  app_key_window = w;
  if (w) w->key_window = 1;
}
id fake_objc_new_notification(id object) {
  struct fake_obj *n = new_obj(K_NOTE, "NSNotification");
  n->target = object;
  return autoreleased(n);
}
id fake_objc_new_view(void) { return new_obj(K_INSTANCE, "WKWebView"); }
int fake_objc_window_is_key(id w) { return w->key_window; }
id fake_objc_window_first_responder(id w) { return w->first_responder; }

void objc_setAssociatedObject(id object, const void *key, id value, int policy) {
  int i;
  (void)policy;   /* ASSIGN: no retain */
  for (i = 0; i < 4; i++) {
    if (object->assoc_key[i] == key || !object->assoc_key[i]) {
      object->assoc_key[i] = key;
      object->assoc_val[i] = value;
      return;
    }
  }
}

id objc_getAssociatedObject(id object, const void *key) {
  int i;
  if (object->freed) { fail("associated object of a freed %s%s", object->name ? object->name : "object", ""); return NULL; }
  for (i = 0; i < 4; i++) if (object->assoc_key[i] == key) return object->assoc_val[i];
  return NULL;
}

void fake_objc_click(id item) {
  IMP imp;
  if (!item->target || !item->action) return;
  if (item->target->freed) { fail("a click on an item whose target %s%s is freed", item->target->name, ""); return; }
  imp = find_method(item->target->isa, item->action);
  if (imp) ((void (*)(id, SEL, id))imp)(item->target, item->action, item);
}

int fake_objc_status_items(void) { return nstatus; }
id fake_objc_status_item(int i) { return status_items[i]; }
id fake_objc_item_target(id item) { return item->target; }
long fake_objc_item_tag(id item) { return item->tag; }
int fake_objc_item_enabled(id item) { return item->enabled; }
long fake_objc_item_state(id item) { return item->state; }
int fake_objc_menu_autoenables(id menu) { return menu->autoenables; }
const char *fake_objc_item_action(id item) { return item->action ? sel_getName(item->action) : NULL; }
const char *fake_objc_title(id obj) { return obj->name; }
id fake_objc_submenu(id item) { return item->submenu; }
int fake_objc_count(id menu) { return menu->nitems; }
id fake_objc_item(id menu, int i) { return menu->items[i]; }
int fake_objc_freed(id obj) { return obj->freed; }
const char *fake_objc_button_tooltip(id si) { return si->button->tooltip; }
const char *fake_objc_button_title(id si) { return si->button->title; }
id fake_objc_button_image(id si) { return si->button->image; }
id fake_objc_status_menu(id si) { return si->menu; }
