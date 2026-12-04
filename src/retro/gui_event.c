/*
  Hatari - gui_event.c

  SPDX-License-Identifier: GPL-2.0-or-later

  User interface (libretro) event handling
*/

#include <stdlib.h>
#include <libretro.h>

#include "main.h"
#include "configuration.h"
#include "control.h"
#include "conv_st.h"
#include "gui_event.h"
#include "ikbd.h"
#include "vme_atw800.h"
#include "log.h"
#include "main_retro.h"
#include "screen.h"
#include "shortcut.h"
#include "stMemory.h"
#include "vdi.h"
#include "video.h"


void GuiEvent_WarpMouse(int x, int y, bool restore)
{
}


/**
 * Handle mouse motion.
 */
static bool GuiEvent_HandleMouseMotion(void)
{
	static int ax = 0, ay = 0;
	int dx, dy;

	dx  = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X);
	dy  = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y);

	/* Ignore motion when position has changed right after a reset or TOS
	 * (especially version 4.04) might get confused and play key clicks */
	if (nVBLs < 10)
	{
		return false;
	}

	/* In zoomed low res mode, we divide dx and dy by the zoom factor so that
	 * the ST mouse cursor stays in sync with the host mouse. However, we have
	 * to take care of lowest bit of dx and dy which will get lost when
	 * dividing. So we store these bits in ax and ay and add them to dx and dy
	 * the next time. */
	if (nScreenZoomX != 1)
	{
		dx += ax;
		ax = dx % nScreenZoomX;
		dx /= nScreenZoomX;
	}
	if (nScreenZoomY != 1)
	{
		dy += ay;
		ay = dy % nScreenZoomY;
		dy /= nScreenZoomY;
	}

	KeyboardProcessor.Mouse.dx += dx;
	KeyboardProcessor.Mouse.dy += dy;
	return dx != 0 || dy != 0;
}


/*
 * Absolute pointing (RETRO_DEVICE_POINTER: touch screens, or a host mouse
 * that isn't captured). The ST only knows relative mouse packets, so the
 * GEM mouse position is read from the Line-A variables (GCURX/GCURY) and
 * the difference to the pointer target is fed to the IKBD as a delta.
 * A new delta is only sent once the previous one has been transmitted
 * completely, so a GEM position that hasn't caught up yet can't cause an
 * overshoot. Programs that don't use the GEM mouse (many games) need the
 * relative RETRO_DEVICE_MOUSE instead.
 */
#define LA_GCURX	(-0x25a)
#define LA_GCURY	(-0x258)
#define LA_V_REZ_HZ	(-0x00c)
#define LA_V_REZ_VT	(-0x004)

static bool ptr_steering;	/* moving the GEM mouse towards a goal */
static int ptr_tx = -1, ptr_ty = -1;	/* latest pointer target */
static int16_t ptr_last_x, ptr_last_y;
static bool ptr_button;		/* left button from a pointer press */
static bool ptr_btn_pend;	/* button change waiting for its position */
static bool ptr_btn_want;
static int ptr_bx, ptr_by;	/* where that change happened */
static int ptr_hold;		/* frames to stand still after a button change */
static int ptr_dwell;		/* frames the mouse has rested on the goal */
static bool ptr_moved_far;	/* travelled since the last button change */
/* Relative fallback: a program that keeps its own mouse (most games)
 * never moves GEM's. Then pointer motion is passed on as relative motion
 * and presses go straight to the button, until GEM's mouse moves again. */
static bool ptr_rel;
static int ptr_rel_gx, ptr_rel_gy;	/* GEM mouse when relative mode began */
static int ptr_stalls;		/* deltas sent that didn't move GEM's mouse */
static int ptr_gx = -1, ptr_gy = -1;

/* hatari_pointer_mode: relative = no absolute reports to a non-GEM guest
 * (touch works like a touchpad) */
bool GuiEvent_PointerRelative;

