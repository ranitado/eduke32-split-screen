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

// Test runs. Nothing here does anything without a -test... switch or EDUKE32_BACKGROUND=1.
//
// Switches:
//   -testcmd "seconds,command"     console command at this time (repeatable). "seconds/every,command":
//                                  again and again from then on.
//   -testscript file               the same, one "seconds,command" per line (# starts a comment)
//   -testshot seconds              a screenshot every so many seconds
//   -testquit seconds              quit
//   -testpads n                    n virtual gamepads are there when the game starts
//   -testrelaunch "switches"       added to the command line when the game starts itself again (a menu's
//                                  change of add-on), which gets no switches otherwise. The first game's
//                                  log is kept as <log>.before.
//   -testrealpads 0|1              the PC's own gamepads are ignored (0) or not (1). Without it: ignored
//                                  in background mode and with -testpads, otherwise not.
// Seconds count from the start of the first level and go on through menus, pauses and other levels;
// "@seconds" count from the start of the game (title screen, intro). Fractions are fine. A long frame
// (a level that loads) counts as 0.1 s at most.
//
// Console commands (pads are numbered from 1, "all" is every connected one):
//   testpad add [n] [xbox|360|ps4|ps5|switch]    plug a virtual pad in (n: the first free one)
//   testpad remove <n>                           pull it out; "add n" plugs the same one back in
//   testpad press <n> <button>[+<button>...] [ms]   100 ms, and never less than two frames
//   testpad hold <n> <button>[+...]
//   testpad release <n> [<button>[+...]]         without a button: everything, sticks too
//   testpad axis <n> <axis> <value> [ms]         value: -32767..32767 or a percentage (-100%)
//   testpad list
//       buttons: a b x y back guide start ls rs lb rb up down left right lt rt (or SDL's names)
//       axes: lx ly rx ry lt rt (or SDL's names); up and left are negative
//   testkey press|hold|release <key> [ms]        SDL key names, "_" for a space: Return, Left_Ctrl
//   testmouse press|hold|release <left|right|middle> [ms], testmouse move <x> <y>, testmouse wheel up|down
//   testfocus <0|1>                              the window loses or gets the focus (a console's guide opens)
//   teststate                                    the game, every player and every pad, one line each
//   testmenu                                     the open menu's entries and their values
//   testshot [name]                              a screenshot now
//
// The log: "TEST t=<s since the start> play=<s since the first level> <KIND> ...", with the kinds CMD,
// STATE, EVENT (something changed: players, inputs, menus, pads, deaths), PAD, MENU, SHOT and QUIT.

#include "testmode.h"

#include "build.h"
#include "baselayer.h"
#include "duke3d.h"
#include "menus.h"
#include "osd.h"
#include "scriplib.h"
#include "sdl_inc.h"
#include "splitscreen.h"
#include "splitscreen_input.h"

int32_t g_testMode;
int32_t g_testHold;

#define TESTLOG(fmt, ...) LOG_F(INFO, "TEST t=%.2f play=%.2f " fmt, s_clock, s_playClock, ##__VA_ARGS__)

