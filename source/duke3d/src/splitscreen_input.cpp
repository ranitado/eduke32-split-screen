//-------------------------------------------------------------------------
/*
Copyright (C) 2026 EDuke32 developers and contributors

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

#include "splitscreen_input.h"
#include "anim.h"

#include "build.h"
#include "cmdline.h"
#include "duke3d.h"
#include "dukematch.h"
#include "global.h"
#include "input.h"
#include "config.h"
#include "menus.h"
#include "player.h"
#include "sounds.h"
#include "splitscreen.h"
#include "survival.h"
#include "text.h"

#include "baselayer.h"

namespace
{
constexpr int DIGITAL_AXIS_DEADZONE = 12000;
constexpr int RUN_TRIGGER_DEADZONE  = 24000;
constexpr int RUN_TRIGGER_DELTA     = 6000;
constexpr int NORMALKEYMOVE     = 40;  // KEEPINSYNC player.cpp
constexpr int WALKKEYMOVE       = 50;
constexpr int RUNKEYMOVE        = NORMALKEYMOVE << 1;
constexpr float TURN_RATE       = 28.f;
constexpr float VERTICAL_AIM_FEEL_SCALE = 1.2f;
constexpr float LOOK_RATE       = TURN_RATE * 0.25f * VERTICAL_AIM_FEEL_SCALE;
constexpr float PRECISION_AIM_SENS_X = .8f;
constexpr float PRECISION_AIM_SENS_Y = .8f;
constexpr float AIM_REFERENCE_FPS = 60.f;
constexpr int MAX_LOCAL_PLAYERS = 4;
constexpr int MAX_LOCAL_GAMEPADS = MAXSPLITSCREENGAMEPADS;

enum split_config_menu_page_t
{
    SPLIT_CONFIG_MENU_CLOSED,
    SPLIT_CONFIG_MENU_MAIN,
    SPLIT_CONFIG_MENU_PLAYER,
    SPLIT_CONFIG_MENU_CONTROL,
    SPLIT_CONFIG_MENU_CONTROLLER,
    SPLIT_CONFIG_MENU_DISCONNECT_CONFIRM,
};

struct split_config_menu_state_t
{
    split_config_menu_page_t page;
    int current;
};

enum : int
{
    GP_A = 0,
    GP_B,
    GP_X,
    GP_Y,
    GP_BACK,
    GP_GUIDE,
    GP_START,
    GP_LEFTSTICK,
    GP_RIGHTSTICK,
    GP_LEFTSHOULDER,
    GP_RIGHTSHOULDER,
    GP_DPAD_UP,
    GP_DPAD_DOWN,
    GP_DPAD_LEFT,
    GP_DPAD_RIGHT,
};

static input_t g_splitScreenLocalInputs[MAXPLAYERS];
static uint32_t g_splitScreenPrevButtons[MAXPLAYERS];
static uint32_t g_splitScreenIgnoredButtons[MAXPLAYERS]; // until they are released, triggers (GAMEPADSTATE_*) too
static uint8_t g_splitScreenPrevAxisActive[MAXPLAYERS][GAMEPAD_AXIS_COUNT][2];
static int16_t g_splitScreenRunTriggerBaseline[MAXPLAYERS][GAMEPAD_AXIS_COUNT];
static uint8_t g_splitScreenRunTriggerBaselineSet[MAXPLAYERS][GAMEPAD_AXIS_COUNT];
static uint8_t g_splitScreenPadConnected[MAXPLAYERS];
static int8_t g_splitScreenWeaponQueuedDir[MAXPLAYERS];
static uint8_t g_splitScreenWeaponHeld[MAXPLAYERS][2];
static split_config_menu_state_t g_splitScreenConfigMenu[MAXPLAYERS];
static uint32_t g_playersWithInput; // the last time the game was not paused
static bool g_missingInputPause;
static uint64_t g_splitScreenAimLastTicks[MAXPLAYERS];

static char const * const s_splitMenuAutoAimNames[] = { "Never", "Always", "Hitscan only" };
static int32_t const s_splitMenuAutoAimValues[] = { 0, 1, 2 };
static char const * const s_splitMenuNoYesNames[] = { "Off", "On" };
static char const * const s_splitMenuEquipPickupNames[] = { "Never", "If new" };
static char const * const s_splitMenuColorNames[] = { "Auto", "Blue", "Red", "Green", "Gray", "Dark gray", "Dark green", "Brown", "Dark blue", "Bright red", "Yellow" };
static int32_t const s_splitMenuColorValues[] = { 0, 9, 10, 11, 12, 13, 14, 15, 16, 21, 23 };
static char const * const s_splitMenuTeamNames[] = { "Blue", "Red", "Green", "Gray" };

static void G_PlaySplitScreenMenuSound(int const sound)
{
    S_PlaySound(sound);
}

static bool G_CanReassignInput(void);

static bool G_HasNativeSplitScreenGamepads(void)
{
    return G_HaveSplitScreen() || !G_SplitScreenInputHasKeyboardMouse(G_GetSplitScreenPlayerInput(myconnectindex));
}

static int G_GetGamepadIndexForPlayer(int const playerNum)
{
    return G_GetSplitScreenInputGamepadIndex(G_GetSplitScreenPlayerInput(playerNum));
}

static int G_GetPlayerForGamepadIndex(int const gamepadIndex)
{
    for (int playerNum = 0; playerNum < MAX_LOCAL_PLAYERS; ++playerNum)
        if (G_GetGamepadIndexForPlayer(playerNum) == gamepadIndex)
            return playerNum;

    return -1;
}

static int G_GetPlayerWhoNeedsInput(void)
{
    for (int viewIndex = 0; viewIndex < G_GetSplitScreenPlayerCount(); ++viewIndex)
    {
        int const playerNum = G_GetSplitScreenPlayer(viewIndex);
        if (G_SplitScreenPlayerNeedsInput(playerNum))
            return playerNum;
    }

    return -1;
}

static bool G_GamepadButtonHeld(uint32_t const buttons, int const button)
{
    return (buttons & (1u << button)) != 0;
}

static bool G_GamepadButtonPressed(uint32_t const buttons, uint32_t const previousButtons, int const button)
{
    uint32_t const mask = (1u << button);
    return (buttons & mask) != 0 && (previousButtons & mask) == 0;
}

static int32_t const (*G_GetConfiguredButtonFunctions(int const controllerProfile))[2]
{
    return controllerProfile == 0 ? ud.config.JoystickFunctions : ud.config.SplitScreenJoystickFunctions[controllerProfile - 1];
}

static int32_t const (*G_GetConfiguredDigitalFunctions(int const controllerProfile))[2]
{
    return controllerProfile == 0 ? ud.config.JoystickDigitalFunctions : ud.config.SplitScreenJoystickDigitalFunctions[controllerProfile - 1];
}

static int32_t const *G_GetConfiguredAnalogAxes(int const controllerProfile)
{
    return controllerProfile == 0 ? ud.config.JoystickAnalogueAxes : ud.config.SplitScreenJoystickAnalogueAxes[controllerProfile - 1];
}

static float const *G_GetConfiguredAnalogSensitivity(int const controllerProfile)
{
    return controllerProfile == 0 ? ud.config.JoystickAnalogueSensitivity : ud.config.SplitScreenJoystickAnalogueSensitivity[controllerProfile - 1];
}

static int32_t const *G_GetConfiguredAnalogInvert(int const controllerProfile)
{
    return controllerProfile == 0 ? ud.config.JoystickAnalogueInvert : ud.config.SplitScreenJoystickAnalogueInvert[controllerProfile - 1];
}

static int32_t const *G_GetConfiguredAnalogDead(int const controllerProfile)
{
    return controllerProfile == 0 ? ud.config.JoystickAnalogueDead : ud.config.SplitScreenJoystickAnalogueDead[controllerProfile - 1];
}

static int32_t const *G_GetConfiguredAnalogSaturate(int const controllerProfile)
{
    return controllerProfile == 0 ? ud.config.JoystickAnalogueSaturate : ud.config.SplitScreenJoystickAnalogueSaturate[controllerProfile - 1];
}

static int32_t G_GetConfiguredAimWeight(int const controllerProfile)
{
    return controllerProfile == 0 ? ud.config.JoystickAimWeight : ud.config.SplitScreenJoystickAimWeight[controllerProfile - 1];
}

static int32_t G_GetConfiguredViewCentering(int const controllerProfile)
{
    int32_t const viewCentering = controllerProfile == 0 ? ud.config.JoystickViewCentering : ud.config.SplitScreenJoystickViewCentering[controllerProfile - 1];
    return CONFIG_NormalizeControllerViewCentering(viewCentering);
}

static int32_t G_GetConfiguredAimAssist(int const controllerProfile)
{
    return controllerProfile == 0 ? ud.config.JoystickAimAssist : ud.config.SplitScreenJoystickAimAssist[controllerProfile - 1];
}

static float *G_GetMutableConfiguredAnalogSensitivity(int const controllerProfile)
{
    return controllerProfile == 0 ? ud.config.JoystickAnalogueSensitivity : ud.config.SplitScreenJoystickAnalogueSensitivity[controllerProfile - 1];
}

static int32_t *G_GetMutableConfiguredAnalogInvert(int const controllerProfile)
{
    return controllerProfile == 0 ? ud.config.JoystickAnalogueInvert : ud.config.SplitScreenJoystickAnalogueInvert[controllerProfile - 1];
}

static int32_t *G_GetMutableConfiguredViewCentering(int const controllerProfile)
{
    return controllerProfile == 0 ? &ud.config.JoystickViewCentering : &ud.config.SplitScreenJoystickViewCentering[controllerProfile - 1];
}

static bool G_GamepadButtonIndexHeld(gamepadstate_t const &state, int const button)
{
    return (unsigned)button < 32u && G_GamepadButtonHeld(state.buttons, button);
}

static bool G_GamepadButtonIndexPressed(gamepadstate_t const &state, uint32_t const previousButtons, int const button)
{
    return (unsigned)button < 32u && G_GamepadButtonPressed(state.buttons, previousButtons, button);
}

static bool G_GamepadDigitalAxisHeld(gamepadstate_t const &state, int const axis, int const polarity)
{
    if ((unsigned)axis >= GAMEPAD_AXIS_COUNT)
        return false;

    return polarity ? state.axes[axis] > DIGITAL_AXIS_DEADZONE : state.axes[axis] < -DIGITAL_AXIS_DEADZONE;
}

static bool G_GamepadRunTriggerHeld(int const playerNum, gamepadstate_t const &state, int const axis, int const polarity)
{
    if ((unsigned)playerNum >= MAXPLAYERS || (unsigned)axis >= GAMEPAD_AXIS_COUNT)
        return false;

    if (axis != GAMEPAD_AXIS_TRIGGERLEFT && axis != GAMEPAD_AXIS_TRIGGERRIGHT)
        return G_GamepadDigitalAxisHeld(state, axis, polarity);

    int16_t const value = state.axes[axis];

    if (!g_splitScreenRunTriggerBaselineSet[playerNum][axis])
    {
        g_splitScreenRunTriggerBaseline[playerNum][axis] = value;
        g_splitScreenRunTriggerBaselineSet[playerNum][axis] = 1;
        return false;
    }

    int16_t &baseline = g_splitScreenRunTriggerBaseline[playerNum][axis];
    if (polarity ? value < baseline : value > baseline)
        baseline = value;

    return polarity
        ? value > max<int>(RUN_TRIGGER_DEADZONE, baseline + RUN_TRIGGER_DELTA)
        : value < min<int>(-RUN_TRIGGER_DEADZONE, baseline - RUN_TRIGGER_DELTA);
}

static bool G_GamepadDigitalAxisPressed(int const playerNum, gamepadstate_t const &state, int const axis, int const polarity)
{
    return G_GamepadDigitalAxisHeld(state, axis, polarity) && !g_splitScreenPrevAxisActive[playerNum][axis][polarity];
}

static bool G_GamepadFunctionHeld(int const controllerProfile, gamepadstate_t const &state, int const gameFunction)
{
    if ((unsigned)gameFunction >= NUMGAMEFUNCTIONS)
        return false;

    auto const buttonFunctions = G_GetConfiguredButtonFunctions(controllerProfile);
    for (int button = 0; button < MAXJOYBUTTONSANDHATS; ++button)
        if (buttonFunctions[button][0] == gameFunction && G_GamepadButtonIndexHeld(state, button))
            return true;

    auto const digitalFunctions = G_GetConfiguredDigitalFunctions(controllerProfile);
    for (int axis = 0; axis < GAMEPAD_AXIS_COUNT; ++axis)
        for (int polarity = 0; polarity < 2; ++polarity)
            if (digitalFunctions[axis][polarity] == gameFunction && G_GamepadDigitalAxisHeld(state, axis, polarity))
                return true;

    return false;
}

static bool G_GamepadRunHeld(int const playerNum, int const controllerProfile, gamepadstate_t const &state)
{
    auto const buttonFunctions = G_GetConfiguredButtonFunctions(controllerProfile);
    for (int button = 0; button < MAXJOYBUTTONSANDHATS; ++button)
        if (buttonFunctions[button][0] == gamefunc_Run && G_GamepadButtonIndexHeld(state, button))
            return true;

    auto const digitalFunctions = G_GetConfiguredDigitalFunctions(controllerProfile);
    for (int axis = 0; axis < GAMEPAD_AXIS_COUNT; ++axis)
        for (int polarity = 0; polarity < 2; ++polarity)
            if (digitalFunctions[axis][polarity] == gamefunc_Run && G_GamepadRunTriggerHeld(playerNum, state, axis, polarity))
                return true;

    return false;
}

static bool G_GamepadFunctionPressed(int const playerNum, int const controllerProfile, gamepadstate_t const &state, int const gameFunction)
{
    if ((unsigned)gameFunction >= NUMGAMEFUNCTIONS)
        return false;

    auto const buttonFunctions = G_GetConfiguredButtonFunctions(controllerProfile);
    for (int button = 0; button < MAXJOYBUTTONSANDHATS; ++button)
        if (buttonFunctions[button][0] == gameFunction && G_GamepadButtonIndexPressed(state, g_splitScreenPrevButtons[playerNum], button))
            return true;

    auto const digitalFunctions = G_GetConfiguredDigitalFunctions(controllerProfile);
    for (int axis = 0; axis < GAMEPAD_AXIS_COUNT; ++axis)
        for (int polarity = 0; polarity < 2; ++polarity)
            if (digitalFunctions[axis][polarity] == gameFunction && G_GamepadDigitalAxisPressed(playerNum, state, axis, polarity))
                return true;

    return false;
}

static void G_UpdatePreviousGamepadState(int const playerNum, gamepadstate_t const &state)
{
    g_splitScreenPrevButtons[playerNum] = state.buttons;

    for (int axis = 0; axis < GAMEPAD_AXIS_COUNT; ++axis)
    {
        g_splitScreenPrevAxisActive[playerNum][axis][0] = G_GamepadDigitalAxisHeld(state, axis, 0);
        g_splitScreenPrevAxisActive[playerNum][axis][1] = G_GamepadDigitalAxisHeld(state, axis, 1);
    }
}

static int G_FindConfiguredAnalogAxis(int const controllerProfile, int const analogFunction, int const fallbackAxis)
{
    auto const analogAxes = G_GetConfiguredAnalogAxes(controllerProfile);

    for (int axis = 0; axis < GAMEPAD_AXIS_COUNT; ++axis)
        if (analogAxes[axis] == analogFunction)
            return axis;

    return fallbackAxis;
}

static int16_t G_ApplyConfiguredAxisSettings(int const controllerProfile, int const axis, int16_t const value)
{
    if ((unsigned)axis >= GAMEPAD_AXIS_COUNT)
        return 0;

    auto const sensitivity = G_GetConfiguredAnalogSensitivity(controllerProfile);
    auto const invert      = G_GetConfiguredAnalogInvert(controllerProfile);
    auto const dead        = G_GetConfiguredAnalogDead(controllerProfile);
    auto const saturate    = G_GetConfiguredAnalogSaturate(controllerProfile);

    int32_t adjusted = invert[axis] ? -value : value;
    int32_t const sign = adjusted < 0 ? -1 : 1;
    int32_t const magnitude = klabs(adjusted);
    int32_t const deadValue = scale(clamp(dead[axis], 0, 10000), 32767, 10000);
    int32_t const saturateValue = max(deadValue + 1, scale(clamp(saturate[axis], 1, 10000), 32767, 10000));

    if (magnitude <= deadValue)
        return 0;

    adjusted = magnitude >= saturateValue
        ? 32767
        : scale(magnitude - deadValue, 32767, saturateValue - deadValue);

    float const sensitivityScale = sensitivity[axis] > 0.f ? sensitivity[axis] / DEFAULTJOYSTICKANALOGUESENSITIVITY : 1.f;
    adjusted = (int32_t)(adjusted * sensitivityScale);

    return (int16_t)clamp(sign * adjusted, -32767, 32767);
}

static int16_t G_GetConfiguredAnalogValue(int const controllerProfile, gamepadstate_t const &state, int const analogFunction, int const fallbackAxis)
{
    int const axis = G_FindConfiguredAnalogAxis(controllerProfile, analogFunction, fallbackAxis);
    return G_ApplyConfiguredAxisSettings(controllerProfile, axis, state.axes[axis]);
}

static float G_GetPrecisionAimScale(int const controllerProfile, int const analogFunction, int const fallbackAxis, float const precisionSensitivity)
{
    int const axis = G_FindConfiguredAnalogAxis(controllerProfile, analogFunction, fallbackAxis);
    if ((unsigned)axis >= GAMEPAD_AXIS_COUNT)
        return 1.f;

    auto const sensitivity = G_GetConfiguredAnalogSensitivity(controllerProfile);
    float const configuredSensitivity = sensitivity[axis];
    if (configuredSensitivity <= precisionSensitivity)
        return 1.f;

    return precisionSensitivity / configuredSensitivity;
}

static void G_CloseSplitScreenConfigMenu(int const playerNum)
{
    if ((unsigned)playerNum >= MAXPLAYERS)
        return;

    g_splitScreenConfigMenu[playerNum] = { SPLIT_CONFIG_MENU_CLOSED, 0 };
}

static void G_CloseAllSplitScreenConfigMenus(void)
{
    for (int playerNum = 0; playerNum < MAXPLAYERS; ++playerNum)
        G_CloseSplitScreenConfigMenu(playerNum);
}

static int G_FindOptionIndex(int32_t const * const values, int const count, int const value)
{
    for (int i = 0; i < count; ++i)
        if (values[i] == value)
            return i;

    return 0;
}

static int G_WrapMenuIndex(int const value, int const count)
{
    if (count <= 0)
        return 0;

    int wrapped = value % count;
    return wrapped < 0 ? wrapped + count : wrapped;
}

static int G_GetEquipPickupOption(int const weaponSwitch)
{
    return (weaponSwitch & 1) != 0;
}

// Player 1's color, team, auto aim and equip pickups are the game's own settings, the same ones
// Player Setup edits for player 1. Auto run is SplitScreenPlayerAlwaysRun for every player.
static int32_t *G_GetSplitMenuColor(int const playerNum)
{
    return playerNum == myconnectindex ? &ud.color : &ud.config.SplitScreenPlayerColor[G_GetSplitScreenPlayerConfigIndex(playerNum)];
}

static int32_t *G_GetSplitMenuTeam(int const playerNum)
{
    return playerNum == myconnectindex ? &ud.team : &ud.config.SplitScreenPlayerTeam[G_GetSplitScreenPlayerConfigIndex(playerNum)];
}

static int32_t *G_GetSplitMenuAutoAim(int const playerNum)
{
    return playerNum == myconnectindex ? &ud.config.AutoAim : &ud.config.SplitScreenPlayerAutoAim[G_GetSplitScreenPlayerConfigIndex(playerNum)];
}

static int32_t *G_GetSplitMenuWeaponSwitch(int const playerNum)
{
    return playerNum == myconnectindex ? &ud.weaponswitch : &ud.config.SplitScreenPlayerWeaponSwitch[G_GetSplitScreenPlayerConfigIndex(playerNum)];
}

static void G_SetEquipPickupOption(int const playerNum, int const option)
{
    int32_t * const weaponSwitch = G_GetSplitMenuWeaponSwitch(playerNum);
    *weaponSwitch &= ~(1|4);
    if (option)
        *weaponSwitch |= 1;
}

static void G_ApplySplitScreenPlayerSetup(int const playerNum)
{
    if ((unsigned)playerNum >= MAXPLAYERS || g_player[playerNum].ps == nullptr)
        return;

    auto * const ps = g_player[playerNum].ps;
    int const team = G_GetLocalPlayerTeamSetting(playerNum);
    int const color = G_GetLocalPlayerColorSetting(playerNum);
    int const palette = (g_gametypeFlags[ud.coop] & GAMETYPE_TDM) ? G_GetTeamPalette(team) : color;

    Bstrncpyz(g_player[playerNum].user_name, playerNum == myconnectindex ? szPlayerName : ud.config.SplitScreenPlayerName[G_GetSplitScreenPlayerConfigIndex(playerNum)],
              sizeof(g_player[playerNum].user_name));
    g_player[playerNum].pteam = team;
    ps->team = team;
    ps->palookup = g_player[playerNum].pcolor = palette;

    if (sprite[ps->i].picnum == APLAYER && sprite[ps->i].pal != 1)
        sprite[ps->i].pal = g_player[playerNum].pcolor;
}

static void G_SaveSplitScreenPlayerConfig(int const playerNum)
{
    if (playerNum == myconnectindex)
    {
        // The same copies Player Setup keeps for player 1.
        int const index = G_GetSplitScreenPlayerConfigIndex(playerNum);
        ud.config.SplitScreenPlayerAutoAim[index] = ud.config.AutoAim;
        ud.auto_run = ud.config.SplitScreenPlayerAlwaysRun[index] != 0;
    }

    P_ApplyMiscInputSettings(playerNum);
    G_ApplySplitScreenPlayerSetup(playerNum);
    CONFIG_WriteSetup(2);
}

enum split_config_player_entry_t
{
    SPLIT_CONFIG_PLAYER_COLOR,
    SPLIT_CONFIG_PLAYER_TEAM,
    SPLIT_CONFIG_PLAYER_AUTOAIM,
    SPLIT_CONFIG_PLAYER_ALWAYS_RUN,
    SPLIT_CONFIG_PLAYER_EQUIP_PICKUPS,
};

static bool G_ShowSplitScreenPlayerTeamOption(void)
{
    return (g_gametypeFlags[ud.coop] & GAMETYPE_PLAYERSFRIENDLY) == 0;
}

static split_config_player_entry_t G_GetSplitScreenPlayerMenuEntry(int const index)
{
    if (index == 0)
        return SPLIT_CONFIG_PLAYER_COLOR;

    if (G_ShowSplitScreenPlayerTeamOption())
    {
        if (index == 1)
            return SPLIT_CONFIG_PLAYER_TEAM;

        if (index == 2)
            return SPLIT_CONFIG_PLAYER_AUTOAIM;

        return index == 3 ? SPLIT_CONFIG_PLAYER_ALWAYS_RUN : SPLIT_CONFIG_PLAYER_EQUIP_PICKUPS;
    }

    if (index == 1)
        return SPLIT_CONFIG_PLAYER_AUTOAIM;

    return index == 2 ? SPLIT_CONFIG_PLAYER_ALWAYS_RUN : SPLIT_CONFIG_PLAYER_EQUIP_PICKUPS;
}

static int G_GetSplitScreenConfigMenuEntryCount(int const playerNum, split_config_menu_page_t const page)
{
    switch (page)
    {
        case SPLIT_CONFIG_MENU_MAIN:       return playerNum == myconnectindex ? 3 : 4; // player 1 can't disconnect
        case SPLIT_CONFIG_MENU_PLAYER:     return G_ShowSplitScreenPlayerTeamOption() ? 5 : 4;
        case SPLIT_CONFIG_MENU_CONTROLLER: return 5;
        case SPLIT_CONFIG_MENU_DISCONNECT_CONFIRM: return 2;
        default:                           return 0;
    }
}

static void G_SetSplitScreenConfigMenuPage(int const playerNum, split_config_menu_page_t const page)
{
    if ((unsigned)playerNum >= MAXPLAYERS)
        return;

    g_splitScreenConfigMenu[playerNum].page = page;
    g_splitScreenConfigMenu[playerNum].current = 0;
}

static void G_BackOutOfSplitScreenConfigMenu(int const playerNum)
{
    auto &menu = g_splitScreenConfigMenu[playerNum];

    if (menu.page == SPLIT_CONFIG_MENU_MAIN || menu.page == SPLIT_CONFIG_MENU_CLOSED)
        G_CloseSplitScreenConfigMenu(playerNum);
    else
        G_SetSplitScreenConfigMenuPage(playerNum, SPLIT_CONFIG_MENU_MAIN);
}

static void G_ModifySplitScreenConfigMenuEntry(int const playerNum, int const controllerProfile, int const direction)
{
    auto &menu = g_splitScreenConfigMenu[playerNum];
    int const configIndex = G_GetSplitScreenPlayerConfigIndex(playerNum);
    bool saveConfig = true;

    switch (menu.page)
    {
        case SPLIT_CONFIG_MENU_PLAYER:
            switch (G_GetSplitScreenPlayerMenuEntry(menu.current))
            {
                case SPLIT_CONFIG_PLAYER_COLOR:
                {
                    int option = G_FindOptionIndex(s_splitMenuColorValues, ARRAY_SIZE(s_splitMenuColorValues), *G_GetSplitMenuColor(playerNum));
                    option = G_WrapMenuIndex(option + direction, ARRAY_SIZE(s_splitMenuColorValues));
                    *G_GetSplitMenuColor(playerNum) = s_splitMenuColorValues[option];
                    break;
                }
                case SPLIT_CONFIG_PLAYER_TEAM:
                    *G_GetSplitMenuTeam(playerNum) = G_WrapMenuIndex(*G_GetSplitMenuTeam(playerNum) + direction, ARRAY_SIZE(s_splitMenuTeamNames));
                    break;
                case SPLIT_CONFIG_PLAYER_AUTOAIM:
                {
                    int option = G_FindOptionIndex(s_splitMenuAutoAimValues, ARRAY_SIZE(s_splitMenuAutoAimValues), *G_GetSplitMenuAutoAim(playerNum));
                    option = G_WrapMenuIndex(option + direction, ARRAY_SIZE(s_splitMenuAutoAimValues));
                    *G_GetSplitMenuAutoAim(playerNum) = s_splitMenuAutoAimValues[option];
                    break;
                }
                case SPLIT_CONFIG_PLAYER_ALWAYS_RUN:
                    ud.config.SplitScreenPlayerAlwaysRun[configIndex] = !ud.config.SplitScreenPlayerAlwaysRun[configIndex];
                    break;
                case SPLIT_CONFIG_PLAYER_EQUIP_PICKUPS:
                    G_SetEquipPickupOption(playerNum, !G_GetEquipPickupOption(*G_GetSplitMenuWeaponSwitch(playerNum)));
                    break;
                default:
                    saveConfig = false;
                    break;
            }
            break;

        case SPLIT_CONFIG_MENU_CONTROLLER:
            if (menu.current == 0 || menu.current == 1)
            {
                int const axis = menu.current == 0
                    ? G_FindConfiguredAnalogAxis(controllerProfile, analog_turning, CONTROLLER_AXIS_RIGHTX)
                    : G_FindConfiguredAnalogAxis(controllerProfile, analog_lookingupanddown, CONTROLLER_AXIS_RIGHTY);
                auto * const sensitivity = G_GetMutableConfiguredAnalogSensitivity(controllerProfile);
                sensitivity[axis] = clamp(sensitivity[axis] + direction * 0.1f, 1.f, 10.f);
            }
            else if (menu.current == 2)
            {
                int const axis = G_FindConfiguredAnalogAxis(controllerProfile, analog_lookingupanddown, CONTROLLER_AXIS_RIGHTY);
                auto * const invert = G_GetMutableConfiguredAnalogInvert(controllerProfile);
                invert[axis] = !invert[axis];
            }
            else if (menu.current == 3)
            {
                int32_t * const viewCentering = G_GetMutableConfiguredViewCentering(controllerProfile);
                *viewCentering = CONFIG_AdjustControllerViewCentering(*viewCentering, direction);
            }
            else
                saveConfig = false;
            break;

        default:
            saveConfig = false;
            break;
    }

    if (saveConfig)
        G_SaveSplitScreenPlayerConfig(playerNum);
}

static void G_OpenPrimaryPauseMenuFromSplitScreen(int const openerPlayerNum)
{
    auto const primaryPlayer = g_player[myconnectindex].ps;
    if (primaryPlayer == nullptr || (primaryPlayer->gm & MODE_GAME) == 0)
        return;

    G_CloseAllSplitScreenConfigMenus();
    ud.pause_on = 0;
    S_PauseSounds(true);

    Menu_Open(myconnectindex);
    I_LockMenuInputToPlayer(openerPlayerNum, 1000);
    I_ClearAllInput();

    if ((!g_netServer && ud.multimode < 2) && ud.recstat != 2)
        ready2send = 0;

    Menu_Change(MENU_MAIN_INGAME);
    screenpeek = myconnectindex;
    S_MenuSound();
}

static void G_ActivateSplitScreenConfigMenuEntry(int const playerNum, int const controllerProfile)
{
    auto &menu = g_splitScreenConfigMenu[playerNum];

    switch (menu.page)
    {
        case SPLIT_CONFIG_MENU_MAIN:
            if (menu.current == 0)
                G_OpenPrimaryPauseMenuFromSplitScreen(playerNum);
            else if (menu.current == 1)
                G_SetSplitScreenConfigMenuPage(playerNum, SPLIT_CONFIG_MENU_PLAYER);
            else if (menu.current == 2)
                G_SetSplitScreenConfigMenuPage(playerNum, SPLIT_CONFIG_MENU_CONTROLLER);
            else
                G_SetSplitScreenConfigMenuPage(playerNum, SPLIT_CONFIG_MENU_DISCONNECT_CONFIRM);
            break;

        case SPLIT_CONFIG_MENU_PLAYER:
            G_ModifySplitScreenConfigMenuEntry(playerNum, controllerProfile, 1);
            break;

        case SPLIT_CONFIG_MENU_CONTROLLER:
            if (menu.current == 4)
            {
                if (controllerProfile == 0)
                    CONFIG_SetGameControllerDefaults();
                else
                    CONFIG_SetSplitScreenGameControllerDefaults(controllerProfile);

                G_SaveSplitScreenPlayerConfig(playerNum);
            }
            else
                G_ModifySplitScreenConfigMenuEntry(playerNum, controllerProfile, 1);
            break;

        case SPLIT_CONFIG_MENU_DISCONNECT_CONFIRM:
            if (menu.current == 1 && G_DisconnectSplitScreenPlayer(playerNum) == 0)
                G_CloseSplitScreenConfigMenu(playerNum);
            else
                G_SetSplitScreenConfigMenuPage(playerNum, SPLIT_CONFIG_MENU_MAIN);
            break;

        default:
            break;
    }
}

static void G_UpdateSplitScreenConfigMenuFromActions(int const playerNum, int const controllerProfile,
                                                     bool const upPressed, bool const downPressed,
                                                     bool const leftPressed, bool const rightPressed,
                                                     bool const acceptPressed, bool const backPressed)
{
    auto &menu = g_splitScreenConfigMenu[playerNum];
    int const entryCount = G_GetSplitScreenConfigMenuEntryCount(playerNum, menu.page);
    if (entryCount <= 0)
        return;

    bool const canModifyCurrentEntry = (menu.page == SPLIT_CONFIG_MENU_PLAYER)
                                    || (menu.page == SPLIT_CONFIG_MENU_CONTROLLER && menu.current < 4);

    if (upPressed)
    {
        menu.current = G_WrapMenuIndex(menu.current - 1, entryCount);
        G_PlaySplitScreenMenuSound(KICK_HIT);
    }
    if (downPressed)
    {
        menu.current = G_WrapMenuIndex(menu.current + 1, entryCount);
        G_PlaySplitScreenMenuSound(KICK_HIT);
    }
    if (leftPressed && canModifyCurrentEntry)
    {
        G_ModifySplitScreenConfigMenuEntry(playerNum, controllerProfile, -1);
        G_PlaySplitScreenMenuSound(PISTOL_BODYHIT);
    }
    if (rightPressed && canModifyCurrentEntry)
    {
        G_ModifySplitScreenConfigMenuEntry(playerNum, controllerProfile, 1);
        G_PlaySplitScreenMenuSound(PISTOL_BODYHIT);
    }
    if (acceptPressed)
    {
        G_ActivateSplitScreenConfigMenuEntry(playerNum, controllerProfile);
        G_PlaySplitScreenMenuSound(PISTOL_BODYHIT);
    }
    if (backPressed)
    {
        G_BackOutOfSplitScreenConfigMenu(playerNum);
        G_PlaySplitScreenMenuSound(EXITMENUSOUND);
    }
}

static void G_UpdateSplitScreenConfigMenu(int const playerNum, int const controllerProfile, gamepadstate_t const &state)
{
    bool const upPressed = G_GamepadButtonIndexPressed(state, g_splitScreenPrevButtons[playerNum], GP_DPAD_UP)
                        || G_GamepadDigitalAxisPressed(playerNum, state, GAMEPAD_AXIS_LEFTY, 0);
    bool const downPressed = G_GamepadButtonIndexPressed(state, g_splitScreenPrevButtons[playerNum], GP_DPAD_DOWN)
                          || G_GamepadDigitalAxisPressed(playerNum, state, GAMEPAD_AXIS_LEFTY, 1);
    bool const leftPressed = G_GamepadButtonIndexPressed(state, g_splitScreenPrevButtons[playerNum], GP_DPAD_LEFT)
                          || G_GamepadDigitalAxisPressed(playerNum, state, GAMEPAD_AXIS_LEFTX, 0);
    bool const rightPressed = G_GamepadButtonIndexPressed(state, g_splitScreenPrevButtons[playerNum], GP_DPAD_RIGHT)
                           || G_GamepadDigitalAxisPressed(playerNum, state, GAMEPAD_AXIS_LEFTX, 1);
    bool const acceptPressed = G_GamepadButtonIndexPressed(state, g_splitScreenPrevButtons[playerNum], GP_A);
    bool const backPressed = G_GamepadButtonIndexPressed(state, g_splitScreenPrevButtons[playerNum], GP_B);

    G_UpdateSplitScreenConfigMenuFromActions(playerNum, controllerProfile, upPressed, downPressed, leftPressed, rightPressed, acceptPressed, backPressed);
}

static char const *G_GetIndexedName(char const * const * const names, int const count, int const index)
{
    return names[clamp(index, 0, count - 1)];
}

static void G_FormatSplitScreenConfigMenuLine(int const playerNum, int const controllerProfile, char * const buffer, int const bufferSize)
{
    auto const &menu = g_splitScreenConfigMenu[playerNum];
    int const configIndex = G_GetSplitScreenPlayerConfigIndex(playerNum);

    switch (menu.page)
    {
        case SPLIT_CONFIG_MENU_MAIN:
            if (menu.current == 0)
                Bsnprintf(buffer, bufferSize, "Pause Menu");
            else if (menu.current == 1)
                Bsnprintf(buffer, bufferSize, "Player Setup");
            else if (menu.current == 2)
                Bsnprintf(buffer, bufferSize, "Controller");
            else
                Bsnprintf(buffer, bufferSize, "Disconnect player");
            break;

        case SPLIT_CONFIG_MENU_PLAYER:
            switch (G_GetSplitScreenPlayerMenuEntry(menu.current))
            {
                case SPLIT_CONFIG_PLAYER_COLOR:
                {
                    int const option = G_FindOptionIndex(s_splitMenuColorValues, ARRAY_SIZE(s_splitMenuColorValues), *G_GetSplitMenuColor(playerNum));
                    Bsnprintf(buffer, bufferSize, "Color: %s", G_GetIndexedName(s_splitMenuColorNames, ARRAY_SIZE(s_splitMenuColorNames), option));
                    break;
                }
                case SPLIT_CONFIG_PLAYER_TEAM:
                    Bsnprintf(buffer, bufferSize, "Team: %s", G_GetIndexedName(s_splitMenuTeamNames, ARRAY_SIZE(s_splitMenuTeamNames), *G_GetSplitMenuTeam(playerNum)));
                    break;
                case SPLIT_CONFIG_PLAYER_AUTOAIM:
                {
                    int const option = G_FindOptionIndex(s_splitMenuAutoAimValues, ARRAY_SIZE(s_splitMenuAutoAimValues), *G_GetSplitMenuAutoAim(playerNum));
                    Bsnprintf(buffer, bufferSize, "Auto aim: %s", G_GetIndexedName(s_splitMenuAutoAimNames, ARRAY_SIZE(s_splitMenuAutoAimNames), option));
                    break;
                }
                case SPLIT_CONFIG_PLAYER_ALWAYS_RUN:
                    Bsnprintf(buffer, bufferSize, "Auto run: %s", s_splitMenuNoYesNames[ud.config.SplitScreenPlayerAlwaysRun[configIndex] != 0]);
                    break;
                case SPLIT_CONFIG_PLAYER_EQUIP_PICKUPS:
                    Bsnprintf(buffer, bufferSize, "Equip pickups: %s", s_splitMenuEquipPickupNames[G_GetEquipPickupOption(*G_GetSplitMenuWeaponSwitch(playerNum))]);
                    break;
                default:
                    buffer[0] = '\0';
                    break;
            }
            break;

        case SPLIT_CONFIG_MENU_CONTROLLER:
            if (menu.current == 0 || menu.current == 1)
            {
                int const axis = menu.current == 0
                    ? G_FindConfiguredAnalogAxis(controllerProfile, analog_turning, CONTROLLER_AXIS_RIGHTX)
                    : G_FindConfiguredAnalogAxis(controllerProfile, analog_lookingupanddown, CONTROLLER_AXIS_RIGHTY);
                auto const sensitivity = G_GetConfiguredAnalogSensitivity(controllerProfile);
                Bsnprintf(buffer, bufferSize, "%s sens: %.1f", menu.current == 0 ? "Horizontal" : "Vertical", sensitivity[axis]);
            }
            else if (menu.current == 2)
            {
                int const axis = G_FindConfiguredAnalogAxis(controllerProfile, analog_lookingupanddown, CONTROLLER_AXIS_RIGHTY);
                auto const invert = G_GetConfiguredAnalogInvert(controllerProfile);
                Bsnprintf(buffer, bufferSize, "Inverted aiming: %s", s_splitMenuNoYesNames[invert[axis] != 0]);
            }
            else if (menu.current == 3)
                Bsnprintf(buffer, bufferSize, "View centering: %s", CONFIG_GetControllerViewCenteringName(G_GetConfiguredViewCentering(controllerProfile)));
            else if (menu.current == 4)
                Bsnprintf(buffer, bufferSize, "Reset to defaults");
            break;

        case SPLIT_CONFIG_MENU_DISCONNECT_CONFIRM:
            if (menu.current == 0)
                Bsnprintf(buffer, bufferSize, "Cancel");
            else
                Bsnprintf(buffer, bufferSize, "Disconnect player");
            break;

        default:
            buffer[0] = '\0';
            break;
    }
}

static void G_DrawSplitScreenConfigMenuDim(splitscreen_viewport_t const &viewport)
{
    if (viewport.width <= 0 || viewport.height <= 0)
        return;

#ifdef USE_OPENGL
    if (videoGetRenderMode() >= REND_POLYMOST)
    {
        renderDisableFog();
        polymost_useColorOnly(true);
        polymostSet2dView();

        buildgl_setDisabled(GL_ALPHA_TEST);
        buildgl_setDisabled(GL_DEPTH_TEST);
        buildgl_setEnabled(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4ub(0, 0, 0, 192);
        glRecti(viewport.x, viewport.y, viewport.x + viewport.width, viewport.y + viewport.height);
        glColor4ub(255, 255, 255, 255);

        polymost_useColorOnly(false);
        renderEnableFog();
        return;
    }
#endif

    for (int y = viewport.y; y < viewport.y + viewport.height; y += 4)
    {
        for (int offset = 0; offset < 3 && y + offset < viewport.y + viewport.height; ++offset)
            renderDrawLine(viewport.x << 12, (y + offset) << 12, (viewport.x + viewport.width - 1) << 12, (y + offset) << 12, blackcol);
    }
}

static void G_DrawSplitScreenConfigMenuText(int const x, int const y, int32_t const zoom, char const * const text, int const pal,
                                            int const shade, int const flags, int const x1, int const y1, int const x2, int const y2)
{
    int32_t const orientation = (g_textstat | ROTATESPRITE_FULL16 | RS_TOPLEFT) & ~(RS_AUTO | RS_NOCLIP);
    G_ScreenText(MF_Redfont.tilenum, x << 16, y << 16, zoom, 0, 0, text, shade, pal, orientation, 0,
                 MF_Redfont.emptychar.x, MF_Redfont.emptychar.y, MF_Redfont.between.x, MF_Redfont.between.y,
                 MF_Redfont.textflags | flags, x1, y1, x2, y2);
}

static void G_DrawSplitScreenConfigMenuForPlayer(int const viewIndex, int const playerNum)
{
    if ((unsigned)playerNum >= MAXPLAYERS || g_splitScreenConfigMenu[playerNum].page == SPLIT_CONFIG_MENU_CLOSED)
        return;

    splitscreen_viewport_t viewport {};
    if (G_GetSplitScreenViewport(viewIndex, &viewport) != 0 || viewport.width <= 0 || viewport.height <= 0)
        return;

    auto &menu = g_splitScreenConfigMenu[playerNum];
    int const entryCount = G_GetSplitScreenConfigMenuEntryCount(playerNum, menu.page);
    if (entryCount <= 0)
        return;

    // As large as the longest line, "Auto aim: Hitscan only" (232 wide), and the longest page (128 high) allow;
    // the small views of three and four players keep more room around it.
    bool const twoViews = G_GetSplitScreenPlayerCount() == 2;
    int32_t const textScale = max<int32_t>(98304, min<int32_t>(divscale16(viewport.width, twoViews ? 248 : 320),
                                                               divscale16(viewport.height, twoViews ? 136 : 180)));
    int32_t const textZoom = mulscale16(MF_Redfont.zoom, textScale);
    int const lineHeight = max<int>(18, mulscale16(18 << 16, textScale) >> 16);
    int const titleHeight = max<int>(22, mulscale16(22 << 16, textScale) >> 16);
    int boxWidth = min<int>(viewport.width - 12, mulscale16(300 << 16, textScale) >> 16);

    if (boxWidth < 170)
        boxWidth = max<int>(80, viewport.width - 8);

    int const boxHeight = titleHeight + entryCount * lineHeight + 16;
    int const boxX = viewport.x + (viewport.width - boxWidth) / 2;
    int const boxY = max<int>(viewport.y + 6, viewport.y + (viewport.height - boxHeight) / 2);
    int const x1 = viewport.x;
    int const y1 = viewport.y;
    int const x2 = viewport.x + viewport.width - 1;
    int const y2 = viewport.y + viewport.height - 1;
    int const lineX = max<int>(x1 + 4, x1 + (viewport.width - (mulscale16(232 << 16, textScale) >> 16)) / 2);

    G_DrawSplitScreenConfigMenuDim(viewport);

    char title[32];
    Bsnprintf(title, sizeof(title), "PLAYER %d", playerNum + 1);
    G_DrawSplitScreenConfigMenuText(boxX + boxWidth / 2, boxY + 6, textZoom, title, MF_Redfont.pal_selected,
                                    -12, TEXT_XCENTER, x1, y1, x2, y2);

    for (int i = 0; i < entryCount; ++i)
    {
        menu.current = clamp(menu.current, 0, entryCount - 1);
        int const savedCurrent = menu.current;
        menu.current = i;

        char line[96];
        G_FormatSplitScreenConfigMenuLine(playerNum, G_GetControllerProfileForPlayer(playerNum), line, sizeof(line));
        menu.current = savedCurrent;

        bool const selected = i == menu.current;
        int const pal = selected ? MF_Redfont.pal_selected : MF_Redfont.pal_deselected;
        int const shade = selected ? -24 : MF_Redfont.shade_deselected;
        bool const centerEntry = menu.page == SPLIT_CONFIG_MENU_MAIN;
        G_DrawSplitScreenConfigMenuText(centerEntry ? boxX + boxWidth / 2 : lineX,
                                        boxY + titleHeight + 6 + i * lineHeight, textZoom,
                                        line, pal, shade, centerEntry ? TEXT_XCENTER : 0, x1, y1, x2, y2);
    }
}

static void G_DrawMissingInputMessage(int const viewIndex, int const playerNum)
{
    splitscreen_viewport_t viewport {};
    if (!G_CanReassignInput() || !G_SplitScreenPlayerNeedsInput(playerNum) || G_GetSplitScreenViewport(viewIndex, &viewport) != 0)
        return;

    bool const padIsOff = G_GetGamepadIndexForPlayer(playerNum) >= 0;
    bool const keyboardToo = I_KeyboardIsReal() && G_GetSplitScreenKeyboardMousePlayer() < 0;
    char const * const lines[] = { padIsOff ? "Controller disconnected" : "No controller",
                                   keyboardToo ? "Press any key or button" : "Press any button on a controller" };

    int32_t const zoom = min<int32_t>(divscale16(viewport.width, 320), divscale16(viewport.height, 200));
    int y = viewport.y + viewport.height * 5 / 8;
    for (auto const line : lines)
    {
        G_ScreenText(MF_Bluefont.tilenum, (viewport.x + viewport.width / 2) << 16, y << 16, mulscale16(MF_Bluefont.zoom, zoom), 0, 0, line,
                     0, MF_Bluefont.pal, (g_textstat | ROTATESPRITE_FULL16 | RS_TOPLEFT) & ~(RS_AUTO | RS_NOCLIP), 0,
                     MF_Bluefont.emptychar.x, MF_Bluefont.emptychar.y, MF_Bluefont.between.x, MF_Bluefont.between.y,
                     MF_Bluefont.textflags | TEXT_XCENTER, viewport.x, viewport.y, viewport.x + viewport.width - 1, viewport.y + viewport.height - 1);
        y += mulscale16(10, zoom);
    }
}

static int16_t G_ScaleAxisToVelocity(int16_t const value, int const maxValue)
{
    if (!value)
        return 0;

    return clamp(scale(value, maxValue, 32767), -maxValue, maxValue);
}

static fix16_t G_ScaleAxisToAngle(int16_t const value, float const maxRate)
{
    if (!value)
        return 0;

    return fix16_from_float((value / 32767.f) * maxRate);
}

static float G_GetSplitScreenAimFrameScale(int const playerNum)
{
    if ((unsigned)playerNum >= MAXPLAYERS)
        return 1.f;

    uint64_t const now = timerGetNanoTicks();
    uint64_t const tickRate = timerGetNanoTickRate();
    uint64_t elapsedTicks = g_splitScreenAimLastTicks[playerNum] ? now - g_splitScreenAimLastTicks[playerNum] : tickRate / (uint64_t)AIM_REFERENCE_FPS;
    g_splitScreenAimLastTicks[playerNum] = now;

    if (tickRate == 0)
        return 1.f;

    double const elapsedSeconds = (double)elapsedTicks / (double)tickRate;
    return (float)min<double>(elapsedSeconds * AIM_REFERENCE_FPS, 3.0);
}

static void G_ApplyConfiguredAimWeight(int const controllerProfile, input_t &input)
{
    int const aimWeight = G_GetConfiguredAimWeight(controllerProfile);
    if (!aimWeight)
        return;

    int32_t const absyaw = klabs(input.q16avel);
    int32_t const abspitch = klabs(input.q16horz);
    int const aimWeightDivisor = max(1, 8 - aimWeight);

    if (absyaw > abspitch)
    {
        fix16_t const adjustment = (fix16_t)tabledivide32_noinline(absyaw - abspitch, aimWeightDivisor);
        if (input.q16horz > 0)
            input.q16horz = fix16_max(0, input.q16horz - adjustment);
        else if (input.q16horz < 0)
            input.q16horz = fix16_min(0, input.q16horz + adjustment);
    }
    else if (abspitch > absyaw)
    {
        fix16_t const adjustment = (fix16_t)tabledivide32_noinline(abspitch - absyaw, aimWeightDivisor);
        if (input.q16avel > 0)
            input.q16avel = fix16_max(0, input.q16avel - adjustment);
        else if (input.q16avel < 0)
            input.q16avel = fix16_min(0, input.q16avel + adjustment);
    }
}

static void G_ClearSplitScreenPadInput(int const playerNum)
{
    if ((unsigned)playerNum >= MAXPLAYERS)
        return;

    g_splitScreenLocalInputs[playerNum] = {};
    g_splitScreenPrevButtons[playerNum] = 0;
    memset(g_splitScreenPrevAxisActive[playerNum], 0, sizeof(g_splitScreenPrevAxisActive[playerNum]));
    memset(g_splitScreenRunTriggerBaselineSet[playerNum], 0, sizeof(g_splitScreenRunTriggerBaselineSet[playerNum]));
    g_splitScreenPadConnected[playerNum] = 0;
    g_splitScreenWeaponQueuedDir[playerNum] = 0;
    memset(g_splitScreenWeaponHeld[playerNum], 0, sizeof(g_splitScreenWeaponHeld[playerNum]));
    g_splitScreenAimLastTicks[playerNum] = 0;
}

static void G_UpdateSplitScreenWeaponHeldState(int const playerNum, int const controllerProfile, gamepadstate_t const &state)
{
    if ((unsigned)playerNum >= MAXPLAYERS)
        return;

    g_splitScreenWeaponHeld[playerNum][0] = G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Previous_Weapon);
    g_splitScreenWeaponHeld[playerNum][1] = G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Next_Weapon);
}

static void G_FreezeSplitScreenPadInput(int const playerNum, gamepadstate_t const &state)
{
    if ((unsigned)playerNum >= MAXPLAYERS)
        return;

    g_splitScreenLocalInputs[playerNum] = {};
    g_splitScreenPadConnected[playerNum] = 0;
    g_splitScreenWeaponQueuedDir[playerNum] = 0;
    g_splitScreenAimLastTicks[playerNum] = 0;

    if (state.connected)
    {
        G_UpdateSplitScreenWeaponHeldState(playerNum, G_GetControllerProfileForPlayer(playerNum), state);
        G_UpdatePreviousGamepadState(playerNum, state);
    }
    else
    {
        memset(g_splitScreenWeaponHeld[playerNum], 0, sizeof(g_splitScreenWeaponHeld[playerNum]));
        g_splitScreenPrevButtons[playerNum] = 0;
        memset(g_splitScreenPrevAxisActive[playerNum], 0, sizeof(g_splitScreenPrevAxisActive[playerNum]));
    }
}

// Buttons that did something else (joined, skipped a cutscene) do nothing in play until they are pressed again.
static void G_RemoveIgnoredButtons(int const playerNum, gamepadstate_t &state)
{
    uint32_t &ignored = g_splitScreenIgnoredButtons[playerNum];

    for (int axis : { GAMEPAD_AXIS_TRIGGERLEFT, GAMEPAD_AXIS_TRIGGERRIGHT })
    {
        uint32_t const trigger = axis == GAMEPAD_AXIS_TRIGGERLEFT ? GAMEPADSTATE_TRIGGERLEFT : GAMEPADSTATE_TRIGGERRIGHT;
        if (state.axes[axis] < DIGITAL_AXIS_DEADZONE)
            ignored &= ~trigger;
        else if (ignored & trigger)
            state.axes[axis] = 0;
    }

    ignored &= state.buttons | GAMEPADSTATE_TRIGGERLEFT | GAMEPADSTATE_TRIGGERRIGHT;
    state.buttons &= ~ignored;
}

static void G_PauseGame(bool const pause)
{
    ud.pause_on = pause;
    if (pause || ud.config.MusicToggle)
        S_PauseMusic(pause);
    S_PauseSounds(pause);
    pub = pus = NUMPAGES;
}

// When a player's controller goes off the game waits until that player has an input again. START, the Pause key or the
// pause menu go on without it. On a console it also waits while the system's own guide is open and has the controllers.
static void G_UpdateMissingInputPause(void)
{
    uint32_t const playerMask = G_GetActiveSplitScreenPlayerMask();
    uint32_t playersWithInput = 0;
    for (int playerNum = 0; playerNum < MAX_LOCAL_PLAYERS; ++playerNum)
        if ((playerMask & (1u << playerNum)) && !G_SplitScreenPlayerNeedsInput(playerNum))
            playersWithInput |= 1u << playerNum;

    bool const inputLost = (g_playersWithInput & playerMask & ~playersWithInput) != 0 || (I_ConsoleInputRules() && !appactive);

    if (g_missingInputPause)
    {
        if (ud.pause_on && inputLost)
            return;
        if (ud.pause_on)
            G_PauseGame(false);
        g_missingInputPause = false;
    }
    else if (ud.pause_on)
        return;
    else if (inputLost)
    {
        g_missingInputPause = true;
        G_PauseGame(true);
        return;
    }

    g_playersWithInput = playersWithInput;
}

// The view still settles (after the start, a landing, a kick) while the player's pad is off or their own menu is open.
static void G_UpdateViewWithoutInput(int const playerNum)
{
    if (ud.recstat || ud.pause_on)
        return;

    input_t input {};
    P_UpdateAngles(playerNum, input);
}

// The buttons that are not part of a player's input. Those for the whole game go through G_HandleLocalKeys, as keys do.
static void G_HandlePadHotkeys(int const playerNum, int const controllerProfile, gamepadstate_t const &state)
{
    auto * const pPlayer = g_player[playerNum].ps;

    if (G_GamepadFunctionPressed(playerNum, controllerProfile, state, gamefunc_Map))
    {
        G_ToggleAutomap(playerNum);
        g_restorePalette = 1;
        G_UpdateScreenArea();
    }

    if (G_GamepadFunctionPressed(playerNum, controllerProfile, state, gamefunc_Third_Person_View))
    {
        pPlayer->over_shoulder_on = !pPlayer->over_shoulder_on;
        if (playerNum == myconnectindex)
        {
            CAMERADIST  = 0;
            CAMERACLOCK = (int32_t)totalclock;
        }
        P_DoQuote(QUOTE_VIEW_MODE_OFF + pPlayer->over_shoulder_on, pPlayer);
    }

    if (G_GamepadFunctionPressed(playerNum, controllerProfile, state, gamefunc_AutoRun))
    {
        int32_t const alwaysRun = !G_GetLocalPlayerAlwaysRunSetting(playerNum);
        ud.config.SplitScreenPlayerAlwaysRun[G_GetSplitScreenPlayerConfigIndex(playerNum)] = alwaysRun;
        if (playerNum == myconnectindex)
            ud.auto_run = alwaysRun;
        P_DoQuote(QUOTE_RUN_MODE_OFF + alwaysRun, pPlayer);
    }

    for (int const gameFunction : { gamefunc_Show_Opponents_Weapon, gamefunc_Toggle_Crosshair, gamefunc_Quick_Save, gamefunc_Quick_Load })
        if (G_GamepadFunctionPressed(playerNum, controllerProfile, state, gameFunction))
            CONTROL_ButtonState |= UINT64_C(1) << gameFunction;
}

static bool G_UpdatePadCrouching(int const playerNum, int const controllerProfile, gamepadstate_t const &state)
{
    auto * const pPlayer = g_player[playerNum].ps;
    if (pPlayer->cheat_phase > 0)
        return false;

    // KEEPINSYNC P_GetInput
    bool const crouchHeld  = G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Crouch);
    int const  sectorLotag = pPlayer->cursectnum != -1 ? sector[pPlayer->cursectnum].lotag : 0;
    bool const crouchable  = sectorLotag != 2 && (sectorLotag != 1 || pPlayer->spritebridge) && !pPlayer->jetpack_on;

    if (G_GamepadFunctionPressed(playerNum, controllerProfile, state, gamefunc_Toggle_Crouch))
        pPlayer->crouch_toggle = !pPlayer->crouch_toggle && crouchable;

    if (crouchHeld || G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Jump) || pPlayer->jetpack_on || (!crouchable && pPlayer->on_ground))
        pPlayer->crouch_toggle = 0;

    return crouchHeld || pPlayer->crouch_toggle || (!crouchable && G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Toggle_Crouch));
}

static void G_BuildSplitScreenPadInput(int const playerNum, int const controllerProfile, gamepadstate_t const &state)
{
    auto *const pPlayer = g_player[playerNum].ps;
    if (pPlayer == nullptr)
    {
        G_ClearSplitScreenPadInput(playerNum);
        return;
    }

    auto &input = g_splitScreenLocalInputs[playerNum];
    // Frames come more often than tics: what was pressed or turned since the last tic must not get lost.
    uint32_t const oldBits = input.bits, oldExtBits = input.extbits;
    fix16_t const oldAvel = input.q16avel, oldHorz = input.q16horz;
    input       = {};
    g_splitScreenPadConnected[playerNum] = 0;

    if (!state.connected)
    {
        G_CloseSplitScreenConfigMenu(playerNum);
        G_ClearSplitScreenPadInput(playerNum);
        return;
    }

    g_splitScreenPadConnected[playerNum] = 1;

    bool const pauseEdgePressed = G_GamepadButtonPressed(state.buttons, g_splitScreenPrevButtons[playerNum], GP_START);
    // Player 1 included: their simplified menu's Pause Menu entry opens the full pause menu.
    if (G_HaveSplitScreen())
    {
        if (pauseEdgePressed && g_missingInputPause)
        {
            G_PauseGame(false);
            G_FreezeSplitScreenPadInput(playerNum, state);
            return;
        }

        if (pauseEdgePressed)
        {
            if (g_splitScreenConfigMenu[playerNum].page == SPLIT_CONFIG_MENU_CLOSED)
            {
                G_SetSplitScreenConfigMenuPage(playerNum, SPLIT_CONFIG_MENU_MAIN);
                G_PlaySplitScreenMenuSound(PISTOL_BODYHIT);
            }
            else
            {
                G_CloseSplitScreenConfigMenu(playerNum);
                G_PlaySplitScreenMenuSound(EXITMENUSOUND);
            }

            G_FreezeSplitScreenPadInput(playerNum, state);
            return;
        }

        if (g_splitScreenConfigMenu[playerNum].page != SPLIT_CONFIG_MENU_CLOSED)
        {
            G_UpdateSplitScreenConfigMenu(playerNum, controllerProfile, state);
            G_FreezeSplitScreenPadInput(playerNum, state);
            G_UpdateViewWithoutInput(playerNum);
            return;
        }
    }

    if ((pPlayer->gm & (MODE_MENU | MODE_TYPE)) != 0 || ud.pause_on)
    {
        G_UpdateSplitScreenWeaponHeldState(playerNum, controllerProfile, state);
        G_UpdatePreviousGamepadState(playerNum, state);
        g_splitScreenWeaponQueuedDir[playerNum] = 0;
        g_splitScreenAimLastTicks[playerNum] = 0;
        g_player[playerNum].lastViewUpdate = 0;
        return;
    }

    G_HandlePadHotkeys(playerNum, controllerProfile, state);

    bool const fireHeld       = G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Fire);
    bool const altFireHeld    = G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Alt_Fire);
    bool const firePressed    = G_GamepadFunctionPressed(playerNum, controllerProfile, state, gamefunc_Fire);
    bool const altFirePress   = G_GamepadFunctionPressed(playerNum, controllerProfile, state, gamefunc_Alt_Fire);
    bool const nextWeaponHeld = G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Next_Weapon);
    bool const prevWeaponHeld = G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Previous_Weapon);
    bool const nextWeaponPressed = nextWeaponHeld && !g_splitScreenWeaponHeld[playerNum][1];
    bool const prevWeaponPressed = prevWeaponHeld && !g_splitScreenWeaponHeld[playerNum][0];
    g_splitScreenWeaponHeld[playerNum][1] = nextWeaponHeld;
    g_splitScreenWeaponHeld[playerNum][0] = prevWeaponHeld;

    int8_t const weaponCycleDirection = nextWeaponPressed == prevWeaponPressed ? 0 : (nextWeaponPressed ? 1 : -1);
    if (weaponCycleDirection != 0 && g_splitScreenWeaponQueuedDir[playerNum] == 0)
        g_splitScreenWeaponQueuedDir[playerNum] = weaponCycleDirection;

    bool const nextWeapon = g_splitScreenWeaponQueuedDir[playerNum] > 0;
    bool const prevWeapon = g_splitScreenWeaponQueuedDir[playerNum] < 0;
    bool const dpadSelect = G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Dpad_Select);
    bool const dpadAiming = G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Dpad_Aiming);

    bool const alwaysRun = G_GetLocalPlayerAlwaysRunSetting(playerNum) != 0;
    bool const runHeld = G_GamepadRunHeld(playerNum, controllerProfile, state);
    bool const precisionAim = alwaysRun && runHeld;
    bool const playerRunning = alwaysRun ? (ud.runkey_mode ? true : !runHeld) : runHeld;
    int const moveLimit = playerRunning ? RUNKEYMOVE : WALKKEYMOVE;
    float const aimScaleX = precisionAim ? G_GetPrecisionAimScale(controllerProfile, analog_turning, GAMEPAD_AXIS_RIGHTX, PRECISION_AIM_SENS_X) : 1.f;
    float const aimScaleY = precisionAim ? G_GetPrecisionAimScale(controllerProfile, analog_lookingupanddown, GAMEPAD_AXIS_RIGHTY, PRECISION_AIM_SENS_Y) : 1.f;
    float const aimFrameScale = G_GetSplitScreenAimFrameScale(playerNum);

    input.fvel    = (int16_t)-G_ScaleAxisToVelocity(G_GetConfiguredAnalogValue(controllerProfile, state, analog_moving, GAMEPAD_AXIS_LEFTY), moveLimit);
    input.svel    = (int16_t)-G_ScaleAxisToVelocity(G_GetConfiguredAnalogValue(controllerProfile, state, analog_strafing, GAMEPAD_AXIS_LEFTX), moveLimit);
    input.q16avel = G_ScaleAxisToAngle(G_GetConfiguredAnalogValue(controllerProfile, state, analog_turning, GAMEPAD_AXIS_RIGHTX), TURN_RATE * aimScaleX * aimFrameScale);
    input.q16horz = -G_ScaleAxisToAngle(G_GetConfiguredAnalogValue(controllerProfile, state, analog_lookingupanddown, GAMEPAD_AXIS_RIGHTY), LOOK_RATE * aimScaleY * aimFrameScale);
    G_ApplyConfiguredAimWeight(controllerProfile, input);

    input.bits |= (1u << SK_AIMMODE);
    input.bits |= ((uint32_t)playerRunning << SK_RUN);
    input.bits |= ((uint32_t)G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Jump) << SK_JUMP);
    input.bits |= ((uint32_t)G_UpdatePadCrouching(playerNum, controllerProfile, state) << SK_CROUCH);
    input.bits |= ((uint32_t)G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Open) << SK_OPEN);
    input.bits |= ((uint32_t)G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Quick_Kick) << SK_QUICK_KICK);
    input.bits |= ((uint32_t)G_GamepadFunctionPressed(playerNum, controllerProfile, state, gamefunc_Center_View) << SK_CENTER_VIEW);
    input.bits |= ((uint32_t)G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Inventory) << SK_INVENTORY);
    input.bits |= ((uint32_t)G_GamepadFunctionHeld(controllerProfile, state, gamefunc_MedKit) << SK_MEDKIT);
    input.bits |= ((uint32_t)G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Holster_Weapon) << SK_HOLSTER);
    input.bits |= ((uint32_t)G_GamepadFunctionHeld(controllerProfile, state, gamefunc_NightVision) << SK_NIGHTVISION);
    input.bits |= ((uint32_t)G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Steroids) << SK_STEROIDS);
    input.bits |= ((uint32_t)G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Holo_Duke) << SK_HOLODUKE);
    input.bits |= ((uint32_t)G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Jetpack) << SK_JETPACK);
    input.bits |= ((uint32_t)G_GamepadFunctionHeld(controllerProfile, state, gamefunc_TurnAround) << SK_TURNAROUND);
    input.bits |= ((uint32_t)(G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Inventory_Left)
                           || (dpadSelect && (input.svel > 0 || input.q16avel < 0))) << SK_INV_LEFT);
    input.bits |= ((uint32_t)(G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Inventory_Right)
                           || (dpadSelect && (input.svel < 0 || input.q16avel > 0))) << SK_INV_RIGHT);
    input.bits |= ((uint32_t)(G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Aim_Up)
                           || (dpadAiming && input.fvel > 0)) << SK_AIM_UP);
    input.bits |= ((uint32_t)(G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Aim_Down)
                           || (dpadAiming && input.fvel < 0)) << SK_AIM_DOWN);
    input.bits |= ((uint32_t)G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Look_Left) << SK_LOOK_LEFT);
    input.bits |= ((uint32_t)G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Look_Right) << SK_LOOK_RIGHT);
    input.bits |= ((uint32_t)G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Look_Up) << SK_LOOK_UP);
    input.bits |= ((uint32_t)G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Look_Down) << SK_LOOK_DOWN);
    input.bits |= ((uint32_t)g_gameQuit << SK_GAMEQUIT);

    int weaponSelection = 0;
    for (int gameFunction = gamefunc_Weapon_10; gameFunction >= gamefunc_Weapon_1; --gameFunction)
    {
        if (G_GamepadFunctionHeld(controllerProfile, state, gameFunction))
        {
            weaponSelection = gameFunction - (gamefunc_Weapon_1 - 1);
            break;
        }
    }

    if (G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Last_Weapon))
        weaponSelection = 14;
    else if (G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Alt_Weapon))
        weaponSelection = 13;
    else if (nextWeapon || (dpadSelect && input.fvel > 0))
        weaponSelection = 12;
    else if (prevWeapon || (dpadSelect && input.fvel < 0))
        weaponSelection = 11;

    if (weaponSelection)
        input.bits |= ((uint32_t)weaponSelection << SK_WEAPON_BITS);

    if (dpadSelect)
    {
        input.fvel = 0;
        input.svel = 0;
        input.q16avel = 0;
    }
    else if (dpadAiming)
        input.fvel = 0;

    bool const semiautoWeapon = (PWEAPON(playerNum, pPlayer->curr_weapon, Flags) & WEAPON_SEMIAUTO) != 0;
    bool const fireActive     = semiautoWeapon ? firePressed : fireHeld;
    bool const altFireActive  = semiautoWeapon ? altFirePress : altFireHeld;

    input.bits |= ((uint32_t)fireActive << SK_FIRE);
    input.extbits |= ((uint32_t)altFireActive << EK_ALT_FIRE);

    input.extbits |= ((uint32_t)(G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Move_Forward) || input.fvel > 0) << EK_MOVE_FORWARD);
    input.extbits |= ((uint32_t)(G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Move_Backward) || input.fvel < 0) << EK_MOVE_BACKWARD);
    input.extbits |= ((uint32_t)(G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Strafe_Left) || input.svel > 0) << EK_STRAFE_LEFT);
    input.extbits |= ((uint32_t)(G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Strafe_Right) || input.svel < 0) << EK_STRAFE_RIGHT);
    input.extbits |= ((uint32_t)(G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Turn_Left) || input.q16avel < 0) << EK_TURN_LEFT);
    input.extbits |= ((uint32_t)(G_GamepadFunctionHeld(controllerProfile, state, gamefunc_Turn_Right) || input.q16avel > 0) << EK_TURN_RIGHT);
    input.extbits |= ((uint32_t)(G_GetConfiguredViewCentering(controllerProfile) != 0 && !precisionAim) << EK_GAMEPAD_CENTERING);
    input.extbits |= ((uint32_t)(G_GetConfiguredAimAssist(controllerProfile) != 0) << EK_GAMEPAD_AIM_ASSIST);
    input.extbits |= ((uint32_t)precisionAim << EK_GAMEPAD_PRECISION_AIM);

    input.bits |= (input.bits & SK_WEAPON_MASK) ? oldBits & ~SK_WEAPON_MASK : oldBits;
    input.extbits |= oldExtBits;

    if (!ud.recstat)
        P_UpdateAngles(playerNum, input);

    input.q16avel = fix16_sadd(input.q16avel, oldAvel);
    input.q16horz = fix16_sadd(input.q16horz, oldHorz);

    G_UpdatePreviousGamepadState(playerNum, state);
}

// A player without an input can get one in every game.
static bool G_CanReassignInput(void)
{
    auto const primaryPlayer = g_player[myconnectindex].ps;
    return !g_netServer && !g_netClient && ud.recstat != 2 && primaryPlayer != nullptr
        && (primaryPlayer->gm & (MODE_GAME | MODE_MENU | MODE_TYPE | MODE_EOL)) == MODE_GAME;
}

static bool G_CanJoinCurrentGame(void)
{
    return !ud.pause_on && G_GetSplitScreenPlayerCount() < MAX_LOCAL_PLAYERS;
}

// Any button: the player who played with this pad before it went off, or one who has no input.
static int G_GetPlayerForFreeGamepad(int const gamepadIndex)
{
    int const awaitingPlayer = G_GetPlayerAwaitingPad(SPLITSCREEN_INPUT_GAMEPAD1 + gamepadIndex);
    return awaitingPlayer >= 0 ? awaitingPlayer : G_GetPlayerWhoNeedsInput();
}

// START: the player who had this pad, or the first one not in the game.
static int G_GetJoiningPlayer(int const gamepadIndex)
{
    int const savedOwner = G_GetSavedSplitScreenInputOwner(SPLITSCREEN_INPUT_GAMEPAD1 + gamepadIndex);
    if (savedOwner > 0 && !G_IsSplitScreenPlayerActive(savedOwner))
        return savedOwner;

    for (int playerNum = 1; playerNum < MAX_LOCAL_PLAYERS; ++playerNum)
        if (!G_IsSplitScreenPlayerActive(playerNum))
            return playerNum;

    return -1;
}

static void G_UpdateSplitScreenJoinInputs(void)
{
    if (!G_CanReassignInput())
        return;

    int const keyPress = (osd->flags & OSD_DRAW) ? 0 : I_GetNewKeyPress();
    if (keyPress != 0 && keyPress != sc_Escape && keyPress != sc_Pause && G_GetSplitScreenKeyboardMousePlayer() < 0)
    {
        int const playerWithoutInput = G_GetPlayerWhoNeedsInput();
        int const savedOwner = G_GetSavedSplitScreenInputOwner(SPLITSCREEN_INPUT_KEYBOARD_MOUSE);
        bool const joins = keyPress == sc_Enter || keyPress == sc_kpad_Enter || keyPress == sc_Space;

        if (playerWithoutInput >= 0)
        {
            // Only for now: the player's own pad still is the saved one.
            G_LendKeyboardToPlayer(playerWithoutInput);
            I_ClearAllInput();
            G_PlaySplitScreenMenuSound(PISTOL_BODYHIT);
        }
        else if (joins && savedOwner > 0 && G_CanJoinCurrentGame() && G_AddSplitScreenPlayer(savedOwner) >= 0)
        {
            G_CloseSplitScreenConfigMenu(savedOwner);
            I_ClearAllInput();
            G_PlaySplitScreenMenuSound(PISTOL_BODYHIT);
        }
    }

    // One pad may be listed twice (Steam): a press that also comes from a player's pad is not somebody else's.
    uint32_t usedButtons = 0;
    for (int gamepadIndex = 0; gamepadIndex < MAX_LOCAL_GAMEPADS; ++gamepadIndex)
        if (G_GetPlayerForGamepadIndex(gamepadIndex) >= 0)
            usedButtons |= I_GetNewGamepadButtons(gamepadIndex);

    for (int gamepadIndex = 0; gamepadIndex < MAX_LOCAL_GAMEPADS; ++gamepadIndex)
    {
        uint32_t const pressed = I_GetNewGamepadButtons(gamepadIndex) & ~usedButtons;
        if (pressed == 0 || G_GetPlayerForGamepadIndex(gamepadIndex) >= 0)
            continue;

        int playerNum = G_GetPlayerForFreeGamepad(gamepadIndex);
        bool const joins = playerNum < 0 && (pressed & (1u << GP_START)) != 0 && G_CanJoinCurrentGame();
        if (joins)
            playerNum = G_GetJoiningPlayer(gamepadIndex);
        if (playerNum < 0)
            continue;

        usedButtons |= pressed;
        G_ChooseSplitScreenInput(playerNum, SPLITSCREEN_INPUT_GAMEPAD1 + gamepadIndex, joins ? "joins" : "pressed a button");
        if (joins && G_AddSplitScreenPlayer(playerNum) < 0)
            continue;

        gamepadstate_t state {};
        joyGetGamepadState(gamepadIndex, &state);
        G_CloseSplitScreenConfigMenu(playerNum);
        G_ClearSplitScreenPadInput(playerNum);
        G_FreezeSplitScreenPadInput(playerNum, state);
        g_splitScreenIgnoredButtons[playerNum] = UINT32_MAX;
        I_ClearAllInput();
        G_PlaySplitScreenMenuSound(PISTOL_BODYHIT);
    }
}

} // namespace

int32_t G_PlayerHoldsPadFunction(int32_t const playerNum, int32_t const gameFunction)
{
    int const gamepadIndex = G_GetGamepadIndexForPlayer(playerNum);
    gamepadstate_t state {};

    return (unsigned)gamepadIndex < MAX_LOCAL_GAMEPADS && joyGetGamepadState(gamepadIndex, &state) == 0 && state.connected
        && G_GamepadFunctionHeld(G_GetControllerProfileForPlayer(playerNum), state, gameFunction);
}

int32_t G_PlayerHasKeyboard(int32_t const playerNum)
{
    return G_SplitScreenInputHasKeyboardMouse(G_GetSplitScreenPlayerInput(playerNum));
}

void G_GetPlayerButtonName(int32_t const playerNum, int32_t const gameFunction, char * const name, int32_t const size)
{
    static char const * const buttonNames[] = { "A", "B", "X", "Y", "BACK", "GUIDE", "START", "L3", "R3", "LB", "RB",
                                                "D-PAD UP", "D-PAD DOWN", "D-PAD LEFT", "D-PAD RIGHT" };  // GP_*
    char const *found = nullptr;

    if (G_PlayerHasKeyboard(playerNum))
    {
        for (int const key : ud.config.KeyboardKeys[gameFunction])
            if (found == nullptr && key != 0 && key != 0xff)
                found = KB_ScanCodeToString(key);
    }
    else
    {
        int const profile = G_GetControllerProfileForPlayer(playerNum);

        auto const buttonFunctions = G_GetConfiguredButtonFunctions(profile);
        for (int button = 0; button < ARRAY_SSIZE(buttonNames); ++button)
            if (found == nullptr && buttonFunctions[button][0] == gameFunction)
                found = buttonNames[button];

        auto const digitalFunctions = G_GetConfiguredDigitalFunctions(profile);
        if (found == nullptr && digitalFunctions[GAMEPAD_AXIS_TRIGGERRIGHT][1] == gameFunction)
            found = "RT";
        if (found == nullptr && digitalFunctions[GAMEPAD_AXIS_TRIGGERLEFT][1] == gameFunction)
            found = "LT";
    }

    Bstrncpyz(name, found != nullptr && found[0] != '\0' ? found : gamefunctions[gameFunction], size);
    Bstrupr(name);
}

void G_SplitScreenIgnoreHeldButtons(void)
{
    for (auto &ignored : g_splitScreenIgnoredButtons)
        ignored = UINT32_MAX;
}

int32_t G_SplitScreenStartOpensPlayerMenu(void)
{
    auto const primaryPlayer = g_player[myconnectindex].ps;
    // Not during a cutscene: Anim_Play runs its own loop, where START must still skip it.
    return G_HaveSplitScreen() && G_GetGamepadIndexForPlayer(myconnectindex) >= 0 && primaryPlayer != nullptr
        && g_animPtr == nullptr
        && (primaryPlayer->gm & (MODE_GAME | MODE_MENU | MODE_TYPE | MODE_EOL)) == MODE_GAME;
}

int32_t G_GetSplitScreenConfigMenu(int32_t const playerNum, int32_t * const entry, char * const text, int32_t const textSize)
{
    auto const &menu = g_splitScreenConfigMenu[playerNum];

    *entry = menu.current;
    if (textSize > 0)
    {
        text[0] = '\0';
        if (menu.page != SPLIT_CONFIG_MENU_CLOSED)
            G_FormatSplitScreenConfigMenuLine(playerNum, G_GetControllerProfileForPlayer(playerNum), text, textSize);
    }
    return menu.page;
}

void G_DrawSplitScreenConfigMenus(void)
{
    auto const primaryPlayer = g_player[myconnectindex].ps;
    if (primaryPlayer != nullptr && (primaryPlayer->gm & (MODE_MENU | MODE_TYPE)) != 0)
        return;

    int const playerCount = min<int32_t>(G_GetSplitScreenPlayerCount(), MAX_LOCAL_PLAYERS);
    for (int viewIndex = 0; viewIndex < playerCount; ++viewIndex)
    {
        G_DrawSplitScreenConfigMenuForPlayer(viewIndex, G_GetSplitScreenPlayer(viewIndex));
        G_DrawMissingInputMessage(viewIndex, G_GetSplitScreenPlayer(viewIndex));
    }

    videoSetViewableArea(0, 0, xdim - 1, ydim - 1);
}

// Survival: the button that ends the break between waves early (R3, or Enter on the keyboard).
static void G_UpdateSurvivalSkipButtons(void)
{
    for (int viewIndex = 0, playerCount = G_GetSplitScreenPlayerCount(); viewIndex < playerCount; ++viewIndex)
    {
        int const playerNum = G_GetSplitScreenPlayer(viewIndex);
        gamepadstate_t state {};
        int const gamepadIndex = G_GetGamepadIndexForPlayer(playerNum);
        bool held = G_SplitScreenInputHasKeyboardMouse(G_GetSplitScreenPlayerInput(playerNum))
                    && (KB_KeyPressed(sc_Enter) || KB_KeyPressed(sc_kpad_Enter));

        if ((unsigned)gamepadIndex < MAX_LOCAL_GAMEPADS && joyGetGamepadState(gamepadIndex, &state) == 0 && state.connected)
            held = held || G_GamepadButtonHeld(state.buttons, GP_RIGHTSTICK);

        Survival_SkipRestButton(playerNum, held);
    }
}

void G_UpdateSplitScreenLocalInputs(void)
{
    I_PollInputDevices();

    if (g_survivalMode)
        G_UpdateSurvivalSkipButtons();

    // Back to one player (someone disconnected): close player 1's simplified menu, or it
    // would come back, freezing player 1, when someone joins again.
    if (!G_HaveSplitScreen())
        G_CloseAllSplitScreenConfigMenus();

    G_UpdateSplitScreenJoinInputs();
    if (G_CanReassignInput())
        G_UpdateMissingInputPause();

    if (!G_HasNativeSplitScreenGamepads())
    {
        G_CloseAllSplitScreenConfigMenus();

        for (int playerNum = 0; playerNum < MAX_LOCAL_PLAYERS; ++playerNum)
            G_ClearSplitScreenPadInput(playerNum);

        return;
    }

    for (int playerNum = MAX_LOCAL_PLAYERS; playerNum < MAXPLAYERS; ++playerNum)
        g_splitScreenLocalInputs[playerNum] = {};

    int const playerCount = min<int32_t>(G_GetSplitScreenPlayerCount(), MAX_LOCAL_PLAYERS);

    auto const primaryPlayer = g_player[myconnectindex].ps;
    if (primaryPlayer != nullptr && (primaryPlayer->gm & (MODE_MENU | MODE_TYPE)) != 0)
    {
        G_CloseAllSplitScreenConfigMenus();

        for (int viewIndex = 0; viewIndex < playerCount; ++viewIndex)
        {
            int const playerNum = G_GetSplitScreenPlayer(viewIndex);
            if ((unsigned)playerNum >= MAXPLAYERS)
                continue;

            if (G_GetSplitScreenPlayerInput(playerNum) == SPLITSCREEN_INPUT_KEYBOARD_MOUSE)
                continue;

            gamepadstate_t state {};
            int const gamepadIndex = G_GetGamepadIndexForPlayer(playerNum);
            if ((unsigned)gamepadIndex < MAX_LOCAL_GAMEPADS && joyGetGamepadState(gamepadIndex, &state) == 0)
                G_FreezeSplitScreenPadInput(playerNum, state);
            else
                G_ClearSplitScreenPadInput(playerNum);
        }

        for (int playerNum = 0; playerNum < MAX_LOCAL_PLAYERS; ++playerNum)
            if (!G_IsSplitScreenPlayerActive(playerNum))
                G_ClearSplitScreenPadInput(playerNum);

        return;
    }

    for (int viewIndex = 0; viewIndex < playerCount; ++viewIndex)
    {
        int const playerNum = G_GetSplitScreenPlayer(viewIndex);
        if ((unsigned)playerNum >= MAXPLAYERS)
            continue;

        int32_t const playerInput = G_GetSplitScreenPlayerInput(playerNum);
        if (playerInput == SPLITSCREEN_INPUT_KEYBOARD_MOUSE)
        {
            G_ClearSplitScreenPadInput(playerNum);
            continue;
        }

        int const gamepadIndex = G_GetGamepadIndexForPlayer(playerNum);
        gamepadstate_t state {};
        if ((unsigned)gamepadIndex < MAX_LOCAL_GAMEPADS && joyGetGamepadState(gamepadIndex, &state) == 0)
        {
            G_RemoveIgnoredButtons(playerNum, state);
            G_BuildSplitScreenPadInput(playerNum, G_GetControllerProfileForPlayer(playerNum), state);
        }
        else
        {
            G_CloseSplitScreenConfigMenu(playerNum);
            G_ClearSplitScreenPadInput(playerNum);
            G_UpdateViewWithoutInput(playerNum);
        }
    }

    for (int playerNum = 0; playerNum < MAX_LOCAL_PLAYERS; ++playerNum)
    {
        if (!G_IsSplitScreenPlayerActive(playerNum))
        {
            G_CloseSplitScreenConfigMenu(playerNum);
            G_ClearSplitScreenPadInput(playerNum);
        }
    }
}

void G_FillSplitScreenInputsForTic(void)
{
    if (!G_HasNativeSplitScreenGamepads())
        return;

    int const playerCount = min<int32_t>(G_GetSplitScreenPlayerCount(), MAX_LOCAL_PLAYERS);

    for (int viewIndex = 0; viewIndex < playerCount; ++viewIndex)
    {
        int const playerNum = G_GetSplitScreenPlayer(viewIndex);
        if ((unsigned)playerNum >= MAXPLAYERS || g_player[playerNum].ps == nullptr)
            continue;

        int32_t const playerInput = G_GetSplitScreenPlayerInput(playerNum);
        if (playerInput == SPLITSCREEN_INPUT_KEYBOARD_MOUSE)
            continue;

        auto const &localPlayerInput = g_splitScreenLocalInputs[playerNum];
        auto &      input            = inputfifo[0][playerNum];
        auto const *pPlayer          = g_player[playerNum].ps;
        auto const q16ang            = fix16_to_int(pPlayer->q16ang);

        input_t transformedInput = localPlayerInput;
        transformedInput.fvel = mulscale9(localPlayerInput.fvel, sintable[(q16ang + 2560) & 2047]) +
            mulscale9(localPlayerInput.svel, sintable[(q16ang + 2048) & 2047]);
        transformedInput.svel = mulscale9(localPlayerInput.fvel, sintable[(q16ang + 2048) & 2047]) +
            mulscale9(localPlayerInput.svel, sintable[(q16ang + 1536) & 2047]);

        if (!FURY)
        {
            transformedInput.fvel += pPlayer->fric.x;
            transformedInput.svel += pPlayer->fric.y;
        }

        if (G_SplitScreenInputHasKeyboardMouse(playerInput))
        {
            input.bits |= transformedInput.bits;
            input.extbits |= transformedInput.extbits;
            input.fvel += transformedInput.fvel;
            input.svel += transformedInput.svel;
            input.q16avel = fix16_sadd(input.q16avel, transformedInput.q16avel);
            input.q16horz = fix16_sadd(input.q16horz, transformedInput.q16horz);
        }
        else
        {
            input = transformedInput;
        }

        if (playerNum == myconnectindex && G_GetSplitScreenKeyboardMousePlayer() < 0)
            input.bits |= (uint32_t)KB_KeyPressed(sc_Pause) << SK_PAUSE;

        g_splitScreenWeaponQueuedDir[playerNum] = 0;
        g_splitScreenLocalInputs[playerNum].bits = 0;
        g_splitScreenLocalInputs[playerNum].extbits = 0;
        g_splitScreenLocalInputs[playerNum].q16avel = 0;
        g_splitScreenLocalInputs[playerNum].q16horz = 0;
    }
}

int32_t G_CopySplitScreenLocalInput(int32_t const playerNum, input_t * const input)
{
    if (input == nullptr || !G_HasNativeSplitScreenGamepads() || (unsigned)playerNum >= MAXPLAYERS || !g_splitScreenPadConnected[playerNum])
        return -1;

    *input = g_splitScreenLocalInputs[playerNum];
    return 0;
}