/* Absolute pointing for a guest without GEM (a Unix): if it put the IKBD
 * into absolute mode, the reported position is set directly; otherwise
 * unsolicited 0xF7 absolute reports are sent, scaled to 0..65535 across
 * the screen, carrying the pointer's button changes (they don't go into
 * the relative packets as well, or the guest would see each twice). */
static int abs_sent_x = -1, abs_sent_y = -1;
static bool abs_sent_pressed;

static bool GuiEvent_AbsReport(int x, int y, bool pressed)
{
	uint8_t b = 0;
	if (pressed != abs_sent_pressed)
		b = pressed ? 0x04 : 0x08;
	if (x == abs_sent_x && y == abs_sent_y && !b)
		return true;
	if (!IKBD_SendAbsMouseReport(b, x, y))
		return false;	/* no room: try again next frame */
	abs_sent_x = x;
	abs_sent_y = y;
	abs_sent_pressed = pressed;
	return true;
}

static bool GuiEvent_MousePending(void)
{
	return KeyboardProcessor.Mouse.dx || KeyboardProcessor.Mouse.dy
	    || KeyboardProcessor.Mouse.DeltaX || KeyboardProcessor.Mouse.DeltaY;
}

static void GuiEvent_PointerSteer(void)
{
	ptr_steering = true;
	ptr_stalls = 0;
	ptr_gx = ptr_gy = -1;
}