namespace
{
constexpr int MAX_TEST_COMMANDS = 1024;
constexpr int MAX_TEST_PADS     = 8;
constexpr int MAX_TEST_RELEASES = 64;
constexpr int TEST_PLAYERS      = 4;

struct testtime_t
{
    double seconds;
    int32_t fromStart;  // "@": since the game started, not since the first level
};

struct testcommand_t
{
    testtime_t at;
    double every;
    char *text;
    int32_t done;
};

static testcommand_t s_commands[MAX_TEST_COMMANDS];
static int32_t s_commandCount;
static testtime_t s_shot = { -1.0, 0 }, s_quit = { -1.0, 0 };
static double s_shotNext;
static int32_t s_quitDone;
static int32_t s_startPads;
static int32_t s_realPads = -1;
static char const *s_relaunchArgs;

static double s_clock = -1.0, s_playClock = -1.0;  // seconds, -1: not started
static double s_lastTicks;

static double Test_Ticks(void) { return timerGetFractionalTicks(); }

static bool Test_Reached(testtime_t const &at)
{
    double const now = at.fromStart ? s_clock : s_playClock;
    return now >= 0.0 && now >= at.seconds;
}

static char const *Test_ParseTime(char const *text, testtime_t *const at)
{
    at->fromStart = text[0] == '@';
    char *end;
    at->seconds = strtod(text + at->fromStart, &end);
    return end;
}

static void Test_AddCommand(char const *const text)
{
    testcommand_t cmd {};
    char const *p = Test_ParseTime(text, &cmd.at);

    if (*p == '/')
    {
        char *end;
        cmd.every = strtod(p + 1, &end);
        p = end;
    }

    if (*p != ',' || p[1] == '\0' || s_commandCount >= MAX_TEST_COMMANDS)
    {
        LOG_F(ERROR, "TEST command dropped (\"seconds,command\", %d at most): %s", MAX_TEST_COMMANDS, text);
        return;
    }

    cmd.text = Xstrdup(p + 1);
    s_commands[s_commandCount++] = cmd;
}

static void Test_LoadScript(char const *const fileName)
{
    FILE *const fp = fopen(fileName, "rb");
    if (fp == nullptr)
    {
        LOG_F(ERROR, "TEST script not found: %s", fileName);
        return;
    }

    char line[1024];
    while (fgets(line, sizeof(line), fp))
    {
        size_t len = Bstrlen(line);
        while (len > 0 && isspace((uint8_t)line[len - 1]))
            line[--len] = '\0';
        char const *p = line;
        while (isspace((uint8_t)*p))
            ++p;
        if (*p != '\0' && *p != '#')
            Test_AddCommand(p);
    }
    fclose(fp);
}

////////// virtual gamepads, keys and mouse //////////

enum testreleasekind_t { RELEASE_PADBUTTON, RELEASE_PADAXIS, RELEASE_KEY, RELEASE_MOUSE };

struct testrelease_t
{
    testreleasekind_t kind;
    int32_t pad, code;
    double when;  // Test_Ticks()
    int32_t frame;
};

static testrelease_t s_releases[MAX_TEST_RELEASES];
static int32_t s_releaseCount;

static void Test_ReleaseNow(testrelease_t const &r);

static void Test_CancelRelease(testreleasekind_t const kind, int32_t const pad, int32_t const code)
{
    for (int i = s_releaseCount - 1; i >= 0; --i)
        if (s_releases[i].kind == kind && s_releases[i].pad == pad && (code < 0 || s_releases[i].code == code))
            s_releases[i] = s_releases[--s_releaseCount];
}

static void Test_ReleaseLater(testreleasekind_t const kind, int32_t const pad, int32_t const code, int32_t const ms)
{
    Test_CancelRelease(kind, pad, code);
    testrelease_t const r = { kind, pad, code, Test_Ticks() + ms, numframes + 2 };
    if (s_releaseCount < MAX_TEST_RELEASES)
        s_releases[s_releaseCount++] = r;
    else
        Test_ReleaseNow(r);
}

static void Test_UpdateReleases(void)
{
    double const now = Test_Ticks();
    for (int i = 0; i < s_releaseCount;)
    {
        testrelease_t const r = s_releases[i];
        // Never before two frames were drawn: a long frame can't swallow the press.
        if (now >= r.when && numframes - r.frame >= 0)
        {
            s_releases[i] = s_releases[--s_releaseCount];
            Test_ReleaseNow(r);
        }
        else
            ++i;
    }
}

#if SDL_MAJOR_VERSION >= 2 && SDL_VERSION_ATLEAST(2, 24, 0)
# define TEST_VIRTUAL_PADS

struct testpad_t
{
    SDL_JoystickID instance;
    int32_t plugged;
    int32_t model;
    int32_t rumbling;
};

static testpad_t s_pads[MAX_TEST_PADS];

// Two pads of the same model look the same to the game, as two real ones do: same name, same GUID, no
// serial number.
static struct { char const *key, *name; uint16_t vendor, product; } const s_padModels[] = {
    { "xbox",   "Xbox Series X Controller",       0x045e, 0x0b12 },
    { "360",    "Xbox 360 Controller",            0x045e, 0x028e },
    { "ps4",    "PS4 Controller",                 0x054c, 0x09cc },
    { "ps5",    "DualSense Wireless Controller",  0x054c, 0x0ce6 },
    { "switch", "Nintendo Switch Pro Controller", 0x057e, 0x2009 },
};

constexpr int TEST_PAD_BUTTONS = SDL_CONTROLLER_BUTTON_DPAD_RIGHT + 1;

static bool Test_IsTrigger(int const axis)
{
    return axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT || axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT;
}

static int Test_PadDevice(int const pad)
{
    for (int i = 0; s_pads[pad].plugged && i < SDL_NumJoysticks(); ++i)
        if (SDL_JoystickGetDeviceInstanceID(i) == s_pads[pad].instance)
            return i;
    return -1;
}

static void Test_SetPad(int const pad, int const button, int const axis, int const value)
{
    int const device = Test_PadDevice(pad);
    // (opened for a moment only: whether the game has it open or not is the game's business)
    SDL_Joystick *const joy = device >= 0 ? SDL_JoystickOpen(device) : nullptr;
    if (joy == nullptr)
        return;
    if (button >= 0)
        SDL_JoystickSetVirtualButton(joy, button, value != 0);
    if (axis >= 0)
        SDL_JoystickSetVirtualAxis(joy, axis, (Sint16)(Test_IsTrigger(axis) ? clamp(value, 0, 32767) * 2 - 32767 : clamp(value, -32767, 32767)));
    SDL_JoystickClose(joy);
}

static int SDLCALL Test_PadRumble(void *userdata, Uint16 const low, Uint16 const high)
{
    auto &pad = *(testpad_t *)userdata;
    int32_t const rumbling = low != 0 || high != 0;
    if (rumbling && !pad.rumbling)
        TESTLOG("PAD T%d rumbles low=%d high=%d", (int)(&pad - s_pads) + 1, low, high);
    pad.rumbling = rumbling;
    return 0;
}

static int32_t Test_PlugPad(int const pad)
{
    auto &p = s_pads[pad];
    if (p.plugged)
    {
        TESTLOG("PAD T%d is plugged in already", pad + 1);
        return 0;
    }

    SDL_VirtualJoystickDesc desc;
    SDL_zero(desc);
    desc.version     = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
    desc.type        = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
    desc.naxes       = SDL_CONTROLLER_AXIS_MAX;
    desc.nbuttons    = TEST_PAD_BUTTONS;
    desc.vendor_id   = s_padModels[p.model].vendor;
    desc.product_id  = s_padModels[p.model].product;
    desc.button_mask = (1u << TEST_PAD_BUTTONS) - 1;
    desc.axis_mask   = (1u << SDL_CONTROLLER_AXIS_MAX) - 1;
    desc.name        = s_padModels[p.model].name;
    desc.userdata    = &p;
    desc.Rumble      = Test_PadRumble;

    int const device = SDL_JoystickAttachVirtualEx(&desc);
    if (device < 0)
    {
        TESTLOG("PAD T%d not added: %s", pad + 1, SDL_GetError());
        return 0;
    }

    p.instance = SDL_JoystickGetDeviceInstanceID(device);
    p.plugged  = 1;
    p.rumbling = 0;
    Test_SetPad(pad, -1, SDL_CONTROLLER_AXIS_TRIGGERLEFT, 0);
    Test_SetPad(pad, -1, SDL_CONTROLLER_AXIS_TRIGGERRIGHT, 0);
    TESTLOG("PAD T%d plugged in: %s, instance %d, game controller %d", pad + 1, desc.name, p.instance, SDL_IsGameController(device));
    return 1;
}

static void Test_UnplugPad(int const pad)
{
    int const device = Test_PadDevice(pad);
    if (device < 0)
        return;

    Test_CancelRelease(RELEASE_PADBUTTON, pad, -1);
    Test_CancelRelease(RELEASE_PADAXIS, pad, -1);
    s_pads[pad].plugged = 0;
    if (SDL_JoystickDetachVirtual(device) != 0)
        TESTLOG("PAD T%d not removed: %s", pad + 1, SDL_GetError());
    else
        TESTLOG("PAD T%d pulled out (instance %d)", pad + 1, s_pads[pad].instance);
}

static int Test_ParseButton(char const *const name)
{
    static struct { char const *name; int button; } const shortNames[] = {
        { "ls", SDL_CONTROLLER_BUTTON_LEFTSTICK },    { "rs", SDL_CONTROLLER_BUTTON_RIGHTSTICK },
        { "lb", SDL_CONTROLLER_BUTTON_LEFTSHOULDER }, { "rb", SDL_CONTROLLER_BUTTON_RIGHTSHOULDER },
        { "up", SDL_CONTROLLER_BUTTON_DPAD_UP },      { "down", SDL_CONTROLLER_BUTTON_DPAD_DOWN },
        { "left", SDL_CONTROLLER_BUTTON_DPAD_LEFT },  { "right", SDL_CONTROLLER_BUTTON_DPAD_RIGHT },
    };
    for (auto const &s : shortNames)
        if (!Bstrcasecmp(name, s.name))
            return s.button;
    int const button = SDL_GameControllerGetButtonFromString(name);
    return button < TEST_PAD_BUTTONS ? button : -1;
}

static int Test_ParseAxis(char const *const name)
{
    static char const *const shortNames[] = { "lx", "ly", "rx", "ry", "lt", "rt" };
    for (int i = 0; i < ARRAY_SSIZE(shortNames); ++i)
        if (!Bstrcasecmp(name, shortNames[i]))
            return i;
    return SDL_GameControllerGetAxisFromString(name);
}

// "a+b+rt": holds or lets go of each one. Returns 0 on an unknown name.
static int32_t Test_PadButtons(int const pad, char const *const names, int32_t const hold, int32_t const ms)
{
    char buf[128];
    Bstrncpyz(buf, names, sizeof(buf));
    char *state = nullptr;
    for (char const *name = Bstrtoken(buf, "+", &state, 1); name != nullptr; name = Bstrtoken(nullptr, "+", &state, 1))
    {
        int const button = Test_ParseButton(name);
        int const axis   = button < 0 ? Test_ParseAxis(name) : -1;
        if (button < 0 && !Test_IsTrigger(axis))
        {
            TESTLOG("PAD unknown button: %s", name);
            return 0;
        }
        auto const kind = button >= 0 ? RELEASE_PADBUTTON : RELEASE_PADAXIS;
        int const code  = button >= 0 ? button : axis;
        Test_CancelRelease(kind, pad, code);
        Test_SetPad(pad, button, axis, hold ? 32767 : 0);
        if (hold && ms > 0)
            Test_ReleaseLater(kind, pad, code, ms);
    }
    return 1;
}

static void Test_ReleasePad(int const pad)
{
    Test_CancelRelease(RELEASE_PADBUTTON, pad, -1);
    Test_CancelRelease(RELEASE_PADAXIS, pad, -1);
    for (int button = 0; button < TEST_PAD_BUTTONS; ++button)
        Test_SetPad(pad, button, -1, 0);
    for (int axis = 0; axis < SDL_CONTROLLER_AXIS_MAX; ++axis)
        Test_SetPad(pad, -1, axis, 0);
}

static int Test_PadOfInstance(int const instance)
{
    for (int pad = 0; pad < MAX_TEST_PADS; ++pad)
        if (s_pads[pad].plugged && s_pads[pad].instance == instance)
            return pad;
    return -1;
}

static int osdcmd_testpad(osdcmdptr_t parm)
{
    if (parm->numparms < 1)
        return OSDCMD_SHOWHELP;

    char const *const action = parm->parms[0];
    int const numparms = parm->numparms;

    if (!Bstrcasecmp(action, "list"))
    {
        for (int pad = 0; pad < MAX_TEST_PADS; ++pad)
            if (s_pads[pad].plugged)
                TESTLOG("PAD T%d %s, instance %d", pad + 1, s_padModels[s_pads[pad].model].name, s_pads[pad].instance);
        return OSDCMD_OK;
    }

    if (!Bstrcasecmp(action, "add"))
    {
        int pad = -1, model = -1;
        for (int i = 1; i < numparms; ++i)
        {
            for (int m = 0; m < ARRAY_SSIZE(s_padModels); ++m)
                if (!Bstrcasecmp(parm->parms[i], s_padModels[m].key))
                    model = m;
            // ("360" is a model, no pad number)
            if (Batol(parm->parms[i]) >= 1 && Batol(parm->parms[i]) <= MAX_TEST_PADS)
                pad = Batol(parm->parms[i]) - 1;
        }
        for (int i = 0; pad < 0 && i < MAX_TEST_PADS; ++i)
            if (!s_pads[i].plugged)
                pad = i;
        if (pad < 0)
            return OSDCMD_SHOWHELP;
        if (model >= 0 && !s_pads[pad].plugged)
            s_pads[pad].model = model;
        Test_PlugPad(pad);
        return OSDCMD_OK;
    }

    if (numparms < 2)
        return OSDCMD_SHOWHELP;

    int const only = !Bstrcasecmp(parm->parms[1], "all") ? -1 : Batol(parm->parms[1]) - 1;
    if (only < -1 || only >= MAX_TEST_PADS)
        return OSDCMD_SHOWHELP;

    for (int pad = max(only, 0); pad < (only < 0 ? MAX_TEST_PADS : only + 1); ++pad)
    {
        if (!s_pads[pad].plugged)
        {
            if (only >= 0)
                TESTLOG("PAD T%d is not plugged in", pad + 1);
            continue;
        }

        if (!Bstrcasecmp(action, "remove"))
            Test_UnplugPad(pad);
        else if (!Bstrcasecmp(action, "press") && numparms > 2)
            Test_PadButtons(pad, parm->parms[2], 1, numparms > 3 ? max<int>(Batol(parm->parms[3]), 1) : 100);
        else if (!Bstrcasecmp(action, "hold") && numparms > 2)
            Test_PadButtons(pad, parm->parms[2], 1, 0);
        else if (!Bstrcasecmp(action, "release"))
        {
            if (numparms > 2)
                Test_PadButtons(pad, parm->parms[2], 0, 0);
            else
                Test_ReleasePad(pad);
        }
        else if (!Bstrcasecmp(action, "axis") && numparms > 3)
        {
            int const axis = Test_ParseAxis(parm->parms[2]);
            if (axis < 0)
            {
                TESTLOG("PAD unknown axis: %s", parm->parms[2]);
                return OSDCMD_OK;
            }
            int value = Batol(parm->parms[3]);
            if (Bstrchr(parm->parms[3], '%'))
                value = value * 32767 / 100;
            Test_CancelRelease(RELEASE_PADAXIS, pad, axis);
            Test_SetPad(pad, -1, axis, value);
            if (numparms > 4)
                Test_ReleaseLater(RELEASE_PADAXIS, pad, axis, Batol(parm->parms[4]));
        }
        else
            return OSDCMD_SHOWHELP;
    }

    return OSDCMD_OK;
}
#endif

#if SDL_MAJOR_VERSION >= 2
static void Test_PushKey(int32_t const scancode, int32_t const down)
{
    SDL_Event ev;
    SDL_zero(ev);
    ev.type                = down ? SDL_KEYDOWN : SDL_KEYUP;
    ev.key.state           = down ? SDL_PRESSED : SDL_RELEASED;
    ev.key.keysym.scancode = (SDL_Scancode)scancode;
    ev.key.keysym.sym      = SDL_GetKeyFromScancode((SDL_Scancode)scancode);
    SDL_PushEvent(&ev);
}

static void Test_PushMouseButton(int32_t const button, int32_t const down)
{
    SDL_Event ev;
    SDL_zero(ev);
    ev.type          = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
    ev.button.state  = down ? SDL_PRESSED : SDL_RELEASED;
    ev.button.button = (Uint8)button;
    ev.button.clicks = 1;
    SDL_PushEvent(&ev);
}

static int osdcmd_testkey(osdcmdptr_t parm)
{
    if (parm->numparms < 2)
        return OSDCMD_SHOWHELP;

    char name[64];
    Bstrncpyz(name, parm->parms[1], sizeof(name));
    for (char *p = name; *p && p[1]; ++p)
        if (*p == '_')
            *p = ' ';

    int const scancode = SDL_GetScancodeFromName(name);
    if (scancode == SDL_SCANCODE_UNKNOWN)
    {
        TESTLOG("CMD unknown key: %s", name);
        return OSDCMD_OK;
    }

    int const release = !Bstrcasecmp(parm->parms[0], "release");
    Test_CancelRelease(RELEASE_KEY, 0, scancode);
    Test_PushKey(scancode, !release);
    if (!Bstrcasecmp(parm->parms[0], "press"))
        Test_ReleaseLater(RELEASE_KEY, 0, scancode, parm->numparms > 2 ? Batol(parm->parms[2]) : 100);
    return OSDCMD_OK;
}

static int osdcmd_testmouse(osdcmdptr_t parm)
{
    if (parm->numparms < 2)
        return OSDCMD_SHOWHELP;

    SDL_Event ev;
    SDL_zero(ev);

    if (!Bstrcasecmp(parm->parms[0], "move") && parm->numparms > 2)
    {
        ev.type        = SDL_MOUSEMOTION;
        ev.motion.xrel = Batol(parm->parms[1]);
        ev.motion.yrel = Batol(parm->parms[2]);
        ev.motion.x    = clamp(g_mouseAbs.x + ev.motion.xrel, 0, xdim - 1);
        ev.motion.y    = clamp(g_mouseAbs.y + ev.motion.yrel, 0, ydim - 1);
        SDL_PushEvent(&ev);
        return OSDCMD_OK;
    }

    if (!Bstrcasecmp(parm->parms[0], "wheel"))
    {
        ev.type    = SDL_MOUSEWHEEL;
        ev.wheel.y = Bstrcasecmp(parm->parms[1], "down") ? 1 : -1;
        SDL_PushEvent(&ev);
        return OSDCMD_OK;
    }

    int const button = !Bstrcasecmp(parm->parms[1], "right") ? SDL_BUTTON_RIGHT
                     : !Bstrcasecmp(parm->parms[1], "middle") ? SDL_BUTTON_MIDDLE : SDL_BUTTON_LEFT;
    Test_CancelRelease(RELEASE_MOUSE, 0, button);
    Test_PushMouseButton(button, Bstrcasecmp(parm->parms[0], "release") != 0);
    if (!Bstrcasecmp(parm->parms[0], "press"))
        Test_ReleaseLater(RELEASE_MOUSE, 0, button, parm->numparms > 2 ? Batol(parm->parms[2]) : 100);
    return OSDCMD_OK;
}
#endif

static void Test_ReleaseNow(testrelease_t const &r)
{
    switch (r.kind)
    {
#ifdef TEST_VIRTUAL_PADS
        case RELEASE_PADBUTTON: Test_SetPad(r.pad, r.code, -1, 0); break;
        case RELEASE_PADAXIS:   Test_SetPad(r.pad, -1, r.code, 0); break;
#endif
#if SDL_MAJOR_VERSION >= 2
        case RELEASE_KEY:       Test_PushKey(r.code, 0); break;
        case RELEASE_MOUSE:     Test_PushMouseButton(r.code, 0); break;
#endif
        default: break;
    }
}

////////// what the game is doing //////////

static char const *Test_InputName(int32_t const input)
{
    static char const *const names[SPLITSCREEN_INPUT_COUNT]
    = { "KBM", "KBM+PAD0", "KBM+PAD1", "KBM+PAD2", "KBM+PAD3", "PAD0", "PAD1", "PAD2", "PAD3", "PAD4", "NONE" };
    return (unsigned)input < ARRAY_SIZE(names) ? names[input] : "?";
}

static char const *Test_MenuName(int32_t const menu)
{
#define M(x) { x, #x }
    static struct { int32_t menu; char const *name; } const names[] = {
        M(MENU_MAIN), M(MENU_MAIN_INGAME), M(MENU_EPISODE), M(MENU_USERMAP), M(MENU_NEWGAMECUSTOM), M(MENU_NEWGAMECUSTOMSUB),
        M(MENU_NEWGAMECUSTOML3), M(MENU_GAMEMODE), M(MENU_LEVELSELECT), M(MENU_PLAYERCOUNT), M(MENU_ADDONMESSAGE), M(MENU_EXTRACONTENT),
        M(MENU_SKILL), M(MENU_LEVELREPLAY), M(MENU_LEVELREPLAYVERIFY), M(MENU_DUKEMATCHSETUP), M(MENU_SURVIVALSETUP), M(MENU_GAMESETUP), M(MENU_UPDATECHECK), M(MENU_OPTIONS),
        M(MENU_VIDEOSETUP), M(MENU_KEYBOARDSETUP), M(MENU_MOUSESETUP), M(MENU_JOYSTICKSETUP), M(MENU_JOYSTICKBTNS), M(MENU_JOYSTICKAXES),
        M(MENU_KEYBOARDKEYS), M(MENU_MOUSEBTNS), M(MENU_JOYSTICKADV), M(MENU_JOYSTICKAXIS), M(MENU_TOUCHSETUP), M(MENU_TOUCHSENS),
        M(MENU_TOUCHBUTTONS), M(MENU_CONTROLS), M(MENU_ASSIGNINPUT), M(MENU_RENDERER), M(MENU_COLCORR), M(MENU_COLCORR_INGAME),
        M(MENU_SCREENSETUP), M(MENU_DISPLAYSETUP), M(MENU_POLYMER), M(MENU_LOAD), M(MENU_SAVE), M(MENU_STORY), M(MENU_F1HELP), M(MENU_QUIT),
        M(MENU_QUITTOTITLE), M(MENU_QUIT_INGAME), M(MENU_NETSETUP), M(MENU_NETWAITMASTER), M(MENU_NETWAITVOTES), M(MENU_SOUND),
        M(MENU_SOUND_INGAME), M(MENU_SOUND_DEVSETUP), M(MENU_SOUND_SF2), M(MENU_SAVESETUP), M(MENU_SAVECLEANVERIFY),
        M(MENU_RESETSTATSVERIFY), M(MENU_CHEATS), M(MENU_CHEATENTRY), M(MENU_CHEAT_WARP), M(MENU_CHEAT_SKILL), M(MENU_CREDITS),
        M(MENU_CREDITS2), M(MENU_CREDITS3), M(MENU_CREDITS4), M(MENU_CREDITS5), M(MENU_LOADVERIFY), M(MENU_LOADDELVERIFY),
        M(MENU_NEWVERIFY), M(MENU_SAVEVERIFY), M(MENU_SAVEDELVERIFY), M(MENU_COLCORRRESETVERIFY), M(MENU_KEYSRESETVERIFY),
        M(MENU_KEYSCLASSICVERIFY), M(MENU_JOYDEFAULTVERIFY), M(MENU_KEYOVERRIDEVERIFY), M(MENU_ADULTPASSWORD), M(MENU_RESETPLAYER),
        M(MENU_BUYDUKE), M(MENU_NETWORK), M(MENU_PLAYER), M(MENU_MACROS), M(MENU_NETHOST), M(MENU_NETOPTIONS), M(MENU_NETUSERMAP),
        M(MENU_NETJOIN),
    };
#undef M
    for (auto const &n : names)
        if (n.menu == menu)
            return n.name + 5;  // (without MENU_)

    // The load and save slots' own questions are the base number plus the slot.
    static char number[16];
    Bsnprintf(number, sizeof(number), "%d", menu);
    return number;
}

static char const *Test_ModeName(int32_t const gm)
{
    static char buf[80];
    Bsnprintf(buf, sizeof(buf), "%s%s%s%s%s%s%s", gm & MODE_GAME ? "GAME|" : "", gm & MODE_MENU ? "MENU|" : "", gm & MODE_DEMO ? "DEMO|" : "",
              gm & MODE_EOL ? "EOL|" : "", gm & MODE_TYPE ? "TYPE|" : "", gm & MODE_RESTART ? "RESTART|" : "", gm & MODE_NEWGAME ? "NEWGAME|" : "");
    size_t const len = Bstrlen(buf);
    if (len > 0)
        buf[len - 1] = '\0';
    return len > 0 ? buf : "0";
}

static int32_t Test_MenuOpen(void)
{
    auto const ps = g_player[myconnectindex].ps;
    return ps != nullptr && (ps->gm & MODE_MENU) != 0;
}

static void Test_FormatMenuEntry(MenuEntry_t const *const entry, char *const buf, int32_t const size)
{
    buf[0] = '\0';
    if (entry == nullptr)
        return;

    char value[96] = "";
    if (entry->entry != nullptr)
        switch (entry->type)
        {
            case Option:
            {
                auto const o = (MenuOption_t const *)entry->entry;
                if (o->options != nullptr && (unsigned)o->currentOption < (unsigned)o->options->numOptions && o->options->optionNames[o->currentOption] != nullptr)
                    Bstrncpyz(value, o->options->optionNames[o->currentOption], sizeof(value));
                break;
            }
            case RangeInt32: Bsnprintf(value, sizeof(value), "%d", *((MenuRangeInt32_t const *)entry->entry)->variable); break;
            case RangeFloat: Bsnprintf(value, sizeof(value), "%.2f", *((MenuRangeFloat_t const *)entry->entry)->variable); break;
            case String:
                if (auto const text = ((MenuString_t const *)entry->entry)->variable)
                    Bstrncpyz(value, text, sizeof(value));
                break;
            default: break;
        }

    Bsnprintf(buf, size, "\"%s\"%s%s%s%s", entry->name != nullptr ? entry->name : "", value[0] ? "=\"" : "", value, value[0] ? "\"" : "",
              entry->flags & (MEF_Disabled | MEF_LookDisabled) ? " (off)" : "");
}

static char const *Test_FormatMenu(void)
{
    static char buf[256];
    if (!Test_MenuOpen())
        return "none";

    char entry[160] = "";
    if (m_currentMenu != nullptr && m_currentMenu->type == Menu)
    {
        auto const m = (MenuMenu_t const *)m_currentMenu->object;
        if ((unsigned)m->currentEntry < (unsigned)m->numEntries)
            Test_FormatMenuEntry(m->entrylist[m->currentEntry], entry, sizeof(entry));
    }
    Bsnprintf(buf, sizeof(buf), "%s%s%s", Test_MenuName(g_currentMenu), entry[0] ? ":" : "", entry);
    return buf;
}

static int osdcmd_testmenu(osdcmdptr_t UNUSED(parm))
{
    UNREFERENCED_CONST_PARAMETER(parm);
    TESTLOG("MENU %s", Test_FormatMenu());
    if (!Test_MenuOpen() || m_currentMenu == nullptr || m_currentMenu->type != Menu)
        return OSDCMD_OK;

    auto const m = (MenuMenu_t const *)m_currentMenu->object;
    for (int i = 0; i < m->numEntries; ++i)
    {
        MenuEntry_t const *const entry = m->entrylist[i];
        if (entry == nullptr || entry->type == Spacer || (entry->flags & MEF_Hidden))
            continue;
        char text[160];
        Test_FormatMenuEntry(entry, text, sizeof(text));
        TESTLOG("MENU %s %2d %s", i == m->currentEntry ? ">" : " ", i, text);
    }
    return OSDCMD_OK;
}

// The inputs as eduke32.cfg has them now (-1: not in the file), to tell what a restart brings back.
static void Test_ReadSavedInputs(int32_t (&inputs)[TEST_PLAYERS])
{
    for (auto &input : inputs)
        input = -1;
    if (!buildvfs_exists(g_setupFileName))
        return;
    int32_t const handle = SCRIPT_Load(g_setupFileName);
    if (handle < 0)
        return;
    for (int p = 0; p < TEST_PLAYERS; ++p)
    {
        char key[32];
        Bsnprintf(key, sizeof(key), "SplitScreenPlayer%dInput", p + 1);
        SCRIPT_GetNumber(handle, "Controls", key, &inputs[p]);
    }
    SCRIPT_Free(handle);
}

static int32_t Test_PadConnected(int32_t const gamepadIndex, gamepadstate_t *const state)
{
    return gamepadIndex >= 0 && joyGetGamepadState(gamepadIndex, state) == 0 && state->connected;
}

static char const *Test_PadId(int32_t const instance)
{
    static char buf[16];
#ifdef TEST_VIRTUAL_PADS
    int const pad = Test_PadOfInstance(instance);
    if (pad >= 0)
    {
        Bsnprintf(buf, sizeof(buf), "T%d", pad + 1);
        return buf;
    }
#endif
    int32_t plugged = 0;
#if SDL_MAJOR_VERSION >= 2
    for (int i = 0; i < SDL_NumJoysticks(); ++i)
        plugged |= SDL_JoystickGetDeviceInstanceID(i) == instance;
#endif
    // (gone: the game still has a pad that isn't there any more)
    Bsnprintf(buf, sizeof(buf), "%s", instance < 0 ? "-" : plugged ? "real" : "gone");
    return buf;
}

static int osdcmd_testfocus(osdcmdptr_t parm)
{
    if (parm->numparms != 1)
        return OSDCMD_SHOWHELP;

    appactive = Batoi(parm->parms[0]) != 0;
    return OSDCMD_OK;
}

static int osdcmd_teststate(osdcmdptr_t UNUSED(parm))
{
    UNREFERENCED_CONST_PARAMETER(parm);

    static double lastTicks;
    static int32_t lastFrames;
    double const now = Test_Ticks();
    double const fps = lastTicks > 0.0 && now > lastTicks ? (numframes - lastFrames) * 1000.0 / (now - lastTicks) : 0.0;
    lastTicks  = now;
    lastFrames = numframes;

    int32_t const inGame = g_player[myconnectindex].ps != nullptr && (g_player[myconnectindex].ps->gm & MODE_GAME) != 0;

    TESTLOG("STATE GAME gm=%s menu=%s level=E%dL%d players=%d configured=%d coop=%d skill=%d pause=%d console=%d pads=%d primarypad=%d res=%dx%d fps=%.0f",
            Test_ModeName(g_player[myconnectindex].ps != nullptr ? g_player[myconnectindex].ps->gm : 0), Test_FormatMenu(),
            ud.volume_number + 1, ud.level_number + 1, G_GetSplitScreenPlayerCount(), G_GetConfiguredSplitScreenPlayerCount(), ud.coop, ud.player_skill,
            ud.pause_on, osd != nullptr && (osd->flags & OSD_CAPTURE) != 0, joyGetConnectedGamepadCount(), joyGetPrimaryGamepadIndex(), xdim, ydim, fps);

    int32_t saved[TEST_PLAYERS];
    Test_ReadSavedInputs(saved);

    for (int p = 0; p < TEST_PLAYERS; ++p)
    {
        auto const ps = g_player[p].ps;
        if (ps == nullptr)
            continue;

        int32_t const input    = G_GetSplitScreenPlayerInput(p);
        int32_t const pad      = G_GetSplitScreenInputGamepadIndex(input);
        int32_t const instance = joyGetGamepadInstance(pad);
        gamepadstate_t state {};
        int32_t const connected = Test_PadConnected(pad, &state) || G_SplitScreenInputHasKeyboardMouse(input);
        int32_t const active    = G_IsSplitScreenPlayerActive(p);

        char line[512];
        int len = Bsnprintf(line, sizeof(line), "STATE P%d active=%d view=%d input=%s saved=%s pad=%d inst=%d dev=%s connected=%d", p + 1, active,
                            G_GetSplitScreenViewForPlayer(p), Test_InputName(input), saved[p] < 0 ? "-" : Test_InputName(saved[p]), pad, instance,
                            Test_PadId(instance), connected);

        if (active && inGame && (unsigned)ps->i < MAXSPRITES)
        {
            char menuLine[96] = "";
            int32_t menuEntry = 0;
            int32_t const menuPage = G_GetSplitScreenConfigMenu(p, &menuEntry, menuLine, sizeof(menuLine));
            int32_t const weapon = ps->curr_weapon;
            len += Bsnprintf(line + len, sizeof(line) - len,
                             " x=%d y=%d z=%d sect=%d ang=%d horiz=%d weapon=%d ammo=%d health=%d armor=%d dead=%d frags=%d selffrags=%d kills=%d keys=%d"
                             " fvel=%d svel=%d bits=%08x",
                             ps->pos.x, ps->pos.y, ps->pos.z, ps->cursectnum, fix16_to_int(ps->q16ang) & 2047, fix16_to_int(ps->q16horiz), weapon,
                             (unsigned)weapon < MAX_WEAPONS ? ps->ammo_amount[weapon] : 0, (int)sprite[ps->i].extra, ps->inv_amount[GET_SHIELD], ps->dead_flag != 0,
                             ps->frag, ps->fraggedself, ps->actors_killed, ps->got_access, g_player[p].input.fvel, g_player[p].input.svel,
                             g_player[p].input.bits);
            if (menuPage != 0)
                Bsnprintf(line + len, sizeof(line) - len, " menu=%d:%d:\"%s\"", menuPage, menuEntry, menuLine);
            else
                Bsnprintf(line + len, sizeof(line) - len, " menu=none");
        }
        TESTLOG("%s", line);
    }

    for (int pad = 0; pad < joyGetConnectedGamepadCount(); ++pad)
    {
        gamepadstate_t state {};
        Test_PadConnected(pad, &state);
        int32_t const instance = joyGetGamepadInstance(pad);
        TESTLOG("STATE PAD%d inst=%d dev=%s buttons=%05x axes=%d,%d,%d,%d,%d,%d name=\"%s\"", pad, instance, Test_PadId(instance), state.buttons,
                state.axes[GAMEPAD_AXIS_LEFTX], state.axes[GAMEPAD_AXIS_LEFTY], state.axes[GAMEPAD_AXIS_RIGHTX], state.axes[GAMEPAD_AXIS_RIGHTY],
                state.axes[GAMEPAD_AXIS_TRIGGERLEFT], state.axes[GAMEPAD_AXIS_TRIGGERRIGHT], joyGetGamepadName(pad));
    }
    return OSDCMD_OK;
}

// Whatever changed since the last frame, without anyone asking for it.
static void Test_LogEvents(void)
{
    static struct
    {
        int32_t valid, gm, menu, pads, level;
        int32_t active[TEST_PLAYERS], input[TEST_PLAYERS], connected[TEST_PLAYERS], page[TEST_PLAYERS], dead[TEST_PLAYERS], frag[TEST_PLAYERS];
    } last;

    auto now = last;
    auto const ps0 = g_player[myconnectindex].ps;
    now.valid = 1;
    now.gm    = ps0 != nullptr ? ps0->gm : 0;
    now.menu  = Test_MenuOpen() ? g_currentMenu : -1000;
    now.pads  = joyGetConnectedGamepadCount();
    now.level = now.gm & MODE_GAME ? ud.volume_number * MAXLEVELS + ud.level_number : -1;

    for (int p = 0; p < TEST_PLAYERS; ++p)
    {
        auto const ps = g_player[p].ps;
        int32_t entry;
        gamepadstate_t state {};
        now.active[p]    = G_IsSplitScreenPlayerActive(p);
        now.input[p]     = G_GetSplitScreenPlayerInput(p);
        now.connected[p] = G_SplitScreenInputHasKeyboardMouse(now.input[p]) || Test_PadConnected(G_GetSplitScreenInputGamepadIndex(now.input[p]), &state);
        now.page[p]      = G_GetSplitScreenConfigMenu(p, &entry, nullptr, 0);
        now.dead[p]      = now.active[p] && ps != nullptr && (now.gm & MODE_GAME) && ps->dead_flag != 0;
        now.frag[p]      = ps != nullptr ? ps->frag : 0;
    }

    if (last.valid)
    {
        if (now.level != last.level)
        {
            if (now.level >= 0)
                TESTLOG("EVENT level E%dL%d", now.level / MAXLEVELS + 1, now.level % MAXLEVELS + 1);
            else
                TESTLOG("EVENT out of the game");
        }
        if (now.menu != last.menu)
            TESTLOG("EVENT menu %s", Test_FormatMenu());
        if (now.pads != last.pads)
            TESTLOG("EVENT the game has %d pads (before: %d)", now.pads, last.pads);
        for (int p = 0; p < TEST_PLAYERS; ++p)
        {
            if (now.active[p] != last.active[p])
                TESTLOG("EVENT P%d %s", p + 1, now.active[p] ? "in" : "out");
            if (now.input[p] != last.input[p])
                TESTLOG("EVENT P%d input %s (before: %s)", p + 1, Test_InputName(now.input[p]), Test_InputName(last.input[p]));
            if (now.active[p] && now.connected[p] != last.connected[p])
                TESTLOG("EVENT P%d input %s", p + 1, now.connected[p] ? "connected" : "disconnected");
            if (now.page[p] != last.page[p])
                TESTLOG("EVENT P%d own menu page %d", p + 1, now.page[p]);
            if (now.dead[p] != last.dead[p])
                TESTLOG("EVENT P%d %s", p + 1, now.dead[p] ? "dies" : "is back");
            if (now.frag[p] > last.frag[p])
                TESTLOG("EVENT P%d frags %d", p + 1, now.frag[p]);
        }
    }

    last = now;
}

static int osdcmd_testshot(osdcmdptr_t parm)
{
    // <name>-<seconds of play, or since the start before that>-<number>.png
    char name[64];
    Bsnprintf(name, sizeof(name), "%.40s-%06.1f-0000.png", parm->numparms > 0 ? parm->parms[0] : "test", s_playClock >= 0.0 ? s_playClock : max(s_clock, 0.0));
    TESTLOG("SHOT %.*s*.png", (int)Bstrlen(name) - 8, name);
    videoCaptureScreen(name, 0);
    return OSDCMD_OK;
}

static void Test_Shot(void)
{
    osdcmd_testshot([] { static osdfuncparm_t const none = { 0, "", nullptr, "" }; return &none; }());
}

static bool Test_IsTestCommand(char const *const text)
{
    // (the whole line: "testpad remove 1;changelevel 1 2" waits)
    return !Bstrncasecmp(text, "test", 4) && Bstrchr(text, ';') == nullptr;
}
} // namespace

