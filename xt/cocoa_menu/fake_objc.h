/*
 * fake_objc.h - a stand-in for the Objective-C runtime, enough of it to compile
 * include/webview-cocoa-menu.c on a machine without AppKit and to watch what
 * it does.
 *
 * The declarations match what <objc/objc-runtime.h> gives with
 * OBJC_OLD_DISPATCH_PROTOTYPES=1 (Makefile.PL sets it on macOS): objc_msgSend
 * and IMP are variadic. The stand-in objc_msgSend is a C variadic function, and
 * the code under test calls it through non-variadic casts, as it does the real
 * one. That is fine for integer and pointer arguments on x86-64 and aarch64
 * Linux, which is all this harness reads; it skips the floating-point ones.
 */

#ifndef FAKE_OBJC_H
#define FAKE_OBJC_H

#include <stddef.h>
#include <stdint.h>

typedef struct fake_obj *id;
typedef struct fake_obj *Class;
typedef struct fake_obj Protocol;
typedef const struct fake_sel *SEL;
typedef id (*IMP)(id, SEL, ...);
typedef signed char BOOL;

typedef struct { double x, y; } CGPoint;
typedef struct { double width, height; } CGSize;

#define YES ((BOOL)1)
#define NO  ((BOOL)0)
#define OBJC_ASSOCIATION_ASSIGN 0

void        objc_setAssociatedObject(id object, const void *key, id value, int policy);
id          objc_getAssociatedObject(id object, const void *key);

/* A pointer, not a function: the code under test casts it and calls through
 * the cast, as it does Apple's objc_msgSend, an assembly trampoline whose
 * real signature the compiler never sees */
extern id (*const objc_msgSend)(id self, SEL op, ...);
id          objc_getClass(const char *name);
SEL         sel_registerName(const char *name);
const char *sel_getName(SEL sel);
Class       objc_allocateClassPair(Class super, const char *name, size_t extra);
void        objc_registerClassPair(Class cls);
BOOL        class_addMethod(Class cls, SEL name, IMP imp, const char *types);
BOOL        class_addProtocol(Class cls, Protocol *proto);
Protocol   *objc_getProtocol(const char *name);

/* ---- what the harness can look at and change ---- */

/* Forget every object and class made so far (the classes a test registered too) */
void  fake_objc_reset(void);
/* Releases what was autoreleased, as the end of an event loop turn does */
void  fake_objc_drain_pool(void);
/* CFBundleName of the main bundle, NULL for none */
void  fake_objc_set_bundle_name(const char *name);
/* Gives NSApp a main menu that is not the default one */
void  fake_objc_set_foreign_main_menu(void);
/* Gives NSApp a delegate of the host's own */
void  fake_objc_set_foreign_delegate(void);
/* The last action a key equivalent sent, "" for none */
const char *fake_objc_last_action(void);
/* How many times terminate: let the process go */
int   fake_objc_terminated(void);
/* Retain count and whether the object was freed */
int   fake_objc_retain_count(id obj);
int   fake_objc_errors(void);   /* use of a freed object, release below zero */
id    fake_objc_nsapp_main_menu(void);
id    fake_objc_nsapp_windows_menu(void);
id    fake_objc_nsapp_help_menu(void);
/* An item's key equivalent and modifier mask, and whether AppKit would let it
 * act (validateMenuItem: when its menu autoenables) */
const char   *fake_objc_item_key(id item);
unsigned long fake_objc_item_mods(id item);
int           fake_objc_item_validates(id menu, id item);
id    fake_objc_nsapp_delegate(void);
const char *fake_objc_class_name(id obj);
/* Sends a menu item's action to its target, as a click does (the stand-in
 * does not ask validateMenuItem: first; fake_objc_item_validates does) */
void  fake_objc_click(id item);
/* The status items the status bar shows */
int   fake_objc_status_items(void);
id    fake_objc_status_item(int i);
/* A menu item's target, tag, enabled and state, and a menu's autoenabling */
id    fake_objc_item_target(id item);
long  fake_objc_item_tag(id item);
int   fake_objc_item_enabled(id item);
long  fake_objc_item_state(id item);
int   fake_objc_menu_autoenables(id menu);
const char *fake_objc_item_action(id item);
const char *fake_objc_title(id obj);
id    fake_objc_submenu(id item);
int   fake_objc_count(id menu);
id    fake_objc_item(id menu, int i);
int   fake_objc_freed(id obj);
/* A status item's button: tooltip, title, image */
const char *fake_objc_button_tooltip(id status_item);
const char *fake_objc_button_title(id status_item);
id    fake_objc_button_image(id status_item);
id    fake_objc_status_menu(id status_item);
/* A window and a view for makeKeyAndOrderFront: and makeFirstResponder: */
id    fake_objc_new_window(void);
id    fake_objc_new_view(void);
int   fake_objc_window_is_key(id w);
/* NSApp's key window (makeKeyAndOrderFront: sets it too), and a notification
 * whose object is a window, for windowDidBecomeKey: */
void  fake_objc_set_key_window(id w);
id    fake_objc_new_notification(id object);
id    fake_objc_window_first_responder(id w);

#endif
