// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_A11Y_H
#define PEAR_A11Y_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct app;
struct a11y;

enum {
    A11Y_START = 16200,
    A11Y_END = 16249
};

enum a11y_node {
    A11Y_ROOT = 0,
    A11Y_WINDOW,
    A11Y_NOW_PLAYING,
    A11Y_PLAY_PAUSE,
    A11Y_PREV,
    A11Y_NEXT,
    A11Y_SHUFFLE,
    A11Y_REPEAT,
    A11Y_FAVORITE,
    A11Y_SEEK,
    A11Y_VOLUME,
    A11Y_SEARCH,
    A11Y_LYRIC,
    A11Y_FOCUSED_ITEM,
    A11Y_NODE_COUNT
};

// Standard AT-SPI2 role values (org.a11y.atspi.Role).
enum {
    ATSPI_ROLE_FRAME = 23,
    ATSPI_ROLE_LABEL = 29,
    ATSPI_ROLE_LIST_ITEM = 34,
    ATSPI_ROLE_PUSH_BUTTON = 43,
    ATSPI_ROLE_SLIDER = 51,
    ATSPI_ROLE_TEXT = 61,
    ATSPI_ROLE_TOGGLE_BUTTON = 62,
    ATSPI_ROLE_APPLICATION = 75
};

// Standard AT-SPI2 state bit indices (org.a11y.atspi.StateType).
enum {
    ATSPI_STATE_ACTIVE = 1,
    ATSPI_STATE_CHECKED = 4,
    ATSPI_STATE_EDITABLE = 6,
    ATSPI_STATE_ENABLED = 7,
    ATSPI_STATE_FOCUSABLE = 10,
    ATSPI_STATE_FOCUSED = 11,
    ATSPI_STATE_SELECTED = 23,
    ATSPI_STATE_SENSITIVE = 24,
    ATSPI_STATE_SHOWING = 25,
    ATSPI_STATE_VISIBLE = 29
};

struct a11y *a11y_open(struct app *a);
void a11y_event(struct a11y *ax, uint64_t tag, int res, bool more);
void a11y_update(struct a11y *ax);
void a11y_close(struct a11y *ax);
bool a11y_active(const struct a11y *ax);
const char *a11y_status(const struct a11y *ax);

// Inspection & unit-testable model helpers.
const char *a11y_node_path(enum a11y_node node);
int a11y_node_from_path(const char *path);
uint32_t a11y_node_role(enum a11y_node node);
const char *a11y_node_role_name(enum a11y_node node);
void a11y_node_name(const struct app *a, enum a11y_node node, char *out, size_t cap);
void a11y_node_text(const struct app *a, enum a11y_node node, char *out, size_t cap);
void a11y_node_states(const struct app *a, enum a11y_node node, uint32_t out[2]);
bool a11y_node_value(const struct app *a, enum a11y_node node, double *cur, double *lo, double *hi,
                     double *step);
bool a11y_node_set_value(struct app *a, enum a11y_node node, double val);
bool a11y_node_do_action(struct app *a, enum a11y_node node, int index);
int a11y_node_child_count(enum a11y_node node);
int a11y_node_child_at(enum a11y_node node, int index);
int a11y_node_parent(enum a11y_node node);

#ifdef PEAR_DBUS
#include <dbus/dbus.h>
// Handles an incoming AT-SPI2 D-Bus method call and returns the reply message (caller unrefs).
DBusMessage *a11y_handle_message(struct app *a, const char *bus_name, const char *desktop_bus,
                                 const char *desktop_path, DBusMessage *msg);
#endif
#endif