int32_t Test_ParseCommandLineArg(char const *const arg, int32_t const argc, char const *const *const argv, int32_t *const index)
{
    if (Bstrncasecmp(arg, "test", 4) != 0 || *index + 1 >= argc)
        return 0;

    char const *const value = argv[*index + 1];

    if (!Bstrcasecmp(arg, "testcmd"))
        Test_AddCommand(value);
    else if (!Bstrcasecmp(arg, "testscript"))
        Test_LoadScript(value);
    else if (!Bstrcasecmp(arg, "testshot"))
        Test_ParseTime(value, &s_shot);
    else if (!Bstrcasecmp(arg, "testquit"))
        Test_ParseTime(value, &s_quit);
    else if (!Bstrcasecmp(arg, "testpads"))
        s_startPads = clamp<int32_t>(Batol(value), 0, MAX_TEST_PADS);
    else if (!Bstrcasecmp(arg, "testrelaunch"))
        s_relaunchArgs = value;
    else if (!Bstrcasecmp(arg, "testrealpads"))
        s_realPads = Batol(value) != 0;
    else
        return 0;

    g_testMode = 1;
    *index += 2;
    return 1;
}

void Test_AddRelaunchArgs(char *const commandLine, int32_t const size)
{
    if (!g_testMode)
        return;

    if (s_relaunchArgs != nullptr)
    {
        int const len = Bstrlen(commandLine);
        Bsnprintf(commandLine + len, size - len, " %s", s_relaunchArgs);
    }
    TESTLOG("EVENT starts itself again: %s", commandLine);

    // The new game can't open its log while this one has it.
    loguru::remove_callback(APPBASENAME ".log");
    remove(APPBASENAME ".log.before");
    rename(APPBASENAME ".log", APPBASENAME ".log.before");
}

