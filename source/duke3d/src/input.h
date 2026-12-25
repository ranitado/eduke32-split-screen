//-------------------------------------------------------------------------
/*
Copyright (C) 2010 EDuke32 developers and contributors

This file is part of EDuke32.

EDuke32 is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License version 2
as published by the Free Software Foundation.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
*/
//-------------------------------------------------------------------------

#ifndef input_h_
#define input_h_

extern int32_t I_CheckAllInput(void);
extern void I_BeginMenuInputFrame(void);
extern void I_ClearAllInput(void);
extern void I_ClearLast(void);

// Advance = Selecting a menu option || Saying "Yes" || Going forward in Help/Credits
// Return = Closing a sub-menu || Saying "No"
// General = Advance + Return = Skipping screens
// Escape = Opening the menu in-game (should not be any gamefuncs)

extern int32_t I_AdvanceTrigger(void);
extern int32_t I_GeneralTrigger(void);
extern int32_t I_ReturnTrigger(void);
extern int32_t I_EscapeTrigger(void);
enum : uint32_t
{
    GAMEPADSTATE_TRIGGERLEFT  = 1u << 30,
    GAMEPADSTATE_TRIGGERRIGHT = 1u << 31,
};

// Which devices are being used. Call once per frame, in menus and in play.
extern void I_PollInputDevices(void);
// The buttons pressed on this pad since the last frame, triggers included (GAMEPADSTATE_*).
extern uint32_t I_GetNewGamepadButtons(int32_t gamepadIndex);
// The key (scan code) or mouse button (-1) pressed since the last frame, 0: none.
extern int32_t I_GetNewKeyPress(void);
// The device that chose something in a menu a moment ago (SPLITSCREEN_INPUT_*), NONE if nobody did. Each press counts once.
extern int32_t I_TakeStartingInput(void);
// On a console nobody has a keyboard until a key is pressed. -consoleinput: the same on a PC, for tests.
extern int32_t g_consoleInputRules;
extern int32_t I_ConsoleInputRules(void);
extern int32_t I_KeyboardIsReal(void);
extern int32_t I_MenuGamepadActivity(void);

extern void I_LockNonPrimaryMenuGamepads(int32_t milliseconds);
extern void I_LockMenuInputToPlayer(int32_t playerNum, int32_t milliseconds);
extern void I_AdvanceTriggerClear(void);
extern void I_GeneralTriggerClear(void);

#define I_ReturnTriggerClear I_ClearLast
#define I_EscapeTriggerClear I_ClearLast

extern int32_t I_MenuUp(void);
extern int32_t I_MenuDown(void);
extern int32_t I_MenuLeft(void);
extern int32_t I_MenuRight(void);
extern int32_t I_MenuTabLeft(void);
extern int32_t I_MenuTabRight(void);

extern void I_MenuUpClear(void);
extern void I_MenuDownClear(void);
extern void I_MenuLeftClear(void);
extern void I_MenuRightClear(void);
#define I_MenuTabLeftClear  I_ClearLast
#define I_MenuTabRightClear I_ClearLast

extern int32_t I_PanelUp(void);
extern int32_t I_PanelDown(void);

extern void I_PanelUpClear(void);
extern void I_PanelDownClear(void);

extern int32_t I_SliderLeft(void);
extern int32_t I_SliderRight(void);

#define I_SliderLeftClear  I_ClearLast
#define I_SliderRightClear I_ClearLast

enum EnterTextFlags_t {
    INPUT_NUMERIC        = 0x00000001,
};

extern int32_t I_EnterText(char *t, int32_t maxlength, int32_t flags);

#define FF_WEAPON_MAX_TIME 66
#define FF_WEAPON_DMG_MIN  10
#define FF_WEAPON_DMG_MAX  50

#define FF_WEAPON_DMG_SCALE  8
#define FF_WEAPON_TIME_SCALE 3

#define FF_PLAYER_DMG_SCALE  10
#define FF_PLAYER_TIME_SCALE 4

static FORCE_INLINE void I_AddForceFeedback(int const lo, int const hi, int const time)
{
    if (!joystick.hasRumble || !ud.config.controllerRumble)
        return;

#ifdef SPLITSCREEN_MOD_HACKS
    if (G_GetSplitScreenInputGamepadIndex(G_GetSplitScreenPlayerInput(myconnectindex)) != 0)
        return;
#endif

    joystick.rumbleHigh = min<int>(UINT16_MAX, joystick.rumbleHigh + hi);
    joystick.rumbleLow  = min<int>(UINT16_MAX, joystick.rumbleLow + lo);
    joystick.rumbleTime = max<int>(time, joystick.rumbleTime);
}

#endif