static void GuiEvent_HandlePointer(bool relative_moved)
{
	uint32_t la = VDI_GetLineABase();
	int16_t px, py;
	int w, h, goal_x, goal_y;
	bool pressed;

	if (input_state_cb(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_IS_OFFSCREEN)
	    || nVBLs < 10)
	{
		ptr_steering = false;
		ptr_btn_pend = false;
		ptr_button = false;
		ptr_tx = -1;
		if (abs_sent_pressed && abs_sent_x >= 0)
			GuiEvent_AbsReport(abs_sent_x, abs_sent_y, false);
		return;
	}
	px = input_state_cb(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_X);
	py = input_state_cb(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_Y);
	pressed = input_state_cb(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_PRESSED);

	/* The guest asked for absolute positions (IKBD command 0x09) */
	if (!GuiEvent_PointerRelative && IKBD_MouseIsAbsolute())
	{
		IKBD_SetAbsMousePosition(((int)px + 0x7fff) * 65535u / 0xfffe,
		                         ((int)py + 0x7fff) * 65535u / 0xfffe);
		ptr_button = pressed;
		ptr_btn_pend = false;
		ptr_steering = false;
		ptr_tx = -1;
		return;
	}

	/* No GEM to steer, but a guest that reads absolute reports: Atari
	 * System V's Xatw, which runs only on the ATW800/2 card and reads
	 * the raw IKBD stream while its screen is up. Anything else there
	 * (the console, the stock X server on the TT shifter) gets the bytes
	 * through the kernel keyboard driver, which takes them for keys.
	 * Not covered: Xatw's keyboard loan (Ctrl+Alt+F10), which gives the
	 * console the keyboard while the card still shows X. */
	if (!GuiEvent_PointerRelative && la == 0 && ATW800_ShowsPicture())
	{
		GuiEvent_AbsReport(((int)px + 0x7fff) * 65535u / 0xfffe,
		                   ((int)py + 0x7fff) * 65535u / 0xfffe, pressed);
		ptr_button = false;
		ptr_btn_pend = false;
		ptr_steering = false;
		ptr_tx = -1;
		return;
	}

	/* No Line-A variables (no built-in cartridge, so no GEMDOS drive;
	 * e.g. a Unix such as Atari System V): nothing to steer by, so
	 * pointer motion is relative motion in screen pixels and presses go
	 * straight to the button */
	if (la == 0)
	{
		int fw, fh, tx, ty;
		Screen_GetDimension(NULL, &fw, &fh, NULL);
		if (fw <= 0 || fh <= 0)
			return;
		tx = ((int)px + 0x7fff) * fw / 0xfffe;
		ty = ((int)py + 0x7fff) * fh / 0xfffe;
		/* a jump of more than 1/12 of the screen in one frame is a
		 * finger landing somewhere new, not motion (like a touchpad) */
		if (ptr_tx >= 0 && (tx != ptr_tx || ty != ptr_ty)
		    && abs(tx - ptr_tx) < fw / 12 && abs(ty - ptr_ty) < fh / 12)
		{
			KeyboardProcessor.Mouse.dx += (tx - ptr_tx) / (nScreenZoomX ? nScreenZoomX : 1);
			KeyboardProcessor.Mouse.dy += (ty - ptr_ty) / (nScreenZoomY ? nScreenZoomY : 1);
		}
		ptr_tx = tx;
		ptr_ty = ty;
		ptr_button = pressed;
		ptr_btn_pend = false;
		ptr_steering = false;
		return;
	}

	w = (int16_t)STMemory_ReadWord(la + LA_V_REZ_HZ);
	h = (int16_t)STMemory_ReadWord(la + LA_V_REZ_VT);
	if (w <= 0 || h <= 0)
		return;

	if (px != ptr_last_x || py != ptr_last_y || ptr_tx < 0)
	{
		int ox = ptr_tx, oy = ptr_ty;
		ptr_last_x = px;
		ptr_last_y = py;
		ptr_tx = ((int)px + 0x7fff) * w / 0xfffe;
		ptr_ty = ((int)py + 0x7fff) * h / 0xfffe;
		if (ptr_tx >= w) ptr_tx = w - 1;
		if (ptr_ty >= h) ptr_ty = h - 1;
		if (ptr_rel && ox >= 0 && abs(ptr_tx - ox) < w / 12 && abs(ptr_ty - oy) < h / 12)
		{
			KeyboardProcessor.Mouse.dx += ptr_tx - ox;
			KeyboardProcessor.Mouse.dy += ptr_ty - oy;
		}
		else if (!ptr_rel)
			GuiEvent_PointerSteer();
	}

	if (ptr_rel)
	{
		/* GEM's mouse follows again (e.g. back on the desktop):
		 * return to absolute pointing */
		if ((int16_t)STMemory_ReadWord(la + LA_GCURX) != ptr_rel_gx
		    || (int16_t)STMemory_ReadWord(la + LA_GCURY) != ptr_rel_gy)
		{
			ptr_rel = false;
			GuiEvent_PointerSteer();
		}
		else
		{
			ptr_button = pressed;
			ptr_btn_pend = false;
			return;
		}
	}
	/* relative motion this frame wins over an unchanged target */
	if (relative_moved)
		ptr_steering = false;

	/* A press or release belongs to the position where it happened: go
	 * there first, then change the button, then follow the pointer on.
	 * Without this a drag would start wherever the GEM mouse was when
	 * it finally stood still. */
	if (!ptr_btn_pend && pressed != ptr_button)
	{
		ptr_btn_pend = true;
		ptr_btn_want = pressed;
		ptr_bx = ptr_tx;
		ptr_by = ptr_ty;
		GuiEvent_PointerSteer();
	}

	if (!ptr_steering || GuiEvent_MousePending())
	{
		if (ptr_hold > 0)
			ptr_hold--;
		return;
	}

	goal_x = ptr_btn_pend ? ptr_bx : ptr_tx;
	goal_y = ptr_btn_pend ? ptr_by : ptr_ty;
	{
		int gx = (int16_t)STMemory_ReadWord(la + LA_GCURX);
		int gy = (int16_t)STMemory_ReadWord(la + LA_GCURY);
		int dx = goal_x - gx;
		int dy = goal_y - gy;

		/* After a press, stand still for a while before moving on, so
		 * that a drag starting at once still begins here (the AES needs
		 * this e.g. before it starts a window drag). A button change on
		 * the spot (the release of a tap, a double click) isn't held up. */
		if (ptr_hold > 0)
		{
			ptr_hold--;
			if (dx != 0 || dy != 0 || !ptr_btn_pend)
				return;
		}

		/* a program that doesn't use the GEM mouse leaves GCURX/Y
		 * alone: give up rather than send deltas forever */
		if (gx == ptr_gx && gy == ptr_gy)
			ptr_stalls++;
		ptr_gx = gx;
		ptr_gy = gy;

		if (ptr_stalls >= 3 && (dx != 0 || dy != 0))
		{
			/* GEM's mouse doesn't follow: the program has its own */
			ptr_rel = true;
			ptr_rel_gx = gx;
			ptr_rel_gy = gy;
			ptr_steering = false;
			ptr_button = pressed;
			ptr_btn_pend = false;
			return;
		}
		if (dx == 0 && dy == 0)
		{
			/* Rest on the spot before pressing: the AES screen
			 * manager only takes over the button (window title,
			 * sliders, ...) after its MU_M1 event has seen the
			 * mouse enter that area, so a press in the same frame
			 * as the arrival would go to the application. */
			if (ptr_btn_pend && ptr_btn_want && ptr_moved_far && ptr_dwell < 4)
			{
				ptr_dwell++;
				return;
			}
			if (ptr_btn_pend)
			{
				ptr_button = ptr_btn_want;
				ptr_btn_pend = false;
				ptr_hold = ptr_button ? 12 : 2;
				ptr_moved_far = false;
				ptr_dwell = 0;
				if (goal_x != ptr_tx || goal_y != ptr_ty)
					GuiEvent_PointerSteer();
				else
					ptr_steering = false;
			}
			else
				ptr_steering = false;
		}
		else
		{
			KeyboardProcessor.Mouse.dx += dx;
			KeyboardProcessor.Mouse.dy += dy;
			ptr_dwell = 0;
			/* a few pixels of finger wobble isn't a move to a new
			 * spot: only a real move needs the rest before a press */
			if (abs(dx) + abs(dy) > 4)
				ptr_moved_far = true;
		}
	}
}