void Test_InitInput(void)
{
    if (engineBackgroundMode())
        g_testMode = 1;

    if (!g_testMode)
        return;

#ifdef TEST_VIRTUAL_PADS
    if (s_realPads == 0 || (s_realPads < 0 && (s_startPads > 0 || engineBackgroundMode())))
    {
        // Every driver but the virtual one stays out.
        static char const *const drivers[] = { SDL_HINT_JOYSTICK_HIDAPI, SDL_HINT_XINPUT_ENABLED, SDL_HINT_DIRECTINPUT_ENABLED,
                                               SDL_HINT_JOYSTICK_RAWINPUT, SDL_HINT_JOYSTICK_WGI };
        for (auto const hint : drivers)
            SDL_SetHintWithPriority(hint, "0", SDL_HINT_OVERRIDE);
        TESTLOG("PAD the PC's own gamepads are ignored");
    }

    if ((g_controllerSupportFlags & CONTROLLER_DISABLED) == 0 && s_startPads > 0)
    {
        if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) == 0)
            for (int pad = 0; pad < s_startPads; ++pad)
                Test_PlugPad(pad);
        else
            TESTLOG("PAD no gamepad system: %s", SDL_GetError());
    }

    OSD_RegisterFunction("testpad", "testpad add|remove|press|hold|release|axis|list <n> ...: virtual gamepads (see testmode.cpp)", osdcmd_testpad);
