/*
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef SDL_piegamepad_h_
#define SDL_piegamepad_h_

#include "SDL_internal.h"

struct SDL_VideoData;
struct SDL_WaylandSeat;
struct wl_surface;

extern void Wayland_PieGamepadInitManager(struct SDL_VideoData *display, Uint32 id, Uint32 version);
extern void Wayland_PieGamepadAddSeat(struct SDL_WaylandSeat *seat);
extern void Wayland_PieGamepadRemoveSeat(struct SDL_WaylandSeat *seat);
extern void Wayland_PieGamepadRemoveSurface(struct SDL_WaylandSeat *seat, struct wl_surface *surface);
extern int Wayland_PieGamepadApplyMapping(SDL_Joystick *joystick, SDL_GamepadBinding *bindings, int count, bool default_mapping);
extern void Wayland_PieGamepadQuit(struct SDL_VideoData *display);

#endif