static void GuiEvent_HandleMouseButton(void)
{
	bool bl = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT)
	          || ptr_button;
	bool bm = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_MIDDLE);
	bool br = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_RIGHT);

	/* While a double-click sequence runs, the IKBD code drives the left
	 * button from its pattern: don't overwrite it every frame */
	if (Keyboard.LButtonDblClk == 0)
	{
		if (bl)
			Keyboard.bLButtonDown |= BUTTON_MOUSE;
		else
			Keyboard.bLButtonDown &= ~BUTTON_MOUSE;
	}

	if (br)
	{
		Keyboard.bRButtonDown |= BUTTON_MOUSE;
	}
	else
	{
		Keyboard.bRButtonDown &= ~BUTTON_MOUSE;
	}


	/* Start a double-click sequence in emulation time, once per press
	 * (re-starting it every frame the button is held would keep it from
	 * ever completing), and only once absolute pointing is done with
	 * earlier work (moving there, and the click before it) and the left
	 * button has been up for longer than any GEM double-click time.
	 * A touch screen's double tap first sends a single click: if the
	 * double click followed it at once, GEM would pair that click with
	 * the first of the two and nothing would open. */
	static bool bm_prev, dbl_req;
	static int left_quiet;		/* frames the left button has been up */
	if (Keyboard.bLButtonDown & BUTTON_MOUSE)
		left_quiet = 0;
	else if (left_quiet < 1000)
		left_quiet++;
	if (bm && !bm_prev)
		dbl_req = true;
	bm_prev = bm;
	if (dbl_req && !ptr_btn_pend && !ptr_button && !ptr_steering
	    && ptr_hold == 0 && !GuiEvent_MousePending() && left_quiet >= 30)
	{
		Keyboard.LButtonDblClk = 1;
		dbl_req = false;
	}
}


/**
 * Poll events from libretro.
 * Here we process the events (keyboard, mouse, ...) and map it to
 * Atari IKBD events.
 */
void GuiEvent_EventHandler(void)
{
	GuiEvent_HandlePointer(GuiEvent_HandleMouseMotion());
	GuiEvent_HandleMouseButton();
}