#endif
#if SDL_MAJOR_VERSION >= 2
    OSD_RegisterFunction("testkey", "testkey press|hold|release <key> [ms]", osdcmd_testkey);
    OSD_RegisterFunction("testmouse", "testmouse press|hold|release <button> [ms], move <x> <y>, wheel up|down", osdcmd_testmouse);
#endif
    OSD_RegisterFunction("testfocus", "testfocus <0|1>: the window loses or gets the focus", osdcmd_testfocus);
    OSD_RegisterFunction("teststate", "teststate: logs the state of the game, the players and the pads", osdcmd_teststate);
    OSD_RegisterFunction("testmenu", "testmenu: logs the open menu's entries", osdcmd_testmenu);
    OSD_RegisterFunction("testshot", "testshot [name]: takes a screenshot", osdcmd_testshot);
}

void Test_Ready(void)
{
    if (!g_testMode || s_clock >= 0.0)
        return;

    s_clock     = 0.0;
    s_lastTicks = Test_Ticks();
    TESTLOG("EVENT ready, %d timed commands", s_commandCount);
}

void Test_Update(void)
{
    static int32_t busy;
    if (s_clock < 0.0 || busy)
        return;

    busy = 1;

    double const ticks = Test_Ticks();
    double const delta = clamp((ticks - s_lastTicks) * 0.001, 0.0, 0.1);
    s_lastTicks = ticks;
    s_clock += delta;

    auto const ps = g_player[myconnectindex].ps;
    if (s_playClock >= 0.0)
        s_playClock += delta;
    else if (!g_testHold && ps != nullptr && (ps->gm & (MODE_GAME | MODE_RESTART | MODE_NEWGAME)) == MODE_GAME)
    {
        s_playClock = 0.0;
        TESTLOG("EVENT play starts");
    }

    Test_UpdateReleases();
    if (!g_testHold)
        Test_LogEvents();

    for (int i = 0; i < s_commandCount; ++i)
    {
        auto &cmd = s_commands[i];
        if (cmd.done || !Test_Reached(cmd.at) || (g_testHold && !Test_IsTestCommand(cmd.text)))
            continue;
        if (cmd.every > 0.0)
            cmd.at.seconds += cmd.every;
        else
            cmd.done = 1;
        TESTLOG("CMD %s", cmd.text);
        OSD_Dispatch(cmd.text, true);
    }

    if (s_shot.seconds > 0.0 && !g_testHold && Test_Reached({ s_shotNext + s_shot.seconds, s_shot.fromStart }))
    {
        s_shotNext += s_shot.seconds;
        Test_Shot();
    }

    if (s_quit.seconds >= 0.0 && !s_quitDone && !g_testHold && Test_Reached(s_quit))
    {
        s_quitDone = 1;
        osdcmd_teststate(nullptr);
        TESTLOG("QUIT");
        g_quickExit = 1;
        G_GameExit();
    }

    busy = 0;
}
