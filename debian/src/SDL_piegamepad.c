/*
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include "SDL_internal.h"

#if defined(SDL_PLATFORM_PIE) && defined(SDL_VIDEO_DRIVER_WAYLAND)

#include <dev/evdev/input-event-codes.h>

#include "../../src/joystick/SDL_sysjoystick.h"
#include "../../src/joystick/SDL_joystick_c.h"
#include "../../src/joystick/usb_ids.h"
#include "../../src/video/wayland/SDL_waylandvideo.h"
#include "../../src/video/wayland/SDL_waylandevents_c.h"
#include "pie-gamepad-v1-client-protocol.h"
#include "SDL_piegamepad.h"

#define PIE_GAMEPAD_VENDOR 0x5049
#define PIE_GAMEPAD_HATS   4

typedef struct PIE_GamepadAxis
{
    Uint32 code;
    int minimum;
    int maximum;
    int flat;
    int fuzz;
    int resolution;
    int rest;
    int value;
    bool reported;
    int slot;
} PIE_GamepadAxis;

typedef struct PIE_GamepadSeat
{
    struct PIE_GamepadSeat *next;
    SDL_WaylandSeat *seat;
    struct pie_gamepad_seat_v1 *object;
} PIE_GamepadSeat;

typedef struct PIE_Gamepad
{
    struct PIE_Gamepad *next;
    PIE_GamepadSeat *seat;
    struct pie_gamepad_v1 *object;
    struct wl_surface *focus;
    char *name;
    char *display_name;
    Uint16 bustype;
    Uint16 vendor;
    Uint16 product;
    Uint16 version;
    Uint32 *codes;
    int ncodes;
    Uint8 *down;
    int nbuttons;
    PIE_GamepadAxis *axes;
    int naxes;
    int nsdl_axes;
    int hat_axis[PIE_GAMEPAD_HATS][2];
    int hat_slot[PIE_GAMEPAD_HATS];
    int nhats;
    bool described;
    bool added;
    SDL_JoystickID instance_id;
    SDL_GUID guid;
    SDL_Joystick *joystick;
} PIE_Gamepad;

struct joystick_hwdata
{
    PIE_Gamepad *gamepad;
    bool send_state;
};

static const struct pie_gamepad_seat_v1_listener seat_listener;
static struct pie_gamepad_manager_v1 *pie_manager;
static SDL_VideoData *pie_display;
static PIE_GamepadSeat *pie_seats;
static PIE_Gamepad *pie_gamepads;
static bool pie_driver_ready;

static void SubscribeSeat(PIE_GamepadSeat *entry)
{
    if (!entry->object && pie_manager && pie_driver_ready) {
        entry->object = pie_gamepad_manager_v1_get_seat(pie_manager, entry->seat->wl_seat);
        pie_gamepad_seat_v1_add_listener(entry->object, &seat_listener, entry);
    }
}

static bool IsHat(Uint32 code)
{
    return code >= ABS_HAT0X && code <= ABS_HAT3Y;
}

static bool IsStickOrHat(Uint32 code)
{
    return code == ABS_X || code == ABS_Y || code == ABS_RX || code == ABS_RY ||
           (code >= ABS_HAT0X && code <= ABS_HAT3Y);
}

static int ButtonOrder(Uint32 code)
{
    if (code >= BTN_JOYSTICK && code <= KEY_MAX) {
        return (int)(code - BTN_JOYSTICK);
    }
    if (code >= BTN_MISC && code < BTN_JOYSTICK) {
        return (int)(KEY_MAX - BTN_JOYSTICK + 1 + code - BTN_MISC);
    }
    return -1;
}

static int CompareButtons(const void *a, const void *b)
{
    return ButtonOrder(*(const Uint32 *)a) - ButtonOrder(*(const Uint32 *)b);
}

static int CompareAxes(const void *a, const void *b)
{
    const PIE_GamepadAxis *x = (const PIE_GamepadAxis *)a;
    const PIE_GamepadAxis *y = (const PIE_GamepadAxis *)b;
    return (x->code > y->code) - (x->code < y->code);
}

static int FindButton(const PIE_Gamepad *gamepad, Uint32 code)
{
    for (int i = 0; i < gamepad->nbuttons; ++i) {
        if (gamepad->codes[i] == code) {
            return i;
        }
    }
    return -1;
}

static int ReservedModeButton(const PIE_Gamepad *gamepad, const SDL_GamepadBinding *bindings, int count)
{
    int mode = 0;
    bool shifted = false;

    while (mode < gamepad->nbuttons && ButtonOrder(gamepad->codes[mode]) < ButtonOrder(BTN_MODE)) {
        ++mode;
    }
    for (int i = 0; i < count; ++i) {
        const SDL_GamepadBinding *binding = &bindings[i];
        if (binding->input_type != SDL_GAMEPAD_BINDTYPE_BUTTON) {
            continue;
        }
        if (binding->input.button == mode) {
            bool guide = binding->output_type == SDL_GAMEPAD_BINDTYPE_BUTTON && binding->output.button == SDL_GAMEPAD_BUTTON_GUIDE;
            return guide ? mode : -1;
        }
        if (binding->input.button > mode && binding->output_type == SDL_GAMEPAD_BINDTYPE_BUTTON) {
            int index = binding->input.button - 1;
            if ((binding->output.button == SDL_GAMEPAD_BUTTON_LEFT_STICK && index == FindButton(gamepad, BTN_THUMBL)) ||
                (binding->output.button == SDL_GAMEPAD_BUTTON_RIGHT_STICK && index == FindButton(gamepad, BTN_THUMBR))) {
                shifted = true;
            }
        }
    }
    return shifted ? mode : -1;
}

int Wayland_PieGamepadApplyMapping(SDL_Joystick *joystick, SDL_GamepadBinding *bindings, int count, bool default_mapping)
{
    PIE_Gamepad *gamepad = joystick->hwdata->gamepad;
    int mode;
    int n = 0;

    if (!gamepad) {
        return count;
    }
    mode = default_mapping ? ReservedModeButton(gamepad, bindings, count) : -1;
    for (int i = 0; i < count; ++i) {
        SDL_GamepadBinding *binding = &bindings[i];
        if (mode >= 0 && binding->input_type == SDL_GAMEPAD_BINDTYPE_BUTTON) {
            if (binding->input.button == mode) {
                continue;
            }
            if (binding->input.button > mode) {
                --binding->input.button;
            }
        } else if (binding->input_type == SDL_GAMEPAD_BINDTYPE_AXIS &&
                   binding->input.axis.axis >= 0 && binding->input.axis.axis < joystick->naxes) {
            SDL_JoystickAxisInfo *info = &joystick->axes[binding->input.axis.axis];
            if (binding->output_type == SDL_GAMEPAD_BINDTYPE_AXIS && binding->output.axis.axis_min == SDL_JOYSTICK_AXIS_MIN) {
                info->zero = binding->input.axis.axis_min == SDL_JOYSTICK_AXIS_MAX ? -1 : 0;
            } else {
                info->zero = (Sint16)binding->input.axis.axis_min;
            }
        }
        bindings[n++] = *binding;
    }
    for (int i = 0; i < gamepad->naxes; ++i) {
        const PIE_GamepadAxis *axis = &gamepad->axes[i];
        if (axis->slot >= 0) {
            SDL_JoystickAxisInfo *info = &joystick->axes[axis->slot];
            info->initial_value = info->zero;
            if (!axis->reported) {
                info->value = info->zero;
            }
        }
    }
    return n;
}

static PIE_GamepadAxis *FindAxis(PIE_Gamepad *gamepad, Uint32 code)
{
    for (int i = 0; i < gamepad->naxes; ++i) {
        if (gamepad->axes[i].code == code) {
            return &gamepad->axes[i];
        }
    }
    return NULL;
}

static Sint16 ScaleAxis(const PIE_GamepadAxis *axis)
{
    if (axis->maximum <= axis->minimum) {
        return 0;
    }
    Sint64 value = SDL_clamp((Sint64)axis->value, (Sint64)axis->minimum, (Sint64)axis->maximum);
    Sint64 scaled = ((value - axis->minimum) * 65535) / ((Sint64)axis->maximum - axis->minimum) - 32768;
    return (Sint16)SDL_clamp(scaled, SDL_JOYSTICK_AXIS_MIN, SDL_JOYSTICK_AXIS_MAX);
}

static int HatDirection(const PIE_Gamepad *gamepad, int index)
{
    if (index < 0) {
        return 0;
    }
    const PIE_GamepadAxis *axis = &gamepad->axes[index];
    Sint64 dead = ((Sint64)axis->maximum - axis->minimum) / 4;
    if ((Sint64)axis->value < axis->rest - dead) {
        return -1;
    }
    if ((Sint64)axis->value > axis->rest + dead) {
        return 1;
    }
    return 0;
}

static Uint8 HatValue(const PIE_Gamepad *gamepad, int hat)
{
    static const Uint8 values[3][3] = {
        { SDL_HAT_LEFTUP, SDL_HAT_UP, SDL_HAT_RIGHTUP },
        { SDL_HAT_LEFT, SDL_HAT_CENTERED, SDL_HAT_RIGHT },
        { SDL_HAT_LEFTDOWN, SDL_HAT_DOWN, SDL_HAT_RIGHTDOWN }
    };
    int x = HatDirection(gamepad, gamepad->hat_axis[hat][0]);
    int y = HatDirection(gamepad, gamepad->hat_axis[hat][1]);
    return values[y + 1][x + 1];
}

static SDL_Joystick *ReadyJoystick(const PIE_Gamepad *gamepad)
{
    SDL_Joystick *joystick = gamepad->joystick;
    if (!joystick || !joystick->hwdata || joystick->hwdata->send_state) {
        return NULL;
    }
    return joystick;
}

static void SendAxis(PIE_Gamepad *gamepad, PIE_GamepadAxis *axis, Uint64 timestamp)
{
    SDL_Joystick *joystick = ReadyJoystick(gamepad);
    if (!joystick) {
        return;
    }
    if (axis->slot >= 0) {
        SDL_SendJoystickAxis(timestamp, joystick, (Uint8)axis->slot, ScaleAxis(axis));
    } else if (IsHat(axis->code) && gamepad->hat_slot[(axis->code - ABS_HAT0X) / 2] >= 0) {
        int hat = (int)(axis->code - ABS_HAT0X) / 2;
        SDL_SendJoystickHat(timestamp, joystick, (Uint8)gamepad->hat_slot[hat], HatValue(gamepad, hat));
    }
}

static void ResetGamepad(PIE_Gamepad *gamepad)
{
    SDL_Joystick *joystick = ReadyJoystick(gamepad);

    gamepad->focus = NULL;
    if (gamepad->down) {
        SDL_memset(gamepad->down, 0, gamepad->nbuttons);
    }
    for (int i = 0; i < gamepad->naxes; ++i) {
        gamepad->axes[i].value = gamepad->axes[i].rest;
        gamepad->axes[i].reported = false;
    }
    if (joystick) {
        SDL_PrivateJoystickForceRecentering(joystick);
    }
}

static bool IsDigitalHat(const PIE_GamepadAxis *x, const PIE_GamepadAxis *y)
{
    if (!x && !y) {
        return false;
    }
    if ((!x || (x->minimum == -1 && x->maximum == 1)) && (!y || (y->minimum == -1 && y->maximum == 1))) {
        return true;
    }
    return (!x || (!x->flat && !x->fuzz && !x->resolution)) && (!y || (!y->flat && !y->fuzz && !y->resolution));
}

static void DescribeGamepad(PIE_Gamepad *gamepad)
{
    int n = 0;

    for (int i = 0; i < gamepad->ncodes; ++i) {
        if (gamepad->codes[i] != BTN_MODE && ButtonOrder(gamepad->codes[i]) >= 0 && n < SDL_MAX_UINT8) {
            gamepad->codes[n++] = gamepad->codes[i];
        }
    }
    gamepad->nbuttons = n;
    if (n > 0) {
        SDL_qsort(gamepad->codes, n, sizeof(*gamepad->codes), CompareButtons);
    }
    gamepad->down = (Uint8 *)SDL_calloc(n ? n : 1, 1);

    if (gamepad->naxes > 0) {
        SDL_qsort(gamepad->axes, gamepad->naxes, sizeof(*gamepad->axes), CompareAxes);
    }
    for (int h = 0; h < PIE_GAMEPAD_HATS; ++h) {
        gamepad->hat_axis[h][0] = -1;
        gamepad->hat_axis[h][1] = -1;
        gamepad->hat_slot[h] = -1;
    }
    for (int i = 0; i < gamepad->naxes; ++i) {
        PIE_GamepadAxis *axis = &gamepad->axes[i];
        axis->rest = IsStickOrHat(axis->code) ? (int)(((Sint64)axis->minimum + axis->maximum) / 2) : axis->minimum;
        axis->value = axis->rest;
        axis->slot = -1;
        if (IsHat(axis->code)) {
            gamepad->hat_axis[(axis->code - ABS_HAT0X) / 2][(axis->code - ABS_HAT0X) % 2] = i;
        }
    }
    gamepad->nhats = 0;
    for (int h = 0; h < PIE_GAMEPAD_HATS; ++h) {
        const PIE_GamepadAxis *x = gamepad->hat_axis[h][0] >= 0 ? &gamepad->axes[gamepad->hat_axis[h][0]] : NULL;
        const PIE_GamepadAxis *y = gamepad->hat_axis[h][1] >= 0 ? &gamepad->axes[gamepad->hat_axis[h][1]] : NULL;
        if (IsDigitalHat(x, y)) {
            gamepad->hat_slot[h] = gamepad->nhats++;
        } else {
            gamepad->hat_axis[h][0] = -1;
            gamepad->hat_axis[h][1] = -1;
        }
    }
    gamepad->nsdl_axes = 0;
    for (int i = 0; i < gamepad->naxes; ++i) {
        PIE_GamepadAxis *axis = &gamepad->axes[i];
        bool hat = IsHat(axis->code) && gamepad->hat_slot[(axis->code - ABS_HAT0X) / 2] >= 0;
        if (!hat && gamepad->nsdl_axes < SDL_MAX_UINT8) {
            axis->slot = gamepad->nsdl_axes++;
        }
    }
    gamepad->guid = SDL_CreateJoystickGUID(gamepad->bustype, gamepad->vendor, gamepad->product, gamepad->version, NULL, gamepad->name, 0, 0);
    gamepad->described = true;
}

static void AddGamepad(PIE_Gamepad *gamepad)
{
    if (!pie_driver_ready || !gamepad->described || gamepad->added || !gamepad->down) {
        return;
    }
    gamepad->instance_id = SDL_GetNextObjectID();
    gamepad->added = true;
    SDL_PrivateJoystickAdded(gamepad->instance_id);
}

static void RemoveGamepad(PIE_Gamepad *gamepad, bool notify)
{
    PIE_Gamepad **link;
    SDL_JoystickID instance_id;

    SDL_LockJoysticks();
    for (link = &pie_gamepads; *link; link = &(*link)->next) {
        if (*link == gamepad) {
            *link = gamepad->next;
            break;
        }
    }
    instance_id = gamepad->added ? gamepad->instance_id : 0;
    if (gamepad->joystick && gamepad->joystick->hwdata) {
        gamepad->joystick->hwdata->gamepad = NULL;
    }
    gamepad->joystick = NULL;

    pie_gamepad_v1_destroy(gamepad->object);
    SDL_free(gamepad->name);
    SDL_free(gamepad->display_name);
    SDL_free(gamepad->codes);
    SDL_free(gamepad->down);
    SDL_free(gamepad->axes);
    SDL_free(gamepad);

    if (notify && instance_id) {
        SDL_PrivateJoystickRemoved(instance_id);
    }
    SDL_UnlockJoysticks();
}

static void gamepad_handle_name(void *data, struct pie_gamepad_v1 *object, const char *name)
{
    PIE_Gamepad *gamepad = (PIE_Gamepad *)data;
    SDL_free(gamepad->name);
    gamepad->name = SDL_strdup(name ? name : "");
}

static void gamepad_handle_id(void *data, struct pie_gamepad_v1 *object, uint32_t bustype, uint32_t vendor, uint32_t product, uint32_t version)
{
    PIE_Gamepad *gamepad = (PIE_Gamepad *)data;
    gamepad->bustype = (Uint16)bustype;
    gamepad->vendor = (Uint16)vendor;
    gamepad->product = (Uint16)product;
    gamepad->version = (Uint16)version;
}

static void gamepad_handle_buttons(void *data, struct pie_gamepad_v1 *object, struct wl_array *codes)
{
    PIE_Gamepad *gamepad = (PIE_Gamepad *)data;
    int n = (int)(codes->size / sizeof(uint32_t));

    SDL_free(gamepad->codes);
    gamepad->codes = (Uint32 *)SDL_malloc(n ? n * sizeof(Uint32) : 1);
    gamepad->ncodes = 0;
    if (gamepad->codes && n) {
        SDL_memcpy(gamepad->codes, codes->data, n * sizeof(Uint32));
        gamepad->ncodes = n;
    }
}

static void gamepad_handle_axis_info(void *data, struct pie_gamepad_v1 *object, uint32_t code, int32_t minimum, int32_t maximum, int32_t flat, int32_t fuzz, int32_t resolution)
{
    PIE_Gamepad *gamepad = (PIE_Gamepad *)data;
    PIE_GamepadAxis *axes;

    if (code > ABS_MAX || FindAxis(gamepad, code)) {
        return;
    }
    axes = (PIE_GamepadAxis *)SDL_realloc(gamepad->axes, (gamepad->naxes + 1) * sizeof(*axes));
    if (!axes) {
        return;
    }
    gamepad->axes = axes;
    SDL_zero(axes[gamepad->naxes]);
    axes[gamepad->naxes].code = code;
    axes[gamepad->naxes].minimum = minimum;
    axes[gamepad->naxes].maximum = maximum;
    axes[gamepad->naxes].flat = flat;
    axes[gamepad->naxes].fuzz = fuzz;
    axes[gamepad->naxes].resolution = resolution;
    gamepad->naxes++;
}

static void gamepad_handle_done(void *data, struct pie_gamepad_v1 *object)
{
    PIE_Gamepad *gamepad = (PIE_Gamepad *)data;

    SDL_LockJoysticks();
    if (!gamepad->name) {
        gamepad->name = SDL_strdup("");
    }
    if (gamepad->name && !gamepad->described) {
        SDL_free(gamepad->display_name);
        gamepad->display_name = SDL_CreateJoystickName(gamepad->vendor, gamepad->product, NULL, gamepad->name);
        DescribeGamepad(gamepad);
        AddGamepad(gamepad);
    }
    SDL_UnlockJoysticks();
}

static void gamepad_handle_enter(void *data, struct pie_gamepad_v1 *object, uint32_t serial, struct wl_surface *surface)
{
    PIE_Gamepad *gamepad = (PIE_Gamepad *)data;
    SDL_LockJoysticks();
    gamepad->focus = surface;
    SDL_UnlockJoysticks();
}

static void gamepad_handle_leave(void *data, struct pie_gamepad_v1 *object, uint32_t serial, struct wl_surface *surface)
{
    PIE_Gamepad *gamepad = (PIE_Gamepad *)data;
    SDL_LockJoysticks();
    ResetGamepad(gamepad);
    SDL_UnlockJoysticks();
}

static void gamepad_handle_button(void *data, struct pie_gamepad_v1 *object, uint32_t time, uint32_t code, uint32_t state)
{
    PIE_Gamepad *gamepad = (PIE_Gamepad *)data;
    bool down = (state == PIE_GAMEPAD_V1_BUTTON_STATE_PRESSED);

    SDL_LockJoysticks();
    int index = gamepad->focus && gamepad->down ? FindButton(gamepad, code) : -1;
    if (index >= 0 && gamepad->down[index] != down) {
        gamepad->down[index] = down;
        if (ReadyJoystick(gamepad)) {
            SDL_SendJoystickButton(SDL_GetTicksNS(), gamepad->joystick, (Uint8)index, down);
        }
    }
    SDL_UnlockJoysticks();
}

static void gamepad_handle_axis(void *data, struct pie_gamepad_v1 *object, uint32_t time, uint32_t code, int32_t value)
{
    PIE_Gamepad *gamepad = (PIE_Gamepad *)data;

    SDL_LockJoysticks();
    PIE_GamepadAxis *axis = gamepad->focus && gamepad->described ? FindAxis(gamepad, code) : NULL;
    if (axis) {
        axis->value = value;
        axis->reported = true;
        SendAxis(gamepad, axis, SDL_GetTicksNS());
    }
    SDL_UnlockJoysticks();
}

static void gamepad_handle_frame(void *data, struct pie_gamepad_v1 *object, uint32_t time)
{
}

static void gamepad_handle_removed(void *data, struct pie_gamepad_v1 *object)
{
    RemoveGamepad((PIE_Gamepad *)data, true);
}

static const struct pie_gamepad_v1_listener gamepad_listener = {
    gamepad_handle_name,
    gamepad_handle_id,
    gamepad_handle_buttons,
    gamepad_handle_axis_info,
    gamepad_handle_done,
    gamepad_handle_enter,
    gamepad_handle_leave,
    gamepad_handle_button,
    gamepad_handle_axis,
    gamepad_handle_frame,
    gamepad_handle_removed
};

static void seat_handle_gamepad(void *data, struct pie_gamepad_seat_v1 *object, struct pie_gamepad_v1 *pad)
{
    PIE_GamepadSeat *seat = (PIE_GamepadSeat *)data;
    PIE_Gamepad *gamepad = (PIE_Gamepad *)SDL_calloc(1, sizeof(*gamepad));
    PIE_Gamepad **link;

    if (!gamepad) {
        pie_gamepad_v1_destroy(pad);
        return;
    }
    gamepad->seat = seat;
    gamepad->object = pad;
    pie_gamepad_v1_add_listener(pad, &gamepad_listener, gamepad);

    SDL_LockJoysticks();
    for (link = &pie_gamepads; *link; link = &(*link)->next) {
    }
    *link = gamepad;
    SDL_UnlockJoysticks();
}

static const struct pie_gamepad_seat_v1_listener seat_listener = {
    seat_handle_gamepad
};

static void UnsubscribeSeat(PIE_GamepadSeat *entry, bool notify)
{
    for (;;) {
        PIE_Gamepad *gamepad;
        SDL_LockJoysticks();
        for (gamepad = pie_gamepads; gamepad && gamepad->seat != entry; gamepad = gamepad->next) {
        }
        SDL_UnlockJoysticks();
        if (!gamepad) {
            break;
        }
        RemoveGamepad(gamepad, notify);
    }
    if (entry->object) {
        pie_gamepad_seat_v1_destroy(entry->object);
        entry->object = NULL;
    }
}

void Wayland_PieGamepadAddSeat(SDL_WaylandSeat *seat)
{
    PIE_GamepadSeat *entry;

    if (!pie_manager || seat->display != pie_display) {
        return;
    }
    SDL_LockJoysticks();
    for (entry = pie_seats; entry; entry = entry->next) {
        if (entry->seat == seat) {
            SDL_UnlockJoysticks();
            return;
        }
    }
    entry = (PIE_GamepadSeat *)SDL_calloc(1, sizeof(*entry));
    if (entry) {
        entry->seat = seat;
        entry->next = pie_seats;
        pie_seats = entry;
        SubscribeSeat(entry);
    }
    SDL_UnlockJoysticks();
}

void Wayland_PieGamepadRemoveSeat(SDL_WaylandSeat *seat)
{
    PIE_GamepadSeat **link;
    PIE_GamepadSeat *entry;

    SDL_LockJoysticks();
    for (link = &pie_seats; *link && (*link)->seat != seat; link = &(*link)->next) {
    }
    entry = *link;
    if (entry) {
        *link = entry->next;
    }
    SDL_UnlockJoysticks();
    if (!entry) {
        return;
    }
    UnsubscribeSeat(entry, true);
    SDL_free(entry);
}

void Wayland_PieGamepadRemoveSurface(SDL_WaylandSeat *seat, struct wl_surface *surface)
{
    SDL_LockJoysticks();
    for (;;) {
        PIE_Gamepad *gamepad;
        for (gamepad = pie_gamepads; gamepad; gamepad = gamepad->next) {
            if (gamepad->seat->seat == seat && gamepad->focus && gamepad->focus == surface) {
                break;
            }
        }
        if (!gamepad) {
            break;
        }
        ResetGamepad(gamepad);
    }
    SDL_UnlockJoysticks();
}

void Wayland_PieGamepadInitManager(SDL_VideoData *display, Uint32 id, Uint32 version)
{
    SDL_WaylandSeat *seat;

    if (pie_manager) {
        return;
    }
    pie_manager = wl_registry_bind(display->registry, id, &pie_gamepad_manager_v1_interface, 1);
    pie_display = display;
    wl_list_for_each (seat, &display->seat_list, link) {
        Wayland_PieGamepadAddSeat(seat);
    }
}

void Wayland_PieGamepadQuit(SDL_VideoData *display)
{
    if (display != pie_display) {
        return;
    }
    while (pie_seats) {
        Wayland_PieGamepadRemoveSeat(pie_seats->seat);
    }
    if (pie_manager) {
        pie_gamepad_manager_v1_destroy(pie_manager);
        pie_manager = NULL;
    }
    pie_display = NULL;
}

static PIE_Gamepad *GetGamepadByIndex(int device_index)
{
    for (PIE_Gamepad *gamepad = pie_gamepads; gamepad; gamepad = gamepad->next) {
        if (gamepad->added && device_index-- == 0) {
            return gamepad;
        }
    }
    return NULL;
}

static bool PIE_JoystickInit(void)
{
    bool subscribed = false;

    pie_driver_ready = true;
    for (PIE_GamepadSeat *entry = pie_seats; entry; entry = entry->next) {
        if (!entry->object) {
            SubscribeSeat(entry);
            subscribed = true;
        }
    }
    if (subscribed && pie_display && SDL_IsMainThread()) {
        WAYLAND_wl_display_roundtrip(pie_display->display);
    }
    for (PIE_Gamepad *gamepad = pie_gamepads; gamepad; gamepad = gamepad->next) {
        AddGamepad(gamepad);
    }
    return true;
}

static int PIE_JoystickGetCount(void)
{
    int count = 0;
    for (PIE_Gamepad *gamepad = pie_gamepads; gamepad; gamepad = gamepad->next) {
        if (gamepad->added) {
            ++count;
        }
    }
    return count;
}

static void PIE_JoystickDetect(void)
{
}

static bool PIE_JoystickIsDevicePresent(Uint16 vendor_id, Uint16 product_id, Uint16 version, const char *name)
{
    return false;
}

static const char *PIE_JoystickGetDeviceName(int device_index)
{
    PIE_Gamepad *gamepad = GetGamepadByIndex(device_index);
    if (!gamepad) {
        return NULL;
    }
    return gamepad->display_name ? gamepad->display_name : gamepad->name;
}

static const char *PIE_JoystickGetDevicePath(int device_index)
{
    return NULL;
}

static int PIE_JoystickGetDeviceSteamVirtualGamepadSlot(int device_index)
{
    return -1;
}

static int PIE_JoystickGetDevicePlayerIndex(int device_index)
{
    return -1;
}

static void PIE_JoystickSetDevicePlayerIndex(int device_index, int player_index)
{
}

static SDL_GUID PIE_JoystickGetDeviceGUID(int device_index)
{
    PIE_Gamepad *gamepad = GetGamepadByIndex(device_index);
    SDL_GUID guid;
    if (gamepad) {
        return gamepad->guid;
    }
    SDL_zero(guid);
    return guid;
}

static SDL_JoystickID PIE_JoystickGetDeviceInstanceID(int device_index)
{
    PIE_Gamepad *gamepad = GetGamepadByIndex(device_index);
    return gamepad ? gamepad->instance_id : 0;
}

static bool PIE_JoystickOpen(SDL_Joystick *joystick, int device_index)
{
    PIE_Gamepad *gamepad = GetGamepadByIndex(device_index);

    if (!gamepad) {
        return SDL_SetError("No such device");
    }
    if (gamepad->joystick) {
        return SDL_SetError("Joystick already opened");
    }
    joystick->hwdata = (struct joystick_hwdata *)SDL_calloc(1, sizeof(*joystick->hwdata));
    if (!joystick->hwdata) {
        return false;
    }
    joystick->hwdata->gamepad = gamepad;
    joystick->hwdata->send_state = true;
    gamepad->joystick = joystick;
    joystick->nbuttons = gamepad->nbuttons;
    joystick->naxes = gamepad->nsdl_axes;
    joystick->nhats = gamepad->nhats;
    return true;
}

static void SendState(PIE_Gamepad *gamepad, SDL_Joystick *joystick)
{
    Uint64 timestamp = SDL_GetTicksNS();

    for (int i = 0; i < gamepad->naxes; ++i) {
        PIE_GamepadAxis *axis = &gamepad->axes[i];
        if (axis->slot >= 0) {
            SDL_JoystickAxisInfo *info = &joystick->axes[axis->slot];
            info->zero = IsStickOrHat(axis->code) ? 0 : SDL_JOYSTICK_AXIS_MIN;
            info->initial_value = info->value = info->zero;
            info->has_initial_value = info->has_second_value = true;
            if (axis->reported) {
                SendAxis(gamepad, axis, timestamp);
            }
        }
    }
    for (int h = 0; h < PIE_GAMEPAD_HATS; ++h) {
        if (gamepad->hat_slot[h] >= 0) {
            SDL_SendJoystickHat(timestamp, joystick, (Uint8)gamepad->hat_slot[h], HatValue(gamepad, h));
        }
    }
    for (int i = 0; i < gamepad->nbuttons; ++i) {
        if (gamepad->down[i]) {
            SDL_SendJoystickButton(timestamp, joystick, (Uint8)i, true);
        }
    }
}

static bool PIE_JoystickRumble(SDL_Joystick *joystick, Uint16 low_frequency_rumble, Uint16 high_frequency_rumble)
{
    return SDL_Unsupported();
}

static bool PIE_JoystickRumbleTriggers(SDL_Joystick *joystick, Uint16 left_rumble, Uint16 right_rumble)
{
    return SDL_Unsupported();
}

static bool PIE_JoystickSetLED(SDL_Joystick *joystick, Uint8 red, Uint8 green, Uint8 blue)
{
    return SDL_Unsupported();
}

static bool PIE_JoystickSendEffect(SDL_Joystick *joystick, const void *data, int size)
{
    return SDL_Unsupported();
}

static bool PIE_JoystickSetSensorsEnabled(SDL_Joystick *joystick, bool enabled)
{
    return SDL_Unsupported();
}

static void PIE_JoystickUpdate(SDL_Joystick *joystick)
{
    if (joystick->hwdata && joystick->hwdata->send_state && joystick->hwdata->gamepad) {
        joystick->hwdata->send_state = false;
        SendState(joystick->hwdata->gamepad, joystick);
    }
}

static void PIE_JoystickClose(SDL_Joystick *joystick)
{
    if (joystick->hwdata) {
        if (joystick->hwdata->gamepad) {
            joystick->hwdata->gamepad->joystick = NULL;
        }
        SDL_free(joystick->hwdata);
        joystick->hwdata = NULL;
    }
}

static void PIE_JoystickQuit(void)
{
    pie_driver_ready = false;
    for (PIE_GamepadSeat *entry = pie_seats; entry; entry = entry->next) {
        UnsubscribeSeat(entry, false);
    }
    if (pie_display) {
        WAYLAND_wl_display_flush(pie_display->display);
    }
}

static bool MapButton(const PIE_Gamepad *gamepad, SDL_InputMapping *out, Uint32 code)
{
    int index = FindButton(gamepad, code);
    if (index < 0) {
        return false;
    }
    out->kind = EMappingKind_Button;
    out->target = (Uint8)index;
    return true;
}

static bool MapAxis(PIE_Gamepad *gamepad, SDL_InputMapping *out, Uint32 code)
{
    PIE_GamepadAxis *axis = FindAxis(gamepad, code);
    if (!axis || axis->slot < 0) {
        return false;
    }
    out->kind = EMappingKind_Axis;
    out->target = (Uint8)axis->slot;
    return true;
}

static bool MapHat(const PIE_Gamepad *gamepad, SDL_InputMapping *out, int hat, Uint8 mask)
{
    int component = (mask == SDL_HAT_UP || mask == SDL_HAT_DOWN) ? 1 : 0;
    if (gamepad->hat_slot[hat] < 0 || gamepad->hat_axis[hat][component] < 0) {
        return false;
    }
    out->kind = EMappingKind_Hat;
    out->target = (Uint8)((gamepad->hat_slot[hat] << 4) | mask);
    return true;
}

static void MapDPadAxis(PIE_Gamepad *gamepad, SDL_InputMapping *negative, SDL_InputMapping *positive, Uint32 code)
{
    if (MapAxis(gamepad, negative, code)) {
        *positive = *negative;
        negative->half_axis_negative = true;
        positive->half_axis_positive = true;
    }
}

static bool MappedToAxis(PIE_Gamepad *gamepad, const SDL_InputMapping *mapping, Uint32 code)
{
    PIE_GamepadAxis *axis = FindAxis(gamepad, code);
    return axis && axis->slot >= 0 && mapping->kind == EMappingKind_Axis && mapping->target == axis->slot;
}

static bool UsesAxis(PIE_Gamepad *gamepad, const SDL_GamepadMapping *out, Uint32 code)
{
    return MappedToAxis(gamepad, &out->lefttrigger, code) || MappedToAxis(gamepad, &out->righttrigger, code);
}

static bool PIE_JoystickGetGamepadMapping(int device_index, SDL_GamepadMapping *out)
{
    PIE_Gamepad *gamepad = GetGamepadByIndex(device_index);
    bool positional;

    if (!gamepad || (FindButton(gamepad, BTN_SOUTH) < 0 && FindButton(gamepad, BTN_EAST) < 0)) {
        return false;
    }

    positional = (gamepad->vendor == USB_VENDOR_SONY || gamepad->vendor == PIE_GAMEPAD_VENDOR);
    MapButton(gamepad, &out->a, BTN_SOUTH);
    MapButton(gamepad, &out->b, BTN_EAST);
    MapButton(gamepad, &out->x, positional ? BTN_WEST : BTN_X);
    MapButton(gamepad, &out->y, positional ? BTN_NORTH : BTN_Y);
    MapButton(gamepad, &out->back, BTN_SELECT);
    MapButton(gamepad, &out->start, BTN_START);
    MapButton(gamepad, &out->leftstick, BTN_THUMBL);
    MapButton(gamepad, &out->rightstick, BTN_THUMBR);

    if (!MapButton(gamepad, &out->leftshoulder, BTN_TL) &&
        !MapHat(gamepad, &out->leftshoulder, 1, SDL_HAT_DOWN)) {
        MapAxis(gamepad, &out->leftshoulder, ABS_HAT1Y);
    }
    if (!MapButton(gamepad, &out->rightshoulder, BTN_TR) &&
        !MapHat(gamepad, &out->rightshoulder, 1, SDL_HAT_RIGHT)) {
        MapAxis(gamepad, &out->rightshoulder, ABS_HAT1X);
    }

    if (!MapAxis(gamepad, &out->lefttrigger, ABS_HAT2Y) &&
        !MapHat(gamepad, &out->lefttrigger, 2, SDL_HAT_DOWN) &&
        !MapAxis(gamepad, &out->lefttrigger, ABS_BRAKE) &&
        !MapAxis(gamepad, &out->lefttrigger, ABS_Z)) {
        MapButton(gamepad, &out->lefttrigger, BTN_TL2);
    }
    if (!MapAxis(gamepad, &out->righttrigger, ABS_HAT2X) &&
        !MapHat(gamepad, &out->righttrigger, 2, SDL_HAT_RIGHT) &&
        !MapAxis(gamepad, &out->righttrigger, ABS_GAS) &&
        !MapAxis(gamepad, &out->righttrigger, ABS_RZ)) {
        MapButton(gamepad, &out->righttrigger, BTN_TR2);
    }

    if (FindButton(gamepad, BTN_DPAD_UP) >= 0 && FindButton(gamepad, BTN_DPAD_DOWN) >= 0 &&
        FindButton(gamepad, BTN_DPAD_LEFT) >= 0 && FindButton(gamepad, BTN_DPAD_RIGHT) >= 0) {
        MapButton(gamepad, &out->dpup, BTN_DPAD_UP);
        MapButton(gamepad, &out->dpdown, BTN_DPAD_DOWN);
        MapButton(gamepad, &out->dpleft, BTN_DPAD_LEFT);
        MapButton(gamepad, &out->dpright, BTN_DPAD_RIGHT);
    } else if (gamepad->hat_slot[0] >= 0) {
        MapHat(gamepad, &out->dpup, 0, SDL_HAT_UP);
        MapHat(gamepad, &out->dpdown, 0, SDL_HAT_DOWN);
        MapHat(gamepad, &out->dpleft, 0, SDL_HAT_LEFT);
        MapHat(gamepad, &out->dpright, 0, SDL_HAT_RIGHT);
    } else {
        MapDPadAxis(gamepad, &out->dpleft, &out->dpright, ABS_HAT0X);
        MapDPadAxis(gamepad, &out->dpup, &out->dpdown, ABS_HAT0Y);
    }

    if (FindAxis(gamepad, ABS_X) && FindAxis(gamepad, ABS_Y)) {
        MapAxis(gamepad, &out->leftx, ABS_X);
        MapAxis(gamepad, &out->lefty, ABS_Y);
    }
    if (FindAxis(gamepad, ABS_RX) && FindAxis(gamepad, ABS_RY)) {
        MapAxis(gamepad, &out->rightx, ABS_RX);
        MapAxis(gamepad, &out->righty, ABS_RY);
    } else if (FindAxis(gamepad, ABS_Z) && FindAxis(gamepad, ABS_RZ) &&
               !UsesAxis(gamepad, out, ABS_Z) && !UsesAxis(gamepad, out, ABS_RZ)) {
        MapAxis(gamepad, &out->rightx, ABS_Z);
        MapAxis(gamepad, &out->righty, ABS_RZ);
    }

    MapButton(gamepad, &out->left_paddle1, BTN_GRIPL);
    MapButton(gamepad, &out->right_paddle1, BTN_GRIPR);
    MapButton(gamepad, &out->left_paddle2, BTN_GRIPL2);
    MapButton(gamepad, &out->right_paddle2, BTN_GRIPR2);
    return true;
}

SDL_JoystickDriver SDL_PIE_WAYLAND_JoystickDriver = {
    PIE_JoystickInit,
    PIE_JoystickGetCount,
    PIE_JoystickDetect,
    PIE_JoystickIsDevicePresent,
    PIE_JoystickGetDeviceName,
    PIE_JoystickGetDevicePath,
    PIE_JoystickGetDeviceSteamVirtualGamepadSlot,
    PIE_JoystickGetDevicePlayerIndex,
    PIE_JoystickSetDevicePlayerIndex,
    PIE_JoystickGetDeviceGUID,
    PIE_JoystickGetDeviceInstanceID,
    PIE_JoystickOpen,
    PIE_JoystickRumble,
    PIE_JoystickRumbleTriggers,
    PIE_JoystickSetLED,
    PIE_JoystickSendEffect,
    PIE_JoystickSetSensorsEnabled,
    PIE_JoystickUpdate,
    PIE_JoystickClose,
    PIE_JoystickQuit,
    PIE_JoystickGetGamepadMapping
};

#endif
