//-------------------------------------------------------------------------
/*
Copyright (C) 2016 EDuke32 developers and contributors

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

#include "menus.h"

#include "al_midi.h"
#include "cheats.h"
#include "cmdline.h"
#include "communityapi.h"
#include "compat.h"
#include "baselayer.h"
#include "demo.h"
#include "duke3d.h"
#include "grpscan.h"
#include "in_android.h"
#include "input.h"
#include "kplib.h"
#include "config.h"
#include "osdcmds.h"
#include "savegame.h"
#include "screens.h"
#include "xxhash.h"
#include "music.h"
#include "sbar.h"
#include "joystick.h"
#include "dukematch.h"
#include "splitscreen.h"
#include "survival.h"

#ifdef EDUKE32_UWP
# include "sdl_inc.h"
#endif

// Desktop Windows only: the online updater, relaunching the exe and the WinMM MIDI
// device. None of these exist in the UWP (Xbox) build.
#if defined _WIN32 && !defined EDUKE32_UWP
# define SPLITSCREEN_DESKTOP_WIN32
#endif

#ifdef SPLITSCREEN_DESKTOP_WIN32
# include <cstdio>
#endif

EDUKE32_NORETURN void app_exit(int returnCode);

#ifndef __ANDROID__
droidinput_t droidinput;
#endif

// common positions
#define MENU_MARGIN_REGULAR 40
#define MENU_MARGIN_WIDE    32
#define MENU_MARGIN_CENTER  160
#define MENU_HEIGHT_CENTER  100

#define USERMAPENTRYLENGTH 25

static int32_t Menu_GetSelectedSimpleGameMode(void);
static int32_t Menu_GetSelectedSimpleLevel(void);
static MenuID_t Menu_GetPostEpisodeSimpleNewGameMenu(void);
static MenuID_t Menu_GetPostContentSimpleNewGameMenu(int32_t addonNum);
static int32_t Menu_GetEpisodeMenuEntryCount(int32_t showUserMap);
static int32_t Menu_GetEpisodeMenuStyleEntryCount(int32_t showUserMap);
static void Menu_SetEpisodeStyleOffset(int32_t entryCount);
static void Menu_CommitPendingSimpleGameState(void);
static void Menu_PopulateSimpleLevelMenu(int32_t volumeIndex);
static void Menu_PopulateReplayLevelMenu(void);
static void Menu_DrawReplayLevelDetails(vec2_t const origin);
static int32_t Menu_MoveReplayLevelSelection(int32_t direction);
static int32_t Menu_CanUseReplayLevels(void);
static void Menu_RecordReplayLevelReached(int32_t volumeIndex, int32_t levelIndex);
static int32_t Menu_GetReplayLevelReached(int32_t volumeIndex);
static void Menu_RecordReplayLevelProgress(int32_t volumeIndex, int32_t levelIndex, int32_t secrets, int32_t maxSecrets);
static void Menu_RecordReplayLevelCompleted(int32_t volumeIndex, int32_t levelIndex);
static void Menu_SelectFirstEpisodeOfCurrentContent(void);
static int32_t Menu_GetSkillSound(int32_t skillIndex);
static void Menu_RefreshSkillMenuNames(void);
static void Menu_StartConfiguredGame(int32_t skillIndex, int32_t skillSound);
static void Menu_StartGameWithoutSkill(void);
static void Menu_StartReplayLevel(void);
static void Menu_StartDukeMatchGame(void);
static void Menu_StartSurvivalGame(void);
static void Menu_PlaceLevelSetupRows(MenuMenu_t *menu, MenuEntry_t *mapEntry, MenuEntry_t *startEntry);
static void Menu_DrawLevelSetup(vec2_t origin, int32_t mapNum);
static void Menu_LevelSetupInput(MenuEntry_t *mapEntry);
static int32_t g_levelSetupStartClock;
static void Menu_GetCurrentCampaignSecrets(int32_t *secrets, int32_t *maxSecrets);
#ifdef SPLITSCREEN_DESKTOP_WIN32
static void Menu_StartSplitScreenUpdateCheck(void);
static void Menu_InstallSplitScreenUpdate(void);
static void Menu_UpdateSplitScreenUpdateCheck(void);
#endif

int32_t m_mouselastactivity;
#if !defined EDUKE32_TOUCH_DEVICES
int32_t m_mousewake_watchpoint, m_menuchange_watchpoint;
#endif
int32_t m_mousecaught;
static int32_t m_suppressSyntheticMouseClickFrames;
static vec2_t m_prevmousepos, m_mousepos, m_mousedownpos;
static int32_t Menu_MouseOutsideBounds(vec2_t const *pos, int32_t x, int32_t y, int32_t width, int32_t height);

static FORCE_INLINE void Menu_StartTextInput()
{
    KB_FlushKeyboardQueue();
    KB_ClearKeysDown();
#if (defined EDUKE32_TOUCH_DEVICES || defined EDUKE32_UWP) && defined SDL_MAJOR_VERSION && SDL_MAJOR_VERSION >= 2
# if defined __ANDROID__
    AndroidShowKeyboard(1);
# else
    SDL_StartTextInput();
# endif
#endif
}

static FORCE_INLINE void Menu_StopTextInput()
{
#if (defined EDUKE32_TOUCH_DEVICES || defined EDUKE32_UWP) && defined SDL_MAJOR_VERSION && SDL_MAJOR_VERSION >= 2
# if defined __ANDROID__
    AndroidShowKeyboard(0);
# else
    SDL_StopTextInput();
# endif
#endif
}

static FORCE_INLINE void rotatesprite_ybounds(int32_t sx, int32_t sy, int32_t z, int16_t a, int16_t picnum, int8_t dashade, char dapalnum, int32_t dastat, int32_t ydim_upper, int32_t ydim_lower)
{
    rotatesprite_(sx, sy, z, a, picnum, dashade, dapalnum, dastat, 0, 0, 0, ydim_upper, xdim-1, ydim_lower);
}

static void mgametext(int32_t x, int32_t y, char const * t)
{
    G_ScreenText(MF_Bluefont.tilenum, x, y, MF_Bluefont.zoom, 0, 0, t, 0, MF_Bluefont.pal, g_textstat, 0, MF_Bluefont.emptychar.x, MF_Bluefont.emptychar.y, MF_Bluefont.between.x, MF_Bluefont.between.y, MF_Bluefont.textflags, 0, 0, xdim-1, ydim-1);
}

static vec2_t mgametextcenterat(int32_t x, int32_t y, char const * t, int32_t f = 0)
{
    return G_ScreenText(MF_Bluefont.tilenum, x, y, MF_Bluefont.zoom, 0, 0, t, 0, MF_Bluefont.pal, g_textstat, 0, MF_Bluefont.emptychar.x, MF_Bluefont.emptychar.y, MF_Bluefont.between.x, MF_Bluefont.between.y, MF_Bluefont.textflags|f|TEXT_XCENTER, 0, 0, xdim-1, ydim-1);
}
static vec2_t mgametextcenter(int32_t x, int32_t y, char const * t, int32_t f = 0)
{
    return mgametextcenterat((MENU_MARGIN_CENTER<<16) + x, y, t, f);
}

#define mminitext(x,y,t,p) minitext_(x, y, t, 0, p, g_textstat|ROTATESPRITE_FULL16)
#define mmenutext menutext

#ifndef EDUKE32_STANDALONE
static void shadowminitext(int32_t x, int32_t y, const char *t, int32_t p)
{
    G_ScreenTextShadow(1, 1, 4, MF_Minifont.tilenum, x, y, MF_Minifont.zoom, 0, 0, t, 0, p, g_textstat, 0, MF_Minifont.emptychar.x, MF_Minifont.emptychar.y, MF_Minifont.between.x, MF_Minifont.between.y, MF_Minifont.textflags, 0, 0, xdim-1, ydim-1);
}
#endif
static void creditsminitext(int32_t x, int32_t y, const char *t, int32_t p)
{
    G_ScreenTextShadow(1, 1, 4, MF_Minifont.tilenum, x, y, MF_Minifont.zoom, 0, 0, t, 0, p, g_textstat, 0, MF_Minifont.emptychar.x, MF_Minifont.emptychar.y, MF_Minifont.between.x, MF_Minifont.between.y, MF_Minifont.textflags|TEXT_XCENTER, 0, 0, xdim-1, ydim-1);
}

#pragma pack(push,1)
static savehead_t savehead;
#pragma pack(pop)
static int32_t saveheadAddon;  // the add-on of Load Game's selected save

static void Menu_DrawBackground(const vec2_t origin)
{
    rotatesprite_fs(origin.x + (MENU_MARGIN_CENTER<<16), origin.y + (100<<16), 65536L,0,MENUSCREEN,16,0,10+64);
}

static int32_t Menu_GetPendingSimpleGameMode(void);

static constexpr int32_t const TopBarY = 19<<16;

static void Menu_DrawTopBar(const vec2_t origin)
{
    if ((G_GetLogoFlags() & LOGO_NOTITLEBAR) == 0)
        rotatesprite_fs(origin.x + (MENU_MARGIN_CENTER<<16), origin.y + TopBarY, MF_Redfont.cursorScale, 0,MENUBAR,16,0,10);
}

static void Menu_DrawTopBarCaption(const char *caption, const vec2_t origin)
{
    static char t[128];
    size_t const srclen = strlen(caption);
    size_t const dstlen = min(srclen, ARRAY_SIZE(t)-1);
    memcpy(t, caption, dstlen);
    t[dstlen] = '\0';
    char *p = &t[dstlen-1];
    if (*p == ':')
    {
        char const * const newcaption = localeLookup(t);
        if (newcaption != t)
        {
            size_t const newsrclen = strlen(newcaption);
            size_t const newdstlen = min(newsrclen, ARRAY_SIZE(t)-1);
            memcpy(t, newcaption, newdstlen);
            t[newdstlen] = '\0';
            char * newp = &t[newdstlen-1];
            if (*newp == ':')
                *newp = '\0';
        }
        else
        {
            *p = '\0';
        }
    }
    captionmenutext(origin.x + (MENU_MARGIN_CENTER<<16), origin.y + TopBarY, t);
}

static FORCE_INLINE int32_t Menu_CursorShade(void)
{
    return VM_OnEventWithReturn(EVENT_MENUCURSORSHADE, -1, myconnectindex, 4-(sintable[(timer120()<<4)&2047]>>11));
}
static void Menu_DrawCursorCommon(int32_t x, int32_t y, int32_t z, int32_t picnum, int32_t ydim_upper = 0, int32_t ydim_lower = ydim-1)
{
    rotatesprite_(x, y, z, 0, picnum, Menu_CursorShade(), 0, 2|8, 0, 0, 0, ydim_upper, xdim-1, ydim_lower);
}
static void Menu_DrawCursorLeft(int32_t x, int32_t y, int32_t z)
{
    if (FURY) return;
    Menu_DrawCursorCommon(x, y, z, VM_OnEventWithReturn(EVENT_MENUCURSORLEFT, -1, myconnectindex, SPINNINGNUKEICON+((timer120()>>3)%7)));
}
static void Menu_DrawCursorRight(int32_t x, int32_t y, int32_t z)
{
    if (FURY) return;
    Menu_DrawCursorCommon(x, y, z, VM_OnEventWithReturn(EVENT_MENUCURSORRIGHT, -1, myconnectindex, SPINNINGNUKEICON+6-((6+(timer120()>>3))%7)));
}
static void Menu_DrawCursorTextTile(int32_t x, int32_t y, int32_t h, int32_t picnum, vec2_16_t const & siz, int32_t ydim_upper = 0, int32_t ydim_lower = ydim-1)
{
    vec2_t const adjsiz = { (siz.x>>1)<<16, siz.y<<16 };
    Menu_DrawCursorCommon(x + scale(adjsiz.x, h, adjsiz.y), y, divscale16(h, adjsiz.y), picnum, ydim_upper, ydim_lower);
}
static void Menu_DrawCursorText(int32_t x, int32_t y, int32_t h, int32_t ydim_upper = 0, int32_t ydim_lower = ydim-1)
{
    vec2_16_t const & siz = tilesiz[SPINNINGNUKEICON];

    if (FURY || siz.x == 0)
    {
        Menu_DrawCursorTextTile(x, y, h, SMALLFNTCURSOR, tilesiz[SMALLFNTCURSOR], ydim_upper, ydim_lower);
        return;
    }

    Menu_DrawCursorTextTile(x, y, h, SPINNINGNUKEICON+((timer120()>>3)%7), siz, ydim_upper, ydim_lower);
}


static uint16_t g_oldSaveCnt;




/*
All MAKE_* macros are generally for the purpose of keeping state initialization
separate from actual data. Alternatively, they can serve to factor out repetitive
stuff and keep the important bits from getting lost to our eyes.

They serve as a stand-in for C++ default value constructors, since this was written
when the codebase still used C89.

Note that I prefer to include a space on the inside of the macro parentheses, since
they effectively stand in for curly braces as struct initializers.
*/


MenuGameplayEntry g_MenuGameplayEntries[MAXMENUGAMEPLAYENTRIES];

// common font types
// tilenums are set after namesdyn runs

//                                      emptychar x,y       between x,y         zoom                cursorLeft          cursorCenter        cursorScale         textflags
//                                      tilenum             shade_deselected    shade_disabled      pal                 pal_selected        pal_deselected      pal_disabled
MenuFont_t MF_Redfont =               { { 5<<16, 15<<16 },  { 0, 0 }, 0,        65536,              20<<16,             110<<16,            65536,              TEXT_BIGALPHANUM | TEXT_UPPERCASE,
                                        -1,                 10,                 0,                  0,                  0,                  0,                  1,
                                        0,                  0,                  1 };
static MenuFont_t MF_RedfontBlue =    { { 5<<16, 15<<16 },  { 0, 0 }, 0,        65536,              20<<16,             110<<16,            65536,              TEXT_BIGALPHANUM | TEXT_UPPERCASE,
                                        -1,                 10,                 0,                  16,                 16,                 16,                 16,
                                        16,                 16,                 16 };
MenuFont_t MF_Bluefont =              { { 5<<16, 7<<16 },   { 0, 0 }, 0,        65536,              10<<16,             110<<16,            32768,              0,
                                        -1,                 10,                 0,                  0,                  10,                 10,                 16,
                                        0,                  0,                  16 };
MenuFont_t MF_Minifont =              { { 4<<16, 5<<16 },   { 1<<16, 1<<16 },0, 65536,              10<<16,             110<<16,            32768,              0,
                                        -1,                 10,                 0,                  0,                  2,                  2,                  0,
                                        0,                  0,                  16 };


static MenuMenuFormat_t MMF_Top_Main =             { {  MENU_MARGIN_CENTER<<16, 55<<16, }, -(170<<16) };
static MenuMenuFormat_t MMF_Top_MainInGame =       { {  MENU_MARGIN_CENTER<<16, 59<<16, }, 190<<16 };
static MenuMenuFormat_t MMF_Top_Episode =          { {  MENU_MARGIN_CENTER<<16, 48<<16, }, -(190<<16) };
static MenuMenuFormat_t MMF_Top_ExtraContent =     { {  MENU_MARGIN_CENTER<<16, 68<<16, }, -(190<<16) };
static MenuMenuFormat_t MMF_Top_LevelSelect =      { {  MENU_MARGIN_CENTER<<16, 50<<16, }, 186<<16 };
static MenuMenuFormat_t MMF_Top_LevelReplay =      { {  MENU_MARGIN_CENTER<<16, 163<<16, }, 178<<16 };
static MenuMenuFormat_t MMF_Top_NewGameCustom =    { {  MENU_MARGIN_CENTER<<16, 48<<16, }, -(190<<16) };
static MenuMenuFormat_t MMF_Top_NewGameCustomSub = { {  MENU_MARGIN_CENTER<<16, 48<<16, }, -(190<<16) };
static MenuMenuFormat_t MMF_Top_NewGameCustomL3 =  { {  MENU_MARGIN_CENTER<<16, 48<<16, }, -(190<<16) };
static MenuMenuFormat_t MMF_Top_Skill =            { {  MENU_MARGIN_CENTER<<16, 58<<16, }, -(190<<16) };
static MenuMenuFormat_t MMF_Top_GameModeCentered = { {  MENU_MARGIN_CENTER<<16, 70<<16, }, -(202<<16) };
static MenuMenuFormat_t MMF_Top_Options =          { {  MENU_MARGIN_CENTER<<16, 38<<16, }, -(190<<16) };
static MenuMenuFormat_t MMF_Top_OptionsCentered =  { {  MENU_MARGIN_CENTER<<16, 50<<16, }, -(202<<16) };
static MenuMenuFormat_t MMF_Top_Joystick_Network = { {  MENU_MARGIN_CENTER<<16, 70<<16, }, -(190<<16) };
static MenuMenuFormat_t MMF_BigOptions =           { {    MENU_MARGIN_WIDE<<16, 38<<16, }, -(190<<16) };
static MenuMenuFormat_t MMF_BigOptionsCentered =   { {    MENU_MARGIN_WIDE<<16, 58<<16, },  (170<<16) };
#ifdef USE_OPENGL
static MenuMenuFormat_t MMF_BigOptionsScrolling =  { {    MENU_MARGIN_WIDE<<16, 38<<16, },  (187<<16) };
#endif
static MenuMenuFormat_t MMF_SmallOptions =         { {    MENU_MARGIN_WIDE<<16, 37<<16, },    170<<16 };
static MenuMenuFormat_t MMF_Macros =               { {                  26<<16, 40<<16, },    160<<16 };
static MenuMenuFormat_t MMF_SmallOptionsNarrow  =  { { MENU_MARGIN_REGULAR<<16, 38<<16, }, -(190<<16) };
static MenuMenuFormat_t MMF_KeyboardSetupFuncs =   { {                  50<<16, 34<<16, },    183<<16 };
static MenuMenuFormat_t MMF_MouseJoySetupBtns =    { {                  76<<16, 34<<16, },    183<<16 };
static MenuMenuFormat_t MMF_FuncList =             { {                 100<<16, 51<<16, },    152<<16 };
static MenuMenuFormat_t MMF_ColorCorrect =         { {    MENU_MARGIN_WIDE<<16, 86<<16, },    190<<16 };
static MenuMenuFormat_t MMF_BigSliders =           { {    MENU_MARGIN_WIDE<<16, 37<<16, },    190<<16 };
static constexpr int32_t SAVELOAD_LAYOUT_YSHIFT = -8;
static MenuMenuFormat_t MMF_LoadSave =             { {                 200<<16, (49+SAVELOAD_LAYOUT_YSHIFT)<<16, },    180<<16 };
static MenuMenuFormat_t MMF_NetSetup =             { {                  36<<16, 38<<16, },    190<<16 };
static MenuMenuFormat_t MMF_FileSelectLeft =       { {                  40<<16, 45<<16, },    162<<16 };
static MenuMenuFormat_t MMF_FileSelectRight =      { {                 164<<16, 45<<16, },    162<<16 };

static MenuEntryFormat_t MEF_Null =             {     0,      0,          0 };
static MenuEntryFormat_t MEF_MainMenu =         { 4<<16,      0,          0 };
static MenuEntryFormat_t MEF_OptionsMenu =      { 7<<16,      0,          0 };
static MenuEntryFormat_t MEF_LeftMenu =         { 7<<16,      0,    120<<16 };
static MenuEntryFormat_t MEF_CenterMenu =       { 7<<16,      0,          0 };
static MenuEntryFormat_t MEF_LevelSelect =      { 10<<16,     0,          0 };
static MenuEntryFormat_t MEF_LevelReplay =      { 4<<16,      0,    126<<16 };
static MenuEntryFormat_t MEF_BigOptions_Apply = { 4<<16, 16<<16, -(260<<16) };
static MenuEntryFormat_t MEF_BigOptionsRt =     { 4<<16,      0, -(260<<16) };
static MenuEntryFormat_t MEF_BigOptionsRtSections = { 3<<16,      0, -(260<<16) };
#if !defined EDUKE32_STANDALONE && !defined EDUKE32_ANDROID_MENU
static MenuEntryFormat_t MEF_SmallOptions =     { 1<<16,      0, -(260<<16) };
#endif
static MenuEntryFormat_t MEF_BigCheats =        { 3<<16,      0, -(260<<16) };
static MenuEntryFormat_t MEF_Cheats =           { 2<<16,      0, -(260<<16) };
static MenuEntryFormat_t MEF_PlayerNarrow =     { 1<<16,      0,    132<<16 };
static MenuEntryFormat_t MEF_Macros =           { 2<<16,     -1,    268<<16 };
static MenuEntryFormat_t MEF_VideoSetup =       { 4<<16,      0,    168<<16 };
static MenuEntryFormat_t MEF_VideoSetup_Apply = { 4<<16, 16<<16,    168<<16 };
static MenuEntryFormat_t MEF_KBFuncList =       { 3<<16,      0, -(225<<16) };
static MenuEntryFormat_t MEF_FuncList =         { 3<<16,      0, -(170<<16) };
static MenuEntryFormat_t MEF_BigSliders =       { 2<<16,      0, -(260<<16) };
static MenuEntryFormat_t MEF_LoadSave =         { 2<<16,     -1,     78<<16 };
static MenuEntryFormat_t MEF_NetSetup =         { 4<<16,      0,    112<<16 };
static MenuEntryFormat_t MEF_NetSetup_Confirm = { 4<<16, 16<<16,    112<<16 };

// common menu option sets
#define MAKE_MENUOPTIONSET(optionNames, optionValues, features) { optionNames, optionValues, &MMF_FuncList, &MEF_FuncList, &MF_Minifont, ARRAY_SIZE(optionNames), -1, 0, features }
#define MAKE_MENUOPTIONSETDYN(optionNames, optionValues, numOptions, features) { optionNames, optionValues, &MMF_FuncList, &MEF_FuncList, &MF_Minifont, numOptions, -1, 0, features }
#define MAKE_MENUOPTIONSETNULL { NULL, NULL, &MMF_FuncList, &MEF_FuncList, &MF_Minifont, 0, -1, 0, 0 }

static char const *MEOSN_OffOn[] = { "Off", "On", };
static MenuOptionSet_t MEOS_OffOn = MAKE_MENUOPTIONSET( MEOSN_OffOn, NULL, 0x3 );
static char const *MEOSN_OnOff[] = { "On", "Off", };
static MenuOptionSet_t MEOS_OnOff = MAKE_MENUOPTIONSET( MEOSN_OnOff, NULL, 0x3 );
static char const *MEOSN_NoYes[] = { "No", "Yes", };
static MenuOptionSet_t MEOS_NoYes = MAKE_MENUOPTIONSET( MEOSN_NoYes, NULL, 0x3 );
static char const *MEOSN_YesNo[] = { "Yes", "No", };
static MenuOptionSet_t MEOS_YesNo = MAKE_MENUOPTIONSET( MEOSN_YesNo, NULL, 0x3 );

static char MenuGameFuncs[NUMGAMEFUNCTIONS][MAXGAMEFUNCLEN];
static char const *MenuGameFuncNone = "  -None-";
static char const *MEOSN_Gamefuncs[NUMGAMEFUNCTIONS+1];
static int32_t MEOSV_Gamefuncs[NUMGAMEFUNCTIONS+1];
static MenuOptionSet_t MEOS_Gamefuncs = MAKE_MENUOPTIONSET( MEOSN_Gamefuncs, MEOSV_Gamefuncs, 0x1 );

int32_t cvar_kbo_type = 1;
int32_t cvar_kbconfirm = 1;

static int g_lookAxis = -1;
static int g_turnAxis = -1;
static int32_t g_menuJoystickController = 0;
static int32_t g_menuPlayerSetupPlayer = 0;
static int32_t g_developerMode = 0;
static int32_t g_developerModeToggleHeld = 0;

/*
MenuEntry_t is passed in arrays of pointers so that the callback function
that is called when an entry is modified or activated can test equality of the current
entry pointer directly against the known ones, instead of relying on an ID number.

That way, individual menu entries can be ifdef'd out painlessly.
*/

static MenuLink_t MEO_NULL = { MENU_NULL, MA_None, };
static const char* MenuCustom = "CVAR";

#define MAKE_MENUSTRING(...) { NULL, __VA_ARGS__, }
#define MAKE_MENUOPTION(...) { __VA_ARGS__, -1, }
#define MAKE_MENURANGE(...) { __VA_ARGS__, }
#define MAKE_MENUENTRY(...) { __VA_ARGS__, 0, 0, 0, }


#define MAKE_SPACER( EntryName, Height ) \
static MenuSpacer_t MEO_ ## EntryName = { Height };

MAKE_SPACER( Space2, 2<<16 ); // bigoptions
MAKE_SPACER( Space4, 4<<16 ); // usermap, smalloptions, anything else non-top
MAKE_SPACER( Space6, 6<<16 ); // videosetup
MAKE_SPACER( Space8, 8<<16 ); // colcorr, redslide

MAKE_SPACER( Space12, 12<<16 );
MAKE_SPACER( Space16, 16<<16 );

static MenuEntry_t ME_Space2_Redfont = MAKE_MENUENTRY( NULL, &MF_Redfont, &MEF_Null, &MEO_Space2, Spacer );
static MenuEntry_t ME_Space4_Bluefont = MAKE_MENUENTRY( NULL, &MF_Bluefont, &MEF_Null, &MEO_Space4, Spacer );
static MenuEntry_t ME_Space4_Redfont = MAKE_MENUENTRY( NULL, &MF_Redfont, &MEF_Null, &MEO_Space4, Spacer );
#ifndef EDUKE32_RETAIL_MENU
static MenuEntry_t ME_Space8_Bluefont = MAKE_MENUENTRY( NULL, &MF_Bluefont, &MEF_Null, &MEO_Space8, Spacer );
#endif
static MenuEntry_t ME_Space6_Redfont = MAKE_MENUENTRY( NULL, &MF_Redfont, &MEF_Null, &MEO_Space6, Spacer );
static MenuEntry_t ME_Space8_Redfont = MAKE_MENUENTRY( NULL, &MF_Redfont, &MEF_Null, &MEO_Space8, Spacer );

#define MAKE_MENU_TOP_ENTRYLINK( Title, Format, EntryName, LinkID ) \
static MenuLink_t MEO_ ## EntryName = { LinkID, MA_Advance, };\
static MenuEntry_t ME_ ## EntryName = MAKE_MENUENTRY( Title, &MF_Redfont, &Format, &MEO_ ## EntryName, Link )

static char const s_NewGame[] = "New Game";
static char const s_SaveGame[] = "Save Game";
static char const s_LoadGame[] = "Load Game";
static char const s_Continue[] = "Continue";
static char const s_Options[] = "Options";
static char const s_Credits[] = "Credits";

MAKE_MENU_TOP_ENTRYLINK( s_NewGame, MEF_MainMenu, MAIN_NEWGAME, MENU_GAMEMODE );
#ifdef EDUKE32_RETAIL_MENU
MAKE_MENU_TOP_ENTRYLINK( "Resume Game", MEF_MainMenu, MAIN_RESUMEGAME, MENU_CLOSE );
#endif
MAKE_MENU_TOP_ENTRYLINK( s_NewGame, MEF_MainMenu, MAIN_NEWGAME_INGAME, MENU_GAMEMODE );
static MenuLink_t MEO_MAIN_NEWGAME_NETWORK = { MENU_NETWORK, MA_Advance, };
MAKE_MENU_TOP_ENTRYLINK( s_SaveGame, MEF_MainMenu, MAIN_SAVEGAME, MENU_SAVE );
MAKE_MENU_TOP_ENTRYLINK( s_LoadGame, MEF_MainMenu, MAIN_LOADGAME, MENU_LOAD );
MAKE_MENU_TOP_ENTRYLINK( "Levels", MEF_MainMenu, MAIN_LEVELS, MENU_LEVELREPLAY );
MAKE_MENU_TOP_ENTRYLINK( s_Options, MEF_MainMenu, MAIN_OPTIONS, MENU_OPTIONS );
#ifdef EDUKE32_STANDALONE
MAKE_MENU_TOP_ENTRYLINK( "Read me!", MEF_MainMenu, MAIN_HELP, MENU_STORY );
#else
MAKE_MENU_TOP_ENTRYLINK("Help", MEF_MainMenu, MAIN_HELP, MENU_STORY);
#endif
#ifndef EDUKE32_RETAIL_MENU
MAKE_MENU_TOP_ENTRYLINK( s_Credits, MEF_MainMenu, MAIN_CREDITS, MENU_CREDITS );
#endif
MAKE_MENU_TOP_ENTRYLINK( "Main Menu", MEF_MainMenu, MAIN_QUITTOTITLE, MENU_NULL );
MAKE_MENU_TOP_ENTRYLINK( "Quit", MEF_MainMenu, MAIN_QUIT, MENU_QUIT );
#ifndef EDUKE32_RETAIL_MENU
MAKE_MENU_TOP_ENTRYLINK( "Quit Game", MEF_MainMenu, MAIN_QUITGAME, MENU_QUIT );
#endif

static MenuEntry_t *MEL_MAIN[] = {
    &ME_MAIN_NEWGAME,
    &ME_MAIN_LOADGAME,
    &ME_MAIN_OPTIONS,
    &ME_MAIN_HELP,
#ifndef EDUKE32_RETAIL_MENU
    &ME_MAIN_CREDITS,
#endif
    &ME_MAIN_QUIT,
};

static MenuEntry_t *MEL_MAIN_INGAME[] = {
    &ME_MAIN_LEVELS,
#ifdef EDUKE32_RETAIL_MENU
    &ME_MAIN_RESUMEGAME,
#else
    &ME_MAIN_NEWGAME_INGAME,
#endif
    &ME_MAIN_SAVEGAME,
    &ME_MAIN_LOADGAME,
    &ME_MAIN_OPTIONS,
    &ME_MAIN_QUITTOTITLE,
#ifndef EDUKE32_RETAIL_MENU
    &ME_MAIN_QUITGAME,
#endif
};

static MenuLink_t MEO_GAMEMODE_SINGLE = { MENU_SKILL, MA_Advance, };
static MenuLink_t MEO_GAMEMODE_COOPERATIVE = { MENU_PLAYERCOUNT, MA_Advance, };
static MenuLink_t MEO_GAMEMODE_DUKEMATCH = { MENU_DUKEMATCHSETUP, MA_Advance, };
static MenuLink_t MEO_GAMEMODE_SURVIVAL = { MENU_SURVIVALSETUP, MA_Advance, };
static MenuEntry_t ME_GAMEMODE_SINGLE = MAKE_MENUENTRY( "Single Player", &MF_Redfont, &MEF_CenterMenu, &MEO_GAMEMODE_SINGLE, Link );
static MenuEntry_t ME_GAMEMODE_COOPERATIVE = MAKE_MENUENTRY( "Cooperative", &MF_Redfont, &MEF_CenterMenu, &MEO_GAMEMODE_COOPERATIVE, Link );
static MenuEntry_t ME_GAMEMODE_DUKEMATCH = MAKE_MENUENTRY( "Duke Match", &MF_Redfont, &MEF_CenterMenu, &MEO_GAMEMODE_DUKEMATCH, Link );
static MenuEntry_t ME_GAMEMODE_SURVIVAL = MAKE_MENUENTRY( "Survival", &MF_Redfont, &MEF_CenterMenu, &MEO_GAMEMODE_SURVIVAL, Link );
static MenuEntry_t *MEL_GAMEMODE[] = {
    &ME_GAMEMODE_SINGLE,
    &ME_GAMEMODE_COOPERATIVE,
    &ME_GAMEMODE_DUKEMATCH,
    &ME_GAMEMODE_SURVIVAL,
};

static MenuLink_t MEO_PLAYERCOUNT_2 = { MENU_SKILL, MA_Advance, };
static MenuLink_t MEO_PLAYERCOUNT_3 = { MENU_SKILL, MA_Advance, };
static MenuLink_t MEO_PLAYERCOUNT_4 = { MENU_SKILL, MA_Advance, };
static MenuEntry_t ME_PLAYERCOUNT_2 = MAKE_MENUENTRY( "2 Players", &MF_Redfont, &MEF_CenterMenu, &MEO_PLAYERCOUNT_2, Link );
static MenuEntry_t ME_PLAYERCOUNT_3 = MAKE_MENUENTRY( "3 Players", &MF_Redfont, &MEF_CenterMenu, &MEO_PLAYERCOUNT_3, Link );
static MenuEntry_t ME_PLAYERCOUNT_4 = MAKE_MENUENTRY( "4 Players", &MF_Redfont, &MEF_CenterMenu, &MEO_PLAYERCOUNT_4, Link );
static MenuEntry_t *MEL_PLAYERCOUNT[] = {
    &ME_PLAYERCOUNT_2,
    &ME_PLAYERCOUNT_3,
    &ME_PLAYERCOUNT_4,
};

// Episode and Skill will be dynamically generated after CONs are parsed
static constexpr int32_t MENU_ADDON_EPISODE_COUNT = 3;

typedef struct MenuAddonEpisode_t
{
    char const *name;
    char const *requiredFile;
    char const * const *filenames;
    int32_t filenameCount;
    int32_t addonNum;
    int32_t const *crcs;
    int32_t crcCount;
} MenuAddonEpisode_t;

static char const * const Menu_DukeDCFilenames[] = { "DUKEDC.GRP", "dukedc.grp" };
static char const * const Menu_CaribbeanFilenames[] = { "VACATION.GRP", "vacation.grp" };
static char const * const Menu_CaribbeanCompanionFilenames[] = { "VACATION.PRG", "vacation.prg", "VACATION.CON", "vacation.con" };
static char const * const Menu_NuclearWinterFilenames[] = { "NWINTER.GRP", "nwinter.grp" };
static char const * const Menu_BaseSkillNames[] = { "PIECE OF CAKE", "LET'S ROCK", "COME GET SOME", "DAMN I'M GOOD" };
static char const * const Menu_CaribbeanSkillNames[] = { "LOW TIDE", "MAKIN' WAVES", "BIG KAHUNA", "TSUNAMI" };

static int32_t const Menu_DukeDCCrcs[] = { DUKEDC_CRC, DUKEDCPP_CRC, DUKEDC13_CRC, (int32_t)0x39A692BF, (int32_t)0xC63B6A8B };
static int32_t const Menu_CaribbeanCrcs[] = { DUKECB_CRC, VACA15_CRC, VACAPP_CRC, VACA13_CRC, (int32_t)0x65B5F690, (int32_t)0x64CF2351 };
static int32_t const Menu_NuclearWinterCrcs[] = { DUKENW_CRC, (int32_t)0xC7EFBFA9 };

static MenuAddonEpisode_t const Menu_AddonEpisodes[MENU_ADDON_EPISODE_COUNT] =
{
    { "Duke it out in D.C.", "DUKEDC.GRP", Menu_DukeDCFilenames, (int32_t)ARRAY_SIZE(Menu_DukeDCFilenames), ADDON_DUKEDC, Menu_DukeDCCrcs, (int32_t)ARRAY_SIZE(Menu_DukeDCCrcs) },
    { "Duke Caribbean", "a complete VACATION.GRP", Menu_CaribbeanFilenames, (int32_t)ARRAY_SIZE(Menu_CaribbeanFilenames), ADDON_CARIBBEAN, Menu_CaribbeanCrcs, (int32_t)ARRAY_SIZE(Menu_CaribbeanCrcs) },
    { "Duke: Nuclear Winter", "NWINTER.GRP", Menu_NuclearWinterFilenames, (int32_t)ARRAY_SIZE(Menu_NuclearWinterFilenames), ADDON_NWINTER, Menu_NuclearWinterCrcs, (int32_t)ARRAY_SIZE(Menu_NuclearWinterCrcs) },
};

static MenuLink_t MEO_EPISODE = { MENU_LEVELSELECT, MA_Advance, };
static MenuLink_t MEO_EPISODE_SHAREWARE = { MENU_BUYDUKE, MA_Advance, };
static MenuEntry_t ME_EPISODE_TEMPLATE = MAKE_MENUENTRY( NULL, &MF_Redfont, &MEF_CenterMenu, &MEO_EPISODE, Link );
static MenuLink_t MEO_EPISODE_BASEGAME = { MENU_SKILL, MA_Advance, };
static MenuEntry_t ME_EPISODE_BASEGAME = MAKE_MENUENTRY( "Main Campaign", &MF_Redfont, &MEF_CenterMenu, &MEO_EPISODE_BASEGAME, Link );
static MenuLink_t MEO_EPISODE_EXTRACONTENT = { MENU_EXTRACONTENT, MA_Advance, };
static MenuEntry_t ME_EPISODE_EXTRACONTENT = MAKE_MENUENTRY( "Extra Content", &MF_Redfont, &MEF_CenterMenu, &MEO_EPISODE_EXTRACONTENT, Link );
static MenuEntry_t ME_EPISODE[MAXVOLUMES];
static MenuLink_t MEO_ADDON_EPISODE[MENU_ADDON_EPISODE_COUNT];
static MenuEntry_t ME_ADDON_EPISODE[MENU_ADDON_EPISODE_COUNT];
static int32_t g_addonEpisodeAvailable[MENU_ADDON_EPISODE_COUNT];
static char g_addonEpisodeMessage[256];
static int32_t g_addonMessageWaitForInputRelease = 0;
static MenuLink_t MEO_EPISODE_USERMAP = { MENU_USERMAP, MA_Advance, };
static MenuEntry_t ME_EPISODE_USERMAP = MAKE_MENUENTRY( "User Map", &MF_Redfont, &MEF_CenterMenu, &MEO_EPISODE_USERMAP, Link );
static MenuEntry_t *MEL_EPISODE[MAXVOLUMES + MENU_ADDON_EPISODE_COUNT + 3]; // spacers, add-ons, and User Map
static MenuEntry_t *MEL_EXTRACONTENT[MENU_ADDON_EPISODE_COUNT];
static MenuLink_t MEO_LEVEL = { MENU_SKILL, MA_Advance, };
static MenuEntry_t ME_LEVEL_TEMPLATE = MAKE_MENUENTRY( NULL, &MF_Redfont, &MEF_LevelSelect, &MEO_LEVEL, Link );
static MenuEntry_t ME_LEVEL[MAXLEVELS];
static MenuEntry_t *MEL_LEVEL[MAXLEVELS];
static int32_t g_simpleLevelIndices[MAXLEVELS];
static MenuLink_t MEO_REPLAY_LEVEL_GOTO = { MENU_LEVELREPLAYVERIFY, MA_Advance, };
static MenuEntry_t ME_REPLAY_LEVEL_GOTO = MAKE_MENUENTRY( "Go To Level", &MF_Redfont, &MEF_CenterMenu, &MEO_REPLAY_LEVEL_GOTO, Link );
static MenuEntry_t *MEL_REPLAY_LEVEL[] = { &ME_REPLAY_LEVEL_GOTO };
static char g_replayLevelNames[MAXVOLUMES * MAXLEVELS][96];
static int32_t g_replayLevelVolumes[MAXVOLUMES * MAXLEVELS];
static int32_t g_replayLevelIndices[MAXVOLUMES * MAXLEVELS];
static int32_t g_replayLevelSecrets[MAXVOLUMES * MAXLEVELS];
static int32_t g_replayLevelMaxSecrets[MAXVOLUMES * MAXLEVELS];
static int32_t g_replayLevelBestTimes[MAXVOLUMES * MAXLEVELS];
static int32_t g_replayLevelCount = 0;
static int32_t g_replayLevelSelectedIndex = 0;
static int32_t g_replayLevelSecretTotalCacheAddon = INT32_MIN;
static int32_t g_replayLevelSecretTotalCache[MAXVOLUMES * MAXLEVELS];
static int32_t g_replayLevelReachedAddon = INT32_MIN;
static int32_t g_replayLevelReached[MAXVOLUMES];
static int32_t g_replayCampaignProgressAddon = INT32_MIN;
static int32_t g_replayLevelPlayed[MAXVOLUMES * MAXLEVELS];
static int32_t g_replayLevelCompleted[MAXVOLUMES * MAXLEVELS];
static int32_t g_replayLevelCampaignSecrets[MAXVOLUMES * MAXLEVELS];
static int32_t g_replayLevelCampaignMaxSecrets[MAXVOLUMES * MAXLEVELS];

static MenuLink_t MEO_NEWGAMECUSTOM_TEMPLATE = { MENU_NEWGAMECUSTOMSUB, MA_Advance, };
static MenuLink_t MEO_NEWGAMECUSTOM[MAXMENUGAMEPLAYENTRIES];
static MenuLink_t MEO_NEWGAMECUSTOMSUB_TEMPLATE = { MENU_NEWGAMECUSTOML3, MA_Advance, };
static MenuLink_t MEO_NEWGAMECUSTOMSUB[MAXMENUGAMEPLAYENTRIES][MAXMENUGAMEPLAYENTRIES];
MenuEntry_t ME_NEWGAMECUSTOMENTRIES[MAXMENUGAMEPLAYENTRIES];
MenuEntry_t ME_NEWGAMECUSTOMSUBENTRIES[MAXMENUGAMEPLAYENTRIES][MAXMENUGAMEPLAYENTRIES];
static MenuEntry_t *MEL_NEWGAMECUSTOM[MAXMENUGAMEPLAYENTRIES];
static MenuEntry_t *MEL_NEWGAMECUSTOMSUB[MAXMENUGAMEPLAYENTRIES];

// Newgamecustom Layer 3
static MenuLink_t MEO_NEWGAMECUSTOML3_TEMPLATE = { MENU_SKILL, MA_Advance, };
static MenuLink_t MEO_NEWGAMECUSTOML3[MAXMENUGAMEPLAYENTRIES][MAXMENUGAMEPLAYENTRIES][MAXMENUGAMEPLAYENTRIES];
MenuEntry_t ME_NEWGAMECUSTOML3ENTRIES[MAXMENUGAMEPLAYENTRIES][MAXMENUGAMEPLAYENTRIES][MAXMENUGAMEPLAYENTRIES];
static MenuEntry_t *MEL_NEWGAMECUSTOML3[MAXMENUGAMEPLAYENTRIES];

static char const s_Undefined[] = "Undefined";

static MenuEntry_t ME_SKILL_TEMPLATE = MAKE_MENUENTRY( NULL, &MF_Redfont, &MEF_CenterMenu, &MEO_NULL, Link );
static MenuEntry_t ME_SKILL[MAXSKILLS];
static MenuEntry_t *MEL_SKILL[MAXSKILLS];

#ifdef EDUKE32_RETAIL_MENU
static MenuLink_t MEO_GAMESETUP_SAVESETUP = { MENU_SAVESETUP, MA_Advance, };
static MenuEntry_t ME_GAMESETUP_SAVESETUP = MAKE_MENUENTRY( "Save setup", &MF_Redfont, &MEF_BigOptionsRt, &MEO_GAMESETUP_SAVESETUP, Link );
#endif

#if defined STARTUP_SETUP_WINDOW && !defined EDUKE32_RETAIL_MENU
static MenuOption_t MEO_GAMESETUP_STARTWIN = MAKE_MENUOPTION( &MF_Redfont, &MEOS_OffOn, &ud.setup.forcesetup );
static MenuEntry_t ME_GAMESETUP_STARTWIN = MAKE_MENUENTRY( "Startup window:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_GAMESETUP_STARTWIN, Option );
#endif

static char const *MEOSN_GAMESETUP_AIM_AUTO[] = { "Never", "Always", "Hitscan only" };
static int32_t MEOSV_GAMESETUP_AIM_AUTO[] = { 0, 1, 2 };

static MenuOptionSet_t MEOS_GAMESETUP_AIM_AUTO = MAKE_MENUOPTIONSET( MEOSN_GAMESETUP_AIM_AUTO, MEOSV_GAMESETUP_AIM_AUTO, 0x2 );
static MenuOption_t MEO_GAMESETUP_AIM_AUTO = MAKE_MENUOPTION( &MF_Redfont, &MEOS_GAMESETUP_AIM_AUTO, &ud.config.AutoAim );
static MenuEntry_t ME_GAMESETUP_AIM_AUTO = MAKE_MENUENTRY( "Auto aim:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_GAMESETUP_AIM_AUTO, Option );
static MenuOption_t MEO_CONTROLS_AIM_AUTO = MAKE_MENUOPTION( &MF_Redfont, &MEOS_GAMESETUP_AIM_AUTO, NULL );
static MenuEntry_t ME_CONTROLS_AIM_AUTO = MAKE_MENUENTRY( "Auto aim:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_CONTROLS_AIM_AUTO, Option );

static MenuOption_t MEO_GAMESETUP_ALWAYS_RUN = MAKE_MENUOPTION( &MF_Redfont, &MEOS_NoYes, &ud.auto_run);
static MenuEntry_t ME_GAMESETUP_ALWAYS_RUN = MAKE_MENUENTRY( "Always run:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_GAMESETUP_ALWAYS_RUN, Option );

MAKE_MENU_TOP_ENTRYLINK( "Player Input", MEF_BigOptionsRt, CONTROLS_ASSIGNINPUT, MENU_ASSIGNINPUT );

static char const * const MEOSN_ASSIGNINPUT_PAD[] = { "Pad 1", "Pad 2", "Pad 3", "Pad 4", "Pad 5" };
static char const *MEOSN_ASSIGNINPUT_INPUT[MAXSPLITSCREENGAMEPADS + 2];
static int32_t MEOSV_ASSIGNINPUT_INPUT[MAXSPLITSCREENGAMEPADS + 2];
static MenuOptionSet_t MEOS_ASSIGNINPUT_INPUT = MAKE_MENUOPTIONSETDYN( MEOSN_ASSIGNINPUT_INPUT, MEOSV_ASSIGNINPUT_INPUT, 1, 0x2 );

static MenuOption_t MEO_ASSIGNINPUT_PLAYER1 = MAKE_MENUOPTION( &MF_Redfont, &MEOS_ASSIGNINPUT_INPUT, &ud.config.SplitScreenPlayerInput[0] );
static MenuEntry_t ME_ASSIGNINPUT_PLAYER1 = MAKE_MENUENTRY( "Player 1:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_ASSIGNINPUT_PLAYER1, Option );
static MenuOption_t MEO_ASSIGNINPUT_PLAYER2 = MAKE_MENUOPTION( &MF_Redfont, &MEOS_ASSIGNINPUT_INPUT, &ud.config.SplitScreenPlayerInput[1] );
static MenuEntry_t ME_ASSIGNINPUT_PLAYER2 = MAKE_MENUENTRY( "Player 2:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_ASSIGNINPUT_PLAYER2, Option );
static MenuOption_t MEO_ASSIGNINPUT_PLAYER3 = MAKE_MENUOPTION( &MF_Redfont, &MEOS_ASSIGNINPUT_INPUT, &ud.config.SplitScreenPlayerInput[2] );
static MenuEntry_t ME_ASSIGNINPUT_PLAYER3 = MAKE_MENUENTRY( "Player 3:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_ASSIGNINPUT_PLAYER3, Option );
static MenuOption_t MEO_ASSIGNINPUT_PLAYER4 = MAKE_MENUOPTION( &MF_Redfont, &MEOS_ASSIGNINPUT_INPUT, &ud.config.SplitScreenPlayerInput[3] );
static MenuEntry_t ME_ASSIGNINPUT_PLAYER4 = MAKE_MENUENTRY( "Player 4:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_ASSIGNINPUT_PLAYER4, Option );
static char ME_ASSIGNINPUT_PLAYER_CONNECTION_NAME[MAXSPLITSCREENCONTROLLERS - 1][32];
static MenuLink_t MEO_ASSIGNINPUT_PLAYER2_CONNECTION = { MENU_NULL, MA_None, };
static MenuEntry_t ME_ASSIGNINPUT_PLAYER2_CONNECTION = MAKE_MENUENTRY( "Join player 2", &MF_Redfont, &MEF_BigOptionsRt, &MEO_ASSIGNINPUT_PLAYER2_CONNECTION, Link );
static MenuLink_t MEO_ASSIGNINPUT_PLAYER3_CONNECTION = { MENU_NULL, MA_None, };
static MenuEntry_t ME_ASSIGNINPUT_PLAYER3_CONNECTION = MAKE_MENUENTRY( "Join player 3", &MF_Redfont, &MEF_BigOptionsRt, &MEO_ASSIGNINPUT_PLAYER3_CONNECTION, Link );
static MenuLink_t MEO_ASSIGNINPUT_PLAYER4_CONNECTION = { MENU_NULL, MA_None, };
static MenuEntry_t ME_ASSIGNINPUT_PLAYER4_CONNECTION = MAKE_MENUENTRY( "Join player 4", &MF_Redfont, &MEF_BigOptionsRt, &MEO_ASSIGNINPUT_PLAYER4_CONNECTION, Link );

static bool Menu_AssignInputOptionSetHasValue(MenuOptionSet_t const * const options, int32_t const value)
{
    for (int32_t i = 0; i < options->numOptions; ++i)
        if (options->optionValues[i] == value)
            return true;

    return false;
}

static int32_t Menu_NormalizeAssignInputForMenu(int32_t const playerNum, int32_t input)
{
    input = G_NormalizeSplitScreenInput(input);

    if (input >= SPLITSCREEN_INPUT_KEYBOARD_GAMEPAD1 && input <= SPLITSCREEN_INPUT_KEYBOARD_GAMEPAD4)
    {
        int32_t const gamepadIndex = input - SPLITSCREEN_INPUT_KEYBOARD_GAMEPAD1;
        return playerNum == 0 ? SPLITSCREEN_INPUT_KEYBOARD_MOUSE : SPLITSCREEN_INPUT_GAMEPAD1 + gamepadIndex;
    }

    return input;
}

static int32_t Menu_IsAssignInputConnectionEditable(void)
{
    return g_player[myconnectindex].ps != nullptr && (g_player[myconnectindex].ps->gm & MODE_GAME) != 0;
}

static void Menu_UpdateAssignInputConnectionEntries(void)
{
    MenuEntry_t * const entries[] = {
        &ME_ASSIGNINPUT_PLAYER2_CONNECTION,
        &ME_ASSIGNINPUT_PLAYER3_CONNECTION,
        &ME_ASSIGNINPUT_PLAYER4_CONNECTION,
    };

    int32_t const editable = Menu_IsAssignInputConnectionEditable();

    for (int playerNum = 1; playerNum < MAXSPLITSCREENCONTROLLERS; ++playerNum)
    {
        int const index = playerNum - 1;
        int32_t const active = G_IsSplitScreenPlayerActive(playerNum);
        Bsnprintf(ME_ASSIGNINPUT_PLAYER_CONNECTION_NAME[index], sizeof(ME_ASSIGNINPUT_PLAYER_CONNECTION_NAME[index]),
                  "%s player %d", active ? "Disconnect" : "Join", playerNum + 1);
        entries[index]->name = ME_ASSIGNINPUT_PLAYER_CONNECTION_NAME[index];

        entries[index]->flags &= ~(MEF_Disabled | MEF_LookDisabled);
        if (!editable)
            entries[index]->flags |= MEF_Disabled;
    }
}

static int32_t Menu_GetAssignInputConnectionPlayer(MenuEntry_t const * const entry)
{
    if (entry == &ME_ASSIGNINPUT_PLAYER2_CONNECTION) return 1;
    if (entry == &ME_ASSIGNINPUT_PLAYER3_CONNECTION) return 2;
    if (entry == &ME_ASSIGNINPUT_PLAYER4_CONNECTION) return 3;
    return -1;
}

static void Menu_PopulateAssignInputOptions(void)
{
    int optionCount = 0;

    // On a console only once somebody has used a keyboard.
    if (I_KeyboardIsReal() || G_GetSavedSplitScreenInputOwner(SPLITSCREEN_INPUT_KEYBOARD_MOUSE) >= 0)
    {
        MEOSN_ASSIGNINPUT_INPUT[optionCount] = "KB/Mouse";
        MEOSV_ASSIGNINPUT_INPUT[optionCount++] = SPLITSCREEN_INPUT_KEYBOARD_MOUSE;
    }

    for (int gamepadIndex = 0; gamepadIndex < MAXSPLITSCREENGAMEPADS; ++gamepadIndex)
    {
        MEOSN_ASSIGNINPUT_INPUT[optionCount] = MEOSN_ASSIGNINPUT_PAD[gamepadIndex];
        MEOSV_ASSIGNINPUT_INPUT[optionCount++] = SPLITSCREEN_INPUT_GAMEPAD1 + gamepadIndex;
    }

    MEOSN_ASSIGNINPUT_INPUT[optionCount] = "Auto";
    MEOSV_ASSIGNINPUT_INPUT[optionCount++] = SPLITSCREEN_INPUT_NONE;

    MEOS_ASSIGNINPUT_INPUT.numOptions = optionCount;

    for (int playerNum = 0; playerNum < MAXSPLITSCREENCONTROLLERS; ++playerNum)
    {
        ud.config.SplitScreenPlayerInput[playerNum] = Menu_NormalizeAssignInputForMenu(playerNum, ud.config.SplitScreenPlayerInput[playerNum]);

        if (!Menu_AssignInputOptionSetHasValue(&MEOS_ASSIGNINPUT_INPUT, ud.config.SplitScreenPlayerInput[playerNum]))
            ud.config.SplitScreenPlayerInput[playerNum] = SPLITSCREEN_INPUT_NONE;
    }

    ud.config.SplitScreenSeparateKeyboardMouse = 0;
    Menu_UpdateAssignInputConnectionEntries();
}

static int32_t Menu_GetAssignInputPlayer(MenuEntry_t const * const entry)
{
    if (entry == &ME_ASSIGNINPUT_PLAYER1) return 0;
    if (entry == &ME_ASSIGNINPUT_PLAYER2) return 1;
    if (entry == &ME_ASSIGNINPUT_PLAYER3) return 2;
    if (entry == &ME_ASSIGNINPUT_PLAYER4) return 3;
    return -1;
}

// A pad that is off, or what an earlier player has: this player gets a free one, as with Auto.
static int32_t Menu_IsAssignInputUnavailable(int32_t const playerNum, int32_t const input)
{
    if (input == SPLITSCREEN_INPUT_NONE)
        return 0;

    int32_t const owner = G_GetSavedSplitScreenInputOwner(input);
    if (owner >= 0 && owner < playerNum)
        return 1;

    int32_t const gamepadIndex = G_GetSplitScreenInputGamepadIndex(input);
    if (gamepadIndex < 0)
        return !I_KeyboardIsReal();

    gamepadstate_t state {};
    return joyGetGamepadState(gamepadIndex, &state) != 0 || !state.connected;
}

static char const *MEOSN_CONTROLS_PLAYER[] = { "Player 1", "Player 2", "Player 3", "Player 4", };
static int32_t MEOSV_CONTROLS_PLAYER[] = { 0, 1, 2, 3, };
static MenuOptionSet_t MEOS_CONTROLS_PLAYER = MAKE_MENUOPTIONSET( MEOSN_CONTROLS_PLAYER, MEOSV_CONTROLS_PLAYER, 0x0 );
static MenuOption_t MEO_CONTROLS_PLAYER = MAKE_MENUOPTION( &MF_Redfont, &MEOS_CONTROLS_PLAYER, &g_menuPlayerSetupPlayer );
static MenuEntry_t ME_CONTROLS_PLAYER = MAKE_MENUENTRY( "Edit player:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_CONTROLS_PLAYER, Option );

static MenuOption_t MEO_GAMESETUP_FRIENDLYFIRE = MAKE_MENUOPTION( &MF_Redfont, &MEOS_OffOn, &ud.m_ffire );
static MenuEntry_t ME_GAMESETUP_FRIENDLYFIRE = MAKE_MENUENTRY( "Friendly fire:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_GAMESETUP_FRIENDLYFIRE, Option );

static MenuOption_t MEO_GAMESETUP_WEAPONSHARING = MAKE_MENUOPTION( &MF_Redfont, &MEOS_OffOn, &ud.m_weaponsharing );
static MenuEntry_t ME_GAMESETUP_WEAPONSHARING = MAKE_MENUENTRY( "Per-player pickups:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_GAMESETUP_WEAPONSHARING, Option );

static char const *MEOSN_GAMESETUP_WEAPSWITCH_PICKUP[] = { "Never", "If new", /*"If favored",*/ };
static MenuOptionSet_t MEOS_GAMESETUP_WEAPSWITCH_PICKUP = MAKE_MENUOPTIONSET( MEOSN_GAMESETUP_WEAPSWITCH_PICKUP, NULL, 0x2 );
static MenuOption_t MEO_GAMESETUP_WEAPSWITCH_PICKUP = MAKE_MENUOPTION( &MF_Redfont, &MEOS_GAMESETUP_WEAPSWITCH_PICKUP, NULL );
static MenuEntry_t ME_GAMESETUP_WEAPSWITCH_PICKUP = MAKE_MENUENTRY( "Equip pickups:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_GAMESETUP_WEAPSWITCH_PICKUP, Option );
static MenuOption_t MEO_CONTROLS_EQUIP_PICKUPS = MAKE_MENUOPTION( &MF_Redfont, &MEOS_GAMESETUP_WEAPSWITCH_PICKUP, NULL );
static MenuEntry_t ME_CONTROLS_EQUIP_PICKUPS = MAKE_MENUENTRY( "Equip pickups:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_CONTROLS_EQUIP_PICKUPS, Option );

static char const *MEOSN_DemoRec[] = { "Off", "Running", };
static MenuOptionSet_t MEOS_DemoRec = MAKE_MENUOPTIONSET( MEOSN_DemoRec, NULL, 0x3 );
static MenuOption_t MEO_GAMESETUP_DEMOREC = MAKE_MENUOPTION( &MF_Redfont, &MEOS_OffOn, &ud.m_recstat );
static MenuEntry_t ME_GAMESETUP_DEMOREC = MAKE_MENUENTRY( "Record demo:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_GAMESETUP_DEMOREC, Option );

#ifdef SPLITSCREEN_DESKTOP_WIN32
static MenuOption_t MEO_GAMESETUP_UPDATES = MAKE_MENUOPTION( &MF_Redfont, &MEOS_NoYes, &ud.config.CheckForUpdates );
static MenuEntry_t ME_GAMESETUP_UPDATES = MAKE_MENUENTRY( "Online updates:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_GAMESETUP_UPDATES, Option );
static MenuLink_t MEO_GAMESETUP_CHECKUPDATES = { MENU_UPDATECHECK, MA_None, };
static MenuEntry_t ME_GAMESETUP_CHECKUPDATES = MAKE_MENUENTRY( "Check updates", &MF_Redfont, &MEF_BigOptionsRt, &MEO_GAMESETUP_CHECKUPDATES, Link );
static MenuLink_t MEO_GAMESETUP_INSTALLUPDATE = { MENU_UPDATECHECK, MA_None, };
static MenuEntry_t ME_GAMESETUP_INSTALLUPDATE = MAKE_MENUENTRY( "Install update", &MF_Redfont, &MEF_BigOptionsRt, &MEO_GAMESETUP_INSTALLUPDATE, Link );
#endif

static MenuOption_t MEO_ADULTMODE = MAKE_MENUOPTION(&MF_Redfont, &MEOS_OffOn, &ud.lockout);
static MenuEntry_t ME_ADULTMODE = MAKE_MENUENTRY( "Parental lock:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_ADULTMODE, Option );
// static MenuLink_t MEO_ADULTMODE_PASSWORD = { MENU_ADULTPASSWORD, MA_None, };
// static MenuEntry_t ME_ADULTMODE_PASSWORD = MAKE_MENUENTRY( "Enter Password", &MF_Redfont, &, &MEO_ADULTMODE_PASSWORD, Link );

#ifdef EDUKE32_ANDROID_MENU
static MenuOption_t MEO_GAMESETUP_CROUCHLOCK = MAKE_MENUOPTION(&MF_Redfont, &MEOS_OffOn, &droidinput.toggleCrouch);
static MenuEntry_t ME_GAMESETUP_CROUCHLOCK = MAKE_MENUENTRY("Crouch lock:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_GAMESETUP_CROUCHLOCK, Option);

static MenuOption_t MEO_GAMESETUP_QUICKSWITCH = MAKE_MENUOPTION(&MF_Redfont, &MEOS_OffOn, &droidinput.quickSelectWeapon);
static MenuEntry_t ME_GAMESETUP_QUICKSWITCH = MAKE_MENUENTRY("Quick weapon switch:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_GAMESETUP_QUICKSWITCH, Option);
#endif

#if defined(EDUKE32_ANDROID_MENU) || !defined(EDUKE32_RETAIL_MENU)
static MenuLink_t MEO_GAMESETUP_CHEATS = { MENU_CHEATS, MA_Advance, };
static MenuEntry_t ME_GAMESETUP_CHEATS = MAKE_MENUENTRY( "Cheats", &MF_Redfont, &MEF_BigOptionsRt, &MEO_GAMESETUP_CHEATS, Link );

static MenuEntry_t *MEL_GAMESETUP[] = {
    &ME_GAMESETUP_FRIENDLYFIRE,
#if defined STARTUP_SETUP_WINDOW && !defined EDUKE32_RETAIL_MENU
    &ME_GAMESETUP_STARTWIN,
#endif
    &ME_GAMESETUP_CHEATS,
#ifdef SPLITSCREEN_DESKTOP_WIN32
    &ME_Space8_Redfont,
    &ME_GAMESETUP_CHECKUPDATES,
    &ME_GAMESETUP_INSTALLUPDATE,
#endif
};
#endif

#ifndef EDUKE32_RETAIL_MENU
MAKE_MENU_TOP_ENTRYLINK( "Game Setup", MEF_OptionsMenu, OPTIONS_GAMESETUP, MENU_GAMESETUP );
#endif
MAKE_MENU_TOP_ENTRYLINK( "Sound Setup", MEF_OptionsMenu, OPTIONS_SOUNDSETUP, MENU_SOUND );
MAKE_MENU_TOP_ENTRYLINK( "Display Setup", MEF_OptionsMenu, OPTIONS_DISPLAYSETUP, MENU_DISPLAYSETUP );
MAKE_MENU_TOP_ENTRYLINK( "Player Setup", MEF_OptionsMenu, OPTIONS_PLAYERSETUP, MENU_PLAYER );
#ifndef EDUKE32_ANDROID_MENU
MAKE_MENU_TOP_ENTRYLINK( "Control Setup", MEF_OptionsMenu, OPTIONS_CONTROLS, MENU_CONTROLS );

MAKE_MENU_TOP_ENTRYLINK( "Keyboard Setup", MEF_BigOptionsRtSections, OPTIONS_KEYBOARDSETUP, MENU_KEYBOARDSETUP );
MAKE_MENU_TOP_ENTRYLINK( "Mouse Setup", MEF_BigOptionsRtSections, OPTIONS_MOUSESETUP, MENU_MOUSESETUP );
#endif
MAKE_MENU_TOP_ENTRYLINK( "Controller Setup", MEF_BigOptionsRtSections, OPTIONS_JOYSTICKSETUP, MENU_JOYSTICKSETUP );
#ifdef EDUKE32_ANDROID_MENU
MAKE_MENU_TOP_ENTRYLINK( "Touch Setup", MEF_BigOptionsRtSections, OPTIONS_TOUCHSETUP, MENU_TOUCHSETUP );
#endif
#ifdef EDUKE32_RETAIL_MENU
MAKE_MENU_TOP_ENTRYLINK("Cheats", MEF_OptionsMenu, OPTIONS_CHEATS, MENU_CHEATS);
#endif

static int32_t newresolution, newrendermode, newfullscreen, newvsync, newborderless, newmaxfps, newdisplayindex;

enum resflags_t {
    RES_FS  = 0x1,
    RES_WIN = 0x2,
};

#define MAXRESOLUTIONSTRINGLENGTH 19

typedef struct resolution_t {
    int32_t xdim, ydim;
    int32_t flags;
    int32_t bppmax;
    char name[MAXRESOLUTIONSTRINGLENGTH];
} resolution_t;

resolution_t resolution[MAXVALIDMODES];

static char const *MEOSN_VIDEOSETUP_RESOLUTION[MAXVALIDMODES];
static MenuOptionSet_t MEOS_VIDEOSETUP_RESOLUTION = MAKE_MENUOPTIONSETDYN( MEOSN_VIDEOSETUP_RESOLUTION, NULL, 0, 0x0 );
static MenuOption_t MEO_VIDEOSETUP_RESOLUTION = MAKE_MENUOPTION( &MF_Redfont, &MEOS_VIDEOSETUP_RESOLUTION, &newresolution );
static MenuEntry_t ME_VIDEOSETUP_RESOLUTION = MAKE_MENUENTRY( "Resolution:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_VIDEOSETUP_RESOLUTION, Option );


static char const* MEOSN_VIDEOSETUP_DISPLAY[8];
static MenuOptionSet_t MEOS_VIDEOSETUP_DISPLAY = MAKE_MENUOPTIONSETDYN(MEOSN_VIDEOSETUP_DISPLAY, NULL, 0, 0x0);
static MenuOption_t MEO_VIDEOSETUP_DISPLAY = MAKE_MENUOPTION(&MF_Redfont, &MEOS_VIDEOSETUP_DISPLAY, &newdisplayindex);
static MenuEntry_t ME_VIDEOSETUP_DISPLAY = MAKE_MENUENTRY("Display:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_VIDEOSETUP_DISPLAY, Option);


#ifdef USE_OPENGL
# ifdef POLYMER
static char const *MEOSN_VIDEOSETUP_RENDERER_ALL[] = { "Classic", "Polymost", "Polymer", };
static int32_t MEOSV_VIDEOSETUP_RENDERER_ALL[] = { REND_CLASSIC, REND_POLYMOST, REND_POLYMER, };
static char const *MEOSN_VIDEOSETUP_RENDERER_NOCLASSIC[] = { "Polymost", "Polymer", };
static int32_t MEOSV_VIDEOSETUP_RENDERER_NOCLASSIC[] = { REND_POLYMOST, REND_POLYMER, };
static char const *MEOSN_VIDEOSETUP_RENDERER_NOPOLYMER[] = { "Classic", "Polymost", };
static int32_t MEOSV_VIDEOSETUP_RENDERER_NOPOLYMER[] = { REND_CLASSIC, REND_POLYMOST, };

static MenuOptionSet_t MEOS_VIDEOSETUP_RENDERER_ALL = MAKE_MENUOPTIONSET( MEOSN_VIDEOSETUP_RENDERER_ALL, MEOSV_VIDEOSETUP_RENDERER_ALL, 0x2 );
static MenuOption_t MEO_VIDEOSETUP_RENDERER_ALL = MAKE_MENUOPTION( &MF_Redfont, &MEOS_VIDEOSETUP_RENDERER_ALL, &newrendermode );
static MenuEntry_t ME_VIDEOSETUP_RENDERER_ALL = MAKE_MENUENTRY( "Renderer:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_VIDEOSETUP_RENDERER_ALL, Option );

static MenuOptionSet_t MEOS_VIDEOSETUP_RENDERER_NOCLASSIC = MAKE_MENUOPTIONSET( MEOSN_VIDEOSETUP_RENDERER_NOCLASSIC, MEOSV_VIDEOSETUP_RENDERER_NOCLASSIC, 0x2 );
static MenuOption_t MEO_VIDEOSETUP_RENDERER_NOCLASSIC = MAKE_MENUOPTION( &MF_Redfont, &MEOS_VIDEOSETUP_RENDERER_NOCLASSIC, &newrendermode );
static MenuEntry_t ME_VIDEOSETUP_RENDERER_NOCLASSIC = MAKE_MENUENTRY( "Renderer:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_VIDEOSETUP_RENDERER_NOCLASSIC, Option );

static MenuOptionSet_t MEOS_VIDEOSETUP_RENDERER_NOPOLYMER = MAKE_MENUOPTIONSET( MEOSN_VIDEOSETUP_RENDERER_NOPOLYMER, MEOSV_VIDEOSETUP_RENDERER_NOPOLYMER, 0x2 );
static MenuOption_t MEO_VIDEOSETUP_RENDERER_NOPOLYMER = MAKE_MENUOPTION( &MF_Redfont, &MEOS_VIDEOSETUP_RENDERER_NOPOLYMER, &newrendermode );
static MenuEntry_t ME_VIDEOSETUP_RENDERER_NOPOLYMER = MAKE_MENUENTRY( "Renderer:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_VIDEOSETUP_RENDERER_NOPOLYMER, Option );
# else
static char const *MEOSN_VIDEOSETUP_RENDERER_ALL[] = { "Classic", "OpenGL", };
static int32_t MEOSV_VIDEOSETUP_RENDERER_ALL[] = { REND_CLASSIC, REND_POLYMOST, };
static MenuOptionSet_t MEOS_VIDEOSETUP_RENDERER_ALL = MAKE_MENUOPTIONSET( MEOSN_VIDEOSETUP_RENDERER_ALL, MEOSV_VIDEOSETUP_RENDERER_ALL, 0x2 );
static MenuOption_t MEO_VIDEOSETUP_RENDERER_ALL = MAKE_MENUOPTION( &MF_Redfont, &MEOS_VIDEOSETUP_RENDERER_ALL, &newrendermode );
static MenuEntry_t ME_VIDEOSETUP_RENDERER_ALL = MAKE_MENUENTRY( "Renderer:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_VIDEOSETUP_RENDERER_ALL, Option );
# endif
#endif

static MenuOption_t MEO_VIDEOSETUP_FULLSCREEN = MAKE_MENUOPTION( &MF_Redfont, &MEOS_YesNo, &newfullscreen );
static MenuEntry_t ME_VIDEOSETUP_FULLSCREEN = MAKE_MENUENTRY( "Windowed:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_VIDEOSETUP_FULLSCREEN, Option );

static char const *MEOSN_VIDEOSETUP_BORDERLESS [] = { "No", "Yes", "Auto", };
static MenuOptionSet_t MEOS_VIDEOSETUP_BORDERLESS = MAKE_MENUOPTIONSET(MEOSN_VIDEOSETUP_BORDERLESS, nullptr, 0x2);
static MenuOption_t MEO_VIDEOSETUP_BORDERLESS = MAKE_MENUOPTION(&MF_Redfont, &MEOS_VIDEOSETUP_BORDERLESS, &newborderless);
static MenuEntry_t ME_VIDEOSETUP_BORDERLESS = MAKE_MENUENTRY("Borderless:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_VIDEOSETUP_BORDERLESS, Option);

static char const *MEOSN_VIDEOSETUP_VSYNC[] = { "Adaptive", "Off", "On",
#if defined SPLITSCREEN_DESKTOP_WIN32 && SDL_MAJOR_VERSION >= 2
                                                "KMT",
#endif
};

static int32_t MEOSV_VIDEOSETUP_VSYNC[] = { -1, 0, 1,
#if defined SPLITSCREEN_DESKTOP_WIN32 && SDL_MAJOR_VERSION >= 2
                                             2,
#endif
};

static MenuOptionSet_t MEOS_VIDEOSETUP_VSYNC = MAKE_MENUOPTIONSET(MEOSN_VIDEOSETUP_VSYNC, MEOSV_VIDEOSETUP_VSYNC, 0x2);
static MenuOption_t MEO_VIDEOSETUP_VSYNC = MAKE_MENUOPTION(&MF_Redfont, &MEOS_VIDEOSETUP_VSYNC, &newvsync);
static MenuEntry_t ME_VIDEOSETUP_VSYNC = MAKE_MENUENTRY("VSync:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_VIDEOSETUP_VSYNC, Option);



#if 1
static char const *MEOSN_VIDEOSETUP_FRAMELIMIT [] = { "Auto", "None", "30 fps", "58 fps", "59 fps", "60 fps", "61 fps", "72 fps", "73 fps", "74 fps", "75 fps", "83 fps", "84 fps", "85 fps", "100 fps", "118 fps", "119 fps", "120 fps", "142 fps", "143 fps", "144 fps", "163 fps", "164 fps", "165 fps", "238 fps", "239 fps", "240 fps" };
static int32_t MEOSV_VIDEOSETUP_FRAMELIMIT [] = { -1, 0, 30, 58, 59, 60, 61, 72, 73, 74, 75, 83, 84, 85, 100, 118, 119, 120, 142, 143, 144, 163, 164, 165, 238, 239, 240 };
static MenuOptionSet_t MEOS_VIDEOSETUP_FRAMELIMIT = MAKE_MENUOPTIONSET(MEOSN_VIDEOSETUP_FRAMELIMIT, MEOSV_VIDEOSETUP_FRAMELIMIT, 0x0);
static MenuOption_t MEO_VIDEOSETUP_FRAMELIMIT= MAKE_MENUOPTION(&MF_Redfont, &MEOS_VIDEOSETUP_FRAMELIMIT, &newmaxfps);
static MenuEntry_t ME_VIDEOSETUP_FRAMELIMIT = MAKE_MENUENTRY("Framerate limit:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_VIDEOSETUP_FRAMELIMIT, Option);
#else
static MenuRangeInt32_t MEO_VIDEOSETUP_FRAMELIMIT = MAKE_MENURANGE( &newmaxfps, &MF_Redfont, 0, 240, 3, 81, DisplayTypeInteger );
static MenuEntry_t ME_VIDEOSETUP_FRAMELIMIT = MAKE_MENUENTRY( "FPS limit:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_VIDEOSETUP_FRAMELIMIT, RangeInt32 );
#endif

static MenuEntry_t ME_VIDEOSETUP_APPLY = MAKE_MENUENTRY( "Apply Changes", &MF_Redfont, &MEF_BigOptions_Apply, &MEO_NULL, Link );


static MenuLink_t MEO_DISPLAYSETUP_COLORCORR = { MENU_COLCORR, MA_Advance, };
static MenuEntry_t ME_DISPLAYSETUP_COLORCORR = MAKE_MENUENTRY( "Color Correction", &MF_Redfont, &MEF_BigOptionsRt, &MEO_DISPLAYSETUP_COLORCORR, Link );


static char const *MEOSN_DISPLAYSETUP_UPSCALING[] = { "None", "2x" };
static int32_t MEOSV_DISPLAYSETUP_UPSCALING[] = { 1, 2 };
static MenuOptionSet_t MEOS_DISPLAYSETUP_UPSCALING = MAKE_MENUOPTIONSET( MEOSN_DISPLAYSETUP_UPSCALING, MEOSV_DISPLAYSETUP_UPSCALING, 0x0 );
static MenuOption_t MEO_DISPLAYSETUP_UPSCALING = MAKE_MENUOPTION( &MF_Redfont, &MEOS_DISPLAYSETUP_UPSCALING, &ud.detail );
static MenuEntry_t ME_DISPLAYSETUP_UPSCALING = MAKE_MENUENTRY( "Upscaling:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_DISPLAYSETUP_UPSCALING, Option );


#ifndef EDUKE32_ANDROID_MENU
static char const *MEOSN_DISPLAYSETUP_ASPECTRATIO[] = { "Stretched", "Auto" };
static MenuOptionSet_t MEOS_DISPLAYSETUP_ASPECTRATIO = MAKE_MENUOPTIONSET( MEOSN_DISPLAYSETUP_ASPECTRATIO, nullptr, 0x0 );
static MenuOption_t MEO_DISPLAYSETUP_ASPECTRATIO = MAKE_MENUOPTION(&MF_Redfont, &MEOS_DISPLAYSETUP_ASPECTRATIO, &r_usenewaspect);
static MenuEntry_t ME_DISPLAYSETUP_ASPECTRATIO = MAKE_MENUENTRY( "Aspect ratio:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_DISPLAYSETUP_ASPECTRATIO, Option );
#endif

static MenuOption_t MEO_DISPLAYSETUP_VOXELS = MAKE_MENUOPTION(&MF_Redfont, &MEOS_OffOn, &usevoxels);
static MenuEntry_t ME_DISPLAYSETUP_VOXELS = MAKE_MENUENTRY( "Voxels:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_DISPLAYSETUP_VOXELS, Option );

static MenuRangeInt32_t MEO_DISPLAYSETUP_FOV = MAKE_MENURANGE( &ud.fov, &MF_Redfont, 70, 120, 0, 11, DisplayTypeInteger );
static MenuEntry_t ME_DISPLAYSETUP_FOV = MAKE_MENUENTRY( "FOV:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_DISPLAYSETUP_FOV, RangeInt32 );


#ifdef USE_OPENGL
# if !(defined EDUKE32_STANDALONE) || defined POLYMER
#define TEXFILTER_MENU_OPTIONS
//POGOTODO: allow filtering again in standalone once indexed colour textures support filtering
#ifdef TEXFILTER_MENU_OPTIONS
static char const *MEOSN_DISPLAYSETUP_TEXFILTER[][2]
= { { "Nearest", "Bilinear" }, { "Nearest", "Smear filter" }, { "Nearest", "Terrible" }, { "Nearest", "Vaseline" }, { "Nearest", "Blurry" } };
static int32_t MEOSV_DISPLAYSETUP_TEXFILTER[] = { TEXFILTER_OFF, TEXFILTER_ON };
static MenuOptionSet_t MEOS_DISPLAYSETUP_TEXFILTER = MAKE_MENUOPTIONSET( MEOSN_DISPLAYSETUP_TEXFILTER[0], MEOSV_DISPLAYSETUP_TEXFILTER, 0x2 );
static MenuOption_t MEO_DISPLAYSETUP_TEXFILTER = MAKE_MENUOPTION( &MF_Redfont, &MEOS_DISPLAYSETUP_TEXFILTER, &gltexfiltermode );
static MenuEntry_t ME_RENDERERSETUP_TEXFILTER = MAKE_MENUENTRY( "Textures:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_DISPLAYSETUP_TEXFILTER, Option );

static char const *MEOSN_DISPLAYSETUP_ANISOTROPY[] = { "None", "2x", "4x", "8x", "16x", };
static int32_t MEOSV_DISPLAYSETUP_ANISOTROPY[] = { 1, 2, 4, 8, 16, };
static MenuOptionSet_t MEOS_DISPLAYSETUP_ANISOTROPY = MAKE_MENUOPTIONSET( MEOSN_DISPLAYSETUP_ANISOTROPY, MEOSV_DISPLAYSETUP_ANISOTROPY, 0x0 );
static MenuOption_t MEO_DISPLAYSETUP_ANISOTROPY = MAKE_MENUOPTION(&MF_Redfont, &MEOS_DISPLAYSETUP_ANISOTROPY, &glanisotropy);
static MenuEntry_t ME_RENDERERSETUP_ANISOTROPY = MAKE_MENUENTRY( "Anisotropy:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_DISPLAYSETUP_ANISOTROPY, Option );
#endif
# endif

# ifdef EDUKE32_ANDROID_MENU
static MenuOption_t MEO_DISPLAYSETUP_HIDEDPAD = MAKE_MENUOPTION(&MF_Redfont, &MEOS_NoYes, &droidinput.hideStick);
static MenuEntry_t ME_DISPLAYSETUP_HIDEDPAD = MAKE_MENUENTRY("Hide touch D-pad:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_DISPLAYSETUP_HIDEDPAD, Option);

static MenuRangeFloat_t MEO_DISPLAYSETUP_TOUCHALPHA = MAKE_MENURANGE(&droidinput.gameControlsAlpha, &MF_Redfont, 0, 1, 0, 16, 2);
static MenuEntry_t ME_DISPLAYSETUP_TOUCHALPHA = MAKE_MENUENTRY("UI opacity:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_DISPLAYSETUP_TOUCHALPHA, RangeFloat);
# endif

#endif

static char const s_Scale[] = "Scale:";

static MenuOption_t MEO_SCREENSETUP_CROSSHAIR = MAKE_MENUOPTION(&MF_Redfont, &MEOS_OffOn, &ud.crosshair);
static MenuEntry_t ME_SCREENSETUP_CROSSHAIR = MAKE_MENUENTRY( "Crosshair:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_SCREENSETUP_CROSSHAIR, Option );
static MenuRangeInt32_t MEO_SCREENSETUP_CROSSHAIRSIZE = MAKE_MENURANGE( &ud.crosshairscale, &MF_Redfont, 25, 100, 0, 16, DisplayTypePercent );
static MenuEntry_t ME_SCREENSETUP_CROSSHAIRSIZE = MAKE_MENUENTRY( s_Scale, &MF_Redfont, &MEF_BigOptions_Apply, &MEO_SCREENSETUP_CROSSHAIRSIZE, RangeInt32 );

static int32_t vpsize;
static MenuRangeInt32_t MEO_SCREENSETUP_SCREENSIZE = MAKE_MENURANGE( &vpsize, &MF_Redfont, 0, 0, 0, 1, EnforceIntervals );
static MenuOption_t MEO_SCREENSETUP_SCREENSIZE_TWO = MAKE_MENUOPTION( &MF_Redfont, &MEOS_OffOn, &vpsize );
static MenuEntry_t ME_SCREENSETUP_SCREENSIZE = MAKE_MENUENTRY( "Status bar:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_SCREENSETUP_SCREENSIZE, RangeInt32 );
static MenuRangeInt32_t MEO_SCREENSETUP_TEXTSIZE = MAKE_MENURANGE( &ud.textscale, &MF_Redfont, 100, 400, 0, 16, DisplayTypePercent );
static MenuEntry_t ME_SCREENSETUP_TEXTSIZE = MAKE_MENUENTRY( s_Scale, &MF_Redfont, &MEF_BigOptions_Apply, &MEO_SCREENSETUP_TEXTSIZE, RangeInt32 );
static MenuOption_t MEO_SCREENSETUP_LEVELSTATS = MAKE_MENUOPTION(&MF_Redfont, &MEOS_OffOn, &ud.levelstats);
static MenuEntry_t ME_SCREENSETUP_LEVELSTATS = MAKE_MENUENTRY( "Level stats:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_SCREENSETUP_LEVELSTATS, Option );


static char const *MEOSN_SCREENSETUP_HUDSTYLE[] = { "Basic", "Advanced" };
static int32_t MEOSV_SCREENSETUP_HUDSTYLE[] = { HUD_STYLE_SPLITSCREEN, HUD_STYLE_SINGLEPLAYER };
static MenuOptionSet_t MEOS_SCREENSETUP_HUDSTYLE = MAKE_MENUOPTIONSET(MEOSN_SCREENSETUP_HUDSTYLE, MEOSV_SCREENSETUP_HUDSTYLE, 0x6);
static MenuOption_t MEO_SCREENSETUP_HUDSTYLE = MAKE_MENUOPTION(&MF_Redfont, &MEOS_SCREENSETUP_HUDSTYLE, &ud.config.SplitScreenHudStyle);
static MenuEntry_t ME_SCREENSETUP_HUDSTYLE = MAKE_MENUENTRY("HUD style:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_SCREENSETUP_HUDSTYLE, Option);

static char const *MEOSN_DISPLAYSETUP_SPLIT2P[] = { "Horizontal", "Vertical" };
static MenuOptionSet_t MEOS_DISPLAYSETUP_SPLIT2P = MAKE_MENUOPTIONSET(MEOSN_DISPLAYSETUP_SPLIT2P, NULL, 0x2);
static MenuOption_t MEO_DISPLAYSETUP_SPLIT2P = MAKE_MENUOPTION(&MF_Redfont, &MEOS_DISPLAYSETUP_SPLIT2P, &ud.config.SplitScreenTwoPlayerLayout);
static MenuEntry_t ME_DISPLAYSETUP_SPLIT2P = MAKE_MENUENTRY("2P Split:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_DISPLAYSETUP_SPLIT2P, Option);

static MenuOption_t MEO_SCREENSETUP_SHOWPICKUPMESSAGES = MAKE_MENUOPTION(&MF_Redfont, &MEOS_OffOn, &ud.fta_on);
static MenuEntry_t ME_SCREENSETUP_SHOWPICKUPMESSAGES = MAKE_MENUENTRY( "Game messages:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_SCREENSETUP_SHOWPICKUPMESSAGES, Option );



#ifdef EDUKE32_ANDROID_MENU
static char const *MEOSN_SCREENSETUP_STATUSBARONTOP[] = { "Bottom", "Top" };
static MenuOptionSet_t MEOS_SCREENSETUP_STATUSBARONTOP = MAKE_MENUOPTIONSET( MEOSN_SCREENSETUP_STATUSBARONTOP, nullptr, 0x2 );
static MenuOption_t MEO_SCREENSETUP_STATUSBARONTOP = MAKE_MENUOPTION(&MF_Redfont, &MEOS_SCREENSETUP_STATUSBARONTOP, &ud.hudontop);
static MenuEntry_t ME_SCREENSETUP_STATUSBARONTOP = MAKE_MENUENTRY( "Status bar:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_SCREENSETUP_STATUSBARONTOP, Option );
#endif

static MenuRangeInt32_t MEO_SCREENSETUP_SBARSIZE = MAKE_MENURANGE( &ud.statusbarscale, &MF_Redfont, 50, 100, 0, 10, DisplayTypePercent );
static MenuEntry_t ME_SCREENSETUP_SBARSIZE = MAKE_MENUENTRY( s_Scale, &MF_Redfont, &MEF_BigOptions_Apply, &MEO_SCREENSETUP_SBARSIZE, RangeInt32 );


static MenuLink_t MEO_DISPLAYSETUP_SCREENSETUP = { MENU_SCREENSETUP, MA_Advance, };
static MenuEntry_t ME_DISPLAYSETUP_SCREENSETUP = MAKE_MENUENTRY( "HUD setup", &MF_Redfont, &MEF_BigOptionsRt, &MEO_DISPLAYSETUP_SCREENSETUP, Link );


#ifndef EDUKE32_RETAIL_MENU
#ifdef USE_OPENGL
static MenuLink_t MEO_DISPLAYSETUP_RENDERER = { MENU_RENDERER, MA_Advance, };
static MenuEntry_t ME_DISPLAYSETUP_RENDERER = MAKE_MENUENTRY( "Renderer setup", &MF_Redfont, &MEF_BigOptionsRt, &MEO_DISPLAYSETUP_RENDERER, Link );
#endif
#endif

#ifndef EDUKE32_ANDROID_MENU
static MenuLink_t MEO_DISPLAYSETUP_VIDEOSETUP = { MENU_VIDEOSETUP, MA_Advance, };
static MenuEntry_t ME_DISPLAYSETUP_VIDEOSETUP = MAKE_MENUENTRY( "Video mode", &MF_Redfont, &MEF_BigOptionsRt, &MEO_DISPLAYSETUP_VIDEOSETUP, Link );
#endif

#define MAXLANGUAGES 256
static int32_t newlanguage = -1;

static char const *MEOSN_DISPLAYSETUP_LANGUAGE[MAXLANGUAGES];
static MenuOptionSet_t MEOS_DISPLAYSETUP_LANGUAGE = MAKE_MENUOPTIONSETDYN( MEOSN_DISPLAYSETUP_LANGUAGE, NULL, 0, 0x0 );
static MenuOption_t MEO_DISPLAYSETUP_LANGUAGE  = MAKE_MENUOPTION( &MF_Redfont, &MEOS_DISPLAYSETUP_LANGUAGE, &newlanguage );
static MenuEntry_t ME_DISPLAYSETUP_LANGUAGE = MAKE_MENUENTRY( "Language:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_DISPLAYSETUP_LANGUAGE, Option );

static MenuLink_t MEO_ENTERCHEAT = { MENU_CHEATENTRY, MA_None, };
static MenuEntry_t ME_ENTERCHEAT = MAKE_MENUENTRY( "Enter Cheat Code", &MF_Redfont, &MEF_BigCheats, &MEO_ENTERCHEAT, Link );

static MenuLink_t MEO_CHEAT_WARP = { MENU_CHEAT_WARP, MA_None, };
static MenuLink_t MEO_CHEAT_SKILL = { MENU_CHEAT_SKILL, MA_None, };
// KEEPINSYNC cheats.h: enum CheatCodeFunctions
// KEEPINSYNC cheats.cpp: uint8_t CheatFunctionIDs[]
#define MAKE_MENUCHEAT( Name ) MAKE_MENUENTRY( Name, &MF_Bluefont, &MEF_Cheats, &MEO_NULL, Link )
static MenuEntry_t ME_CheatCodes[] = {
    MAKE_MENUCHEAT( CheatDescriptions[CHEAT_CASHMAN] ),
    MAKE_MENUCHEAT( CheatDescriptions[CHEAT_CORNHOLIO] ),
    MAKE_MENUCHEAT( CheatDescriptions[CHEAT_STUFF] ),
    MAKE_MENUCHEAT( CheatDescriptions[CHEAT_WEAPONS] ),
    MAKE_MENUCHEAT( CheatDescriptions[CHEAT_ITEMS] ),
    MAKE_MENUCHEAT( CheatDescriptions[CHEAT_INVENTORY] ),
    MAKE_MENUCHEAT( CheatDescriptions[CHEAT_KEYS] ),
    MAKE_MENUCHEAT( CheatDescriptions[CHEAT_HYPER] ),
    MAKE_MENUCHEAT( CheatDescriptions[CHEAT_VIEW] ),
    MAKE_MENUCHEAT( CheatDescriptions[CHEAT_SHOWMAP] ),
    MAKE_MENUCHEAT( CheatDescriptions[CHEAT_UNLOCK] ),
    MAKE_MENUCHEAT( CheatDescriptions[CHEAT_CLIP] ),
    MAKE_MENUENTRY( CheatDescriptions[CHEAT_SCOTTY], &MF_Bluefont, &MEF_Cheats, &MEO_CHEAT_WARP, Link ),
    MAKE_MENUENTRY( CheatDescriptions[CHEAT_SKILL], &MF_Bluefont, &MEF_Cheats, &MEO_CHEAT_SKILL, Link ),
    MAKE_MENUCHEAT( CheatDescriptions[CHEAT_MONSTERS] ),
    MAKE_MENUCHEAT( CheatDescriptions[CHEAT_RATE] ),
    MAKE_MENUCHEAT( CheatDescriptions[CHEAT_BETA] ),
    MAKE_MENUCHEAT( CheatDescriptions[CHEAT_TODD] ),
    MAKE_MENUCHEAT( CheatDescriptions[CHEAT_ALLEN] ),
    MAKE_MENUCHEAT( CheatDescriptions[CHEAT_COORDS] ),
    MAKE_MENUCHEAT( CheatDescriptions[CHEAT_DEBUG] ),
};

static MenuEntry_t *MEL_OPTIONS[] = {
#ifndef EDUKE32_RETAIL_MENU
    &ME_OPTIONS_GAMESETUP,
#endif
    &ME_OPTIONS_DISPLAYSETUP,
    &ME_OPTIONS_SOUNDSETUP,
#ifndef EDUKE32_ANDROID_MENU
    &ME_OPTIONS_CONTROLS,
#ifndef EDUKE32_RETAIL_MENU
    &ME_OPTIONS_PLAYERSETUP,
#endif
#else
    &ME_OPTIONS_TOUCHSETUP,
#endif
#ifdef EDUKE32_RETAIL_MENU
    &ME_GAMESETUP_SAVESETUP,
    &ME_OPTIONS_CHEATS
#endif
};

static MenuEntry_t *MEL_CONTROLS[] = {
    &ME_CONTROLS_ASSIGNINPUT,
#ifndef EDUKE32_ANDROID_MENU
    &ME_OPTIONS_KEYBOARDSETUP,
    &ME_OPTIONS_MOUSESETUP,
#else
    &ME_OPTIONS_TOUCHSETUP,
#endif
#ifdef EDUKE32_ANDROID_MENU
    &ME_GAMESETUP_QUICKSWITCH,
    &ME_GAMESETUP_CROUCHLOCK,
#endif
#ifndef EDUKE32_ANDROID_MENU
    &ME_OPTIONS_JOYSTICKSETUP,
#endif
};

static MenuEntry_t *MEL_ASSIGNINPUT[] = {
    &ME_ASSIGNINPUT_PLAYER1,
    &ME_ASSIGNINPUT_PLAYER2,
    &ME_ASSIGNINPUT_PLAYER3,
    &ME_ASSIGNINPUT_PLAYER4,
    &ME_Space6_Redfont,
    &ME_ASSIGNINPUT_PLAYER2_CONNECTION,
    &ME_ASSIGNINPUT_PLAYER3_CONNECTION,
    &ME_ASSIGNINPUT_PLAYER4_CONNECTION,
};

static MenuEntry_t *MEL_CHEATS[ARRAY_SIZE(ME_CheatCodes)+1] = {
    &ME_ENTERCHEAT,
};

static MenuEntry_t *MEL_VIDEOSETUP[] = {
    &ME_VIDEOSETUP_RESOLUTION,
#ifdef USE_OPENGL
    &ME_VIDEOSETUP_RENDERER_ALL,
# ifdef POLYMER
    &ME_VIDEOSETUP_RENDERER_NOCLASSIC,
    &ME_VIDEOSETUP_RENDERER_NOPOLYMER,
# endif
#endif
    &ME_VIDEOSETUP_DISPLAY,
    &ME_VIDEOSETUP_FULLSCREEN,
    &ME_VIDEOSETUP_BORDERLESS,
    &ME_VIDEOSETUP_VSYNC,
    &ME_VIDEOSETUP_FRAMELIMIT,
    &ME_Space4_Redfont,
    &ME_VIDEOSETUP_APPLY,
};
static MenuEntry_t *MEL_DISPLAYSETUP[] = {
    &ME_DISPLAYSETUP_SCREENSETUP,
    &ME_DISPLAYSETUP_COLORCORR,
#ifndef EDUKE32_ANDROID_MENU
    &ME_DISPLAYSETUP_VIDEOSETUP,
    &ME_DISPLAYSETUP_LANGUAGE,
    &ME_DISPLAYSETUP_ASPECTRATIO,
    &ME_DISPLAYSETUP_FOV,
    &ME_DISPLAYSETUP_SPLIT2P,
    &ME_DISPLAYSETUP_VOXELS,
#else
    &ME_DISPLAYSETUP_HIDEDPAD,
    &ME_DISPLAYSETUP_TOUCHALPHA,
#endif
    &ME_DISPLAYSETUP_UPSCALING,
#if !defined EDUKE32_RETAIL_MENU && defined USE_OPENGL
    &ME_DISPLAYSETUP_RENDERER,
#endif
};


static char const MenuKeyNone[] = "  --";
static char const *MEOSN_Keys[NUMKEYS];

static MenuCustom2Col_t MEO_KEYBOARDSETUPFUNCS_TEMPLATE = { { NULL, NULL, }, MEOSN_Keys, &MF_Minifont, NUMKEYS, 54<<16, 0, -1 };
static MenuCustom2Col_t MEO_KEYBOARDSETUPFUNCS[NUMGAMEFUNCTIONS];
static MenuEntry_t ME_KEYBOARDSETUPFUNCS_TEMPLATE = MAKE_MENUENTRY( NULL, &MF_Minifont, &MEF_KBFuncList, &MEO_KEYBOARDSETUPFUNCS_TEMPLATE, Custom2Col );
static MenuEntry_t ME_KEYBOARDSETUPFUNCS[NUMGAMEFUNCTIONS];
static MenuEntry_t *MEL_KEYBOARDSETUPFUNCS[NUMGAMEFUNCTIONS];

static MenuLink_t MEO_KEYBOARDSETUP_KEYS = { MENU_KEYBOARDKEYS, MA_Advance, };
static MenuEntry_t ME_KEYBOARDSETUP_KEYS = MAKE_MENUENTRY( "Configure Keys", &MF_Redfont, &MEF_CenterMenu, &MEO_KEYBOARDSETUP_KEYS, Link );
static MenuLink_t MEO_KEYBOARDSETUP_RESET = { MENU_KEYSRESETVERIFY, MA_None, };
static MenuEntry_t ME_KEYBOARDSETUP_RESET = MAKE_MENUENTRY( "Reset To Defaults", &MF_Redfont, &MEF_CenterMenu, &MEO_KEYBOARDSETUP_RESET, Link );
static MenuLink_t MEO_KEYBOARDSETUP_RESETCLASSIC = { MENU_KEYSCLASSICVERIFY, MA_None, };
static MenuEntry_t ME_KEYBOARDSETUP_RESETCLASSIC = MAKE_MENUENTRY( "Reset To Classic", &MF_Redfont, &MEF_CenterMenu, &MEO_KEYBOARDSETUP_RESETCLASSIC, Link );

static MenuEntry_t *MEL_KEYBOARDSETUP[] = {
    &ME_KEYBOARDSETUP_KEYS,
    &ME_KEYBOARDSETUP_RESET,
    &ME_KEYBOARDSETUP_RESETCLASSIC,
};


// There is no better way to do this than manually.
static struct MenuMouseData_t
{
    char const *name;
    int buttonIndex;
    int doubleClick;
} const MenuMouseData[]  = {
    { "Left",       0, 0, },
    { "Right",      1, 0, },
    { "Middle",     2, 0, },
    { "Button 4",   3, 0, },
    { "Button 5",   6, 0, },

    { "Wheel Up",   4, 0, },
    { "Wheel Down", 5, 0, },

    { "Double Click Left",      0, 1, },
    { "Double Click Right",     1, 1, },
    { "Double Click Middle",    2, 1, },
    { "Double Click Button 4",  3, 1, },
    { "Double Click Button 5",  6, 1, },
};

static MenuOption_t MEO_MOUSEJOYSETUPBTNS_TEMPLATE = MAKE_MENUOPTION( &MF_Minifont, &MEOS_Gamefuncs, NULL );
static MenuOption_t MEO_MOUSESETUPBTNS[ARRAY_SIZE(MenuMouseData)];
static MenuEntry_t ME_MOUSEJOYSETUPBTNS_TEMPLATE = MAKE_MENUENTRY( NULL, &MF_Minifont, &MEF_FuncList, NULL, Option );
static MenuEntry_t ME_MOUSESETUPBTNS[ARRAY_SIZE(MenuMouseData)];
static MenuEntry_t *MEL_MOUSESETUPBTNS[ARRAY_SIZE(MenuMouseData)];

static MenuLink_t MEO_MOUSESETUP_BTNS = { MENU_MOUSEBTNS, MA_Advance, };
static MenuEntry_t ME_MOUSESETUP_BTNS = MAKE_MENUENTRY( "Button assignment", &MF_Redfont, &MEF_BigOptionsRtSections, &MEO_MOUSESETUP_BTNS, Link );
static MenuRangeFloat_t MEO_MOUSESETUP_SENSITIVITY = MAKE_MENURANGE( &CONTROL_MouseSensitivity, &MF_Redfont, 1.f, 50.f, 50.f, 100, DisplayTypeInteger|EnforceIntervals );
static MenuEntry_t ME_MOUSESETUP_SENSITIVITY = MAKE_MENUENTRY( "Sensitivity:", &MF_Redfont, &MEF_BigOptionsRtSections, &MEO_MOUSESETUP_SENSITIVITY, RangeFloat );

#ifndef EDUKE32_RETAIL_MENU
static char const *MEOSN_MOUSESETUP_AIM_TYPE [] = { "Toggle", "Hold" };
static MenuOptionSet_t MEOS_MOUSESETUP_AIM_TYPE = MAKE_MENUOPTIONSET(MEOSN_MOUSESETUP_AIM_TYPE, NULL, 0x2);
static MenuOption_t MEO_MOUSESETUP_MOUSEAIMINGTYPE = MAKE_MENUOPTION(&MF_Redfont, &MEOS_MOUSESETUP_AIM_TYPE, &ud.mouseaiming);
static MenuEntry_t ME_MOUSESETUP_MOUSEAIMINGTYPE = MAKE_MENUENTRY("Aiming type:", &MF_Redfont, &MEF_BigOptionsRtSections, &MEO_MOUSESETUP_MOUSEAIMINGTYPE, Option);
static MenuOption_t MEO_MOUSESETUP_MOUSEAIMING = MAKE_MENUOPTION( &MF_Redfont, &MEOS_NoYes, &g_myAimMode );
static MenuEntry_t ME_MOUSESETUP_MOUSEAIMING = MAKE_MENUENTRY( "Vertical aiming:", &MF_Redfont, &MEF_BigOptionsRtSections, &MEO_MOUSESETUP_MOUSEAIMING, Option );
#endif
static MenuOption_t MEO_MOUSESETUP_INVERT = MAKE_MENUOPTION( &MF_Redfont, &MEOS_YesNo, &ud.mouseflip );
static MenuEntry_t ME_MOUSESETUP_INVERT = MAKE_MENUENTRY( "Inverted aiming:", &MF_Redfont, &MEF_BigOptionsRtSections, &MEO_MOUSESETUP_INVERT, Option );

static MenuRangeFloat_t MEO_MOUSESETUP_XSENSITIVITY = MAKE_MENURANGE( &CONTROL_MouseAxesSensitivity[0], &MF_Redfont, 0.f, 50.f, 50.f, 101, DisplayTypeInteger|EnforceIntervals );
static MenuEntry_t ME_MOUSESETUP_HORIZONTALSENSITIVITY = MAKE_MENUENTRY( "Horiz sens.:", &MF_Redfont, &MEF_BigOptionsRtSections, &MEO_MOUSESETUP_XSENSITIVITY, RangeFloat );

static MenuRangeFloat_t MEO_MOUSESETUP_YSENSITIVITY = MAKE_MENURANGE( &CONTROL_MouseAxesSensitivity[1], &MF_Redfont, 0.f, 50.f, 50.f, 101, DisplayTypeInteger|EnforceIntervals );
static MenuEntry_t ME_MOUSESETUP_VERTICALSENSITIVITY = MAKE_MENUENTRY( "Vert sens.:", &MF_Redfont, &MEF_BigOptionsRtSections, &MEO_MOUSESETUP_YSENSITIVITY, RangeFloat );

static MenuEntry_t *MEL_MOUSESETUP[] = {
    &ME_MOUSESETUP_SENSITIVITY,
    &ME_MOUSESETUP_HORIZONTALSENSITIVITY,
    &ME_MOUSESETUP_VERTICALSENSITIVITY,
    &ME_MOUSESETUP_INVERT,
    &ME_MOUSESETUP_BTNS,
    &ME_Space2_Redfont,
#ifndef EDUKE32_RETAIL_MENU
    &ME_MOUSESETUP_MOUSEAIMINGTYPE,
    &ME_MOUSESETUP_MOUSEAIMING,
#endif
};

#ifdef EDUKE32_ANDROID_MENU
static MenuRangeFloat_t MEO_TOUCHSETUP_SENSITIVITY_MOVE = MAKE_MENURANGE(&droidinput.forward_sens, &MF_Redfont, 1.f, 9.f, 0.f, 17, 1 + EnforceIntervals);
static MenuEntry_t ME_TOUCHSETUP_SENSITIVITY_MOVE = MAKE_MENUENTRY("Running:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_TOUCHSETUP_SENSITIVITY_MOVE, RangeFloat);

static MenuRangeFloat_t MEO_TOUCHSETUP_SENSITIVITY_STRAFE = MAKE_MENURANGE(&droidinput.strafe_sens, &MF_Redfont, 1.f, 9.f, 0.f, 17, 1 + EnforceIntervals);
static MenuEntry_t ME_TOUCHSETUP_SENSITIVITY_STRAFE = MAKE_MENUENTRY("Strafing:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_TOUCHSETUP_SENSITIVITY_STRAFE, RangeFloat);

static MenuRangeFloat_t MEO_TOUCHSETUP_SENSITIVITY_LOOK = MAKE_MENURANGE(&droidinput.pitch_sens, &MF_Redfont, 1.f, 9.f, 0.f, 17, 1 + EnforceIntervals);
static MenuEntry_t ME_TOUCHSETUP_SENSITIVITY_LOOK = MAKE_MENUENTRY("Looking:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_TOUCHSETUP_SENSITIVITY_LOOK, RangeFloat);

static MenuRangeFloat_t MEO_TOUCHSETUP_SENSITIVITY_TURN = MAKE_MENURANGE(&droidinput.yaw_sens, &MF_Redfont, 1.f, 9.f, 0.f, 17, 1 + EnforceIntervals);
static MenuEntry_t ME_TOUCHSETUP_SENSITIVITY_TURN = MAKE_MENUENTRY("Turning:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_TOUCHSETUP_SENSITIVITY_TURN, RangeFloat);

static MenuOption_t MEO_TOUCHSETUP_INVERT = MAKE_MENUOPTION(&MF_Redfont, &MEOS_NoYes, &droidinput.invertLook);
static MenuEntry_t ME_TOUCHSETUP_INVERT = MAKE_MENUENTRY("Invert look:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_TOUCHSETUP_INVERT, Option);

MAKE_MENU_TOP_ENTRYLINK("Sensitivity", MEF_CenterMenu, TOUCHSENS, MENU_TOUCHSENS);
MAKE_MENU_TOP_ENTRYLINK("Button Setup", MEF_CenterMenu, TOUCHBUTTONS, MENU_TOUCHBUTTONS);

static MenuEntry_t *MEL_TOUCHSETUP [] = {
    &ME_TOUCHSENS,
    &ME_TOUCHBUTTONS,
};

static MenuEntry_t *MEL_TOUCHSENS [] = {
    &ME_TOUCHSETUP_SENSITIVITY_MOVE,
    &ME_TOUCHSETUP_SENSITIVITY_STRAFE,
    &ME_TOUCHSETUP_SENSITIVITY_LOOK,
    &ME_TOUCHSETUP_SENSITIVITY_TURN,
    &ME_Space2_Redfont,
    &ME_TOUCHSETUP_INVERT,
};
#endif

static MenuOption_t MEO_JOYSTICK_ENABLE = MAKE_MENUOPTION( &MF_Redfont, &MEOS_NoYes, &ud.setup.usejoystick );
static MenuEntry_t ME_JOYSTICK_ENABLE = MAKE_MENUENTRY( "Use Controller:", &MF_Redfont, &MEF_BigOptionsRtSections, &MEO_JOYSTICK_ENABLE, Option );

static char const *MEOSN_JOYSTICK_CONTROLLER[] = { "Player 1", "Player 2", "Player 3", "Player 4", };
static int32_t MEOSV_JOYSTICK_CONTROLLER[] = { 0, 1, 2, 3, };
static MenuOptionSet_t MEOS_JOYSTICK_CONTROLLER = MAKE_MENUOPTIONSET(MEOSN_JOYSTICK_CONTROLLER, MEOSV_JOYSTICK_CONTROLLER, 0x0);
static MenuOption_t MEO_JOYSTICK_CONTROLLER = MAKE_MENUOPTION(&MF_Redfont, &MEOS_JOYSTICK_CONTROLLER, &g_menuJoystickController);
static MenuEntry_t ME_JOYSTICK_CONTROLLER = MAKE_MENUENTRY("Edit player:", &MF_Redfont, &MEF_BigOptionsRtSections, &MEO_JOYSTICK_CONTROLLER, Option);

MAKE_MENU_TOP_ENTRYLINK( "Button Assignment", MEF_BigOptionsRtSections, JOYSTICK_EDITBUTTONS, MENU_JOYSTICKBTNS );
MAKE_MENU_TOP_ENTRYLINK( "Advanced", MEF_BigOptionsRtSections, JOYSTICK_ADV, MENU_JOYSTICKADV );

static MenuRangeFloat_t MEO_JOYSTICK_HORIZONTALAIMSENSITIVITY = MAKE_MENURANGE( NULL, &MF_Redfont, 1.f, 10.f, 10.f, 91, DisplayTypeInteger|EnforceIntervals );
static MenuEntry_t ME_JOYSTICK_HORIZONTALAIMSENSITIVITY = MAKE_MENUENTRY( "Horiz sens.:", &MF_Redfont, &MEF_BigSliders, &MEO_JOYSTICK_HORIZONTALAIMSENSITIVITY, RangeFloat );

static MenuRangeFloat_t MEO_JOYSTICK_VERTICALAIMSENSITIVITY = MAKE_MENURANGE( NULL, &MF_Redfont, 1.f, 10.f, 10.f, 91, DisplayTypeInteger|EnforceIntervals );
static MenuEntry_t ME_JOYSTICK_VERTICALAIMSENSITIVITY = MAKE_MENUENTRY( "Vert sens.:", &MF_Redfont, &MEF_BigSliders, &MEO_JOYSTICK_VERTICALAIMSENSITIVITY, RangeFloat );

/*
static MenuRangeInt32_t MEO_JOYSTICK_RUMBLE = MAKE_MENURANGE(&ud.rumble, &MF_Bluefont, 0, 4, 0, 5, 0);
*/
static MenuOption_t MEO_JOYSTICK_RUMBLE = MAKE_MENUOPTION( &MF_Redfont, &MEOS_NoYes, &ud.config.controllerRumble );
static MenuEntry_t ME_JOYSTICK_RUMBLE  = MAKE_MENUENTRY( "Rumble:", &MF_Redfont, &MEF_BigSliders, &MEO_JOYSTICK_RUMBLE, Option );

static MenuOption_t MEO_JOYSTICK_LOOKINVERT = MAKE_MENUOPTION( &MF_Redfont, &MEOS_NoYes, NULL );
static MenuEntry_t ME_JOYSTICK_LOOKINVERT = MAKE_MENUENTRY( "Inverted aiming:", &MF_Redfont, &MEF_BigSliders, &MEO_JOYSTICK_LOOKINVERT, Option );

static MenuLink_t MEO_JOYSTICK_DEFAULTS = { MENU_JOYDEFAULTVERIFY, MA_None, };
static MenuEntry_t ME_JOYSTICK_DEFAULTS = MAKE_MENUENTRY( "Reset To Defaults", &MF_Redfont, &MEF_BigOptionsRtSections, &MEO_JOYSTICK_DEFAULTS, Link );

static MenuEntry_t *MEL_JOYSTICKSETUP[] = {
    &ME_JOYSTICK_CONTROLLER,
    &ME_Space6_Redfont,
    &ME_JOYSTICK_HORIZONTALAIMSENSITIVITY,
    &ME_JOYSTICK_VERTICALAIMSENSITIVITY,
    &ME_JOYSTICK_RUMBLE,
    &ME_JOYSTICK_LOOKINVERT,
    &ME_JOYSTICK_ADV,
    &ME_Space6_Redfont,
    &ME_JOYSTICK_DEFAULTS,
};

MAKE_MENU_TOP_ENTRYLINK( "Edit Analog Inputs", MEF_BigOptionsRtSections, JOYSTICK_EDITAXES, MENU_JOYSTICKAXES );

static MenuRangeInt32_t MEO_JOYSTICK_WEIGHTED_AIMING = MAKE_MENURANGE(&ud.config.JoystickAimWeight , &MF_Bluefont, 0, 8, 0, 9, 0 );
static MenuEntry_t ME_JOYSTICK_WEIGHTED_AIMING = MAKE_MENUENTRY( "Weighted aiming:", &MF_Redfont, &MEF_BigSliders, &MEO_JOYSTICK_WEIGHTED_AIMING, RangeInt32 );

static char const *MEOSN_JOYSTICK_VIEW_CENTERING[] = { "Off", "Slow", "Med", "Fast", };
static int32_t MEOSV_JOYSTICK_VIEW_CENTERING[] = { 0, 1, 5, 8, };
static MenuOptionSet_t MEOS_JOYSTICK_VIEW_CENTERING = MAKE_MENUOPTIONSET( MEOSN_JOYSTICK_VIEW_CENTERING, MEOSV_JOYSTICK_VIEW_CENTERING, 0x2 );
static MenuOption_t MEO_JOYSTICK_VIEW_CENTERING = MAKE_MENUOPTION( &MF_Redfont, &MEOS_JOYSTICK_VIEW_CENTERING, &ud.config.JoystickViewCentering );
static MenuEntry_t ME_JOYSTICK_VIEW_CENTERING = MAKE_MENUENTRY( "View centering:", &MF_Redfont, &MEF_BigOptionsRtSections, &MEO_JOYSTICK_VIEW_CENTERING, Option );

static MenuOption_t MEO_JOYSTICK_AIM_ASSIST = MAKE_MENUOPTION( &MF_Redfont, &MEOS_OffOn, &ud.config.JoystickAimAssist );
static MenuEntry_t ME_JOYSTICK_AIM_ASSIST = MAKE_MENUENTRY( "Stick aim assist:", &MF_Redfont, &MEF_BigOptionsRtSections, &MEO_JOYSTICK_AIM_ASSIST, Option );

static MenuEntry_t *MEL_JOYSTICKADV[] = {
    &ME_JOYSTICK_CONTROLLER,
    &ME_Space6_Redfont,
    &ME_JOYSTICK_WEIGHTED_AIMING,
    &ME_JOYSTICK_VIEW_CENTERING,
    &ME_JOYSTICK_AIM_ASSIST,
    &ME_JOYSTICK_EDITBUTTONS,
    &ME_JOYSTICK_EDITAXES,
};


#define MAXJOYBUTTONSTRINGLENGTH 32

static char MenuJoystickNames[MAXJOYBUTTONSANDHATS][MAXJOYBUTTONSTRINGLENGTH];

static MenuOption_t MEO_JOYSTICKBTNS[MAXJOYBUTTONSANDHATS];
static MenuEntry_t ME_JOYSTICKBTNS[MAXJOYBUTTONSANDHATS];
static MenuEntry_t *MEL_JOYSTICKBTNS[MAXJOYBUTTONSANDHATS];

static MenuLink_t MEO_JOYSTICKAXES = { MENU_JOYSTICKAXIS, MA_Advance, };
static MenuEntry_t ME_JOYSTICKAXES_TEMPLATE = MAKE_MENUENTRY( NULL, &MF_Redfont, &MEF_BigSliders, &MEO_JOYSTICKAXES, Link );
static MenuEntry_t ME_JOYSTICKAXES[MAXJOYAXES];
static char MenuJoystickAxes[MAXJOYAXES][MAXJOYBUTTONSTRINGLENGTH];

static MenuEntry_t *MEL_JOYSTICKAXES[MAXJOYAXES];

static const char *MenuJoystickHatDirections[] = { "Up", "Right", "Down", "Left", };

static char const *MEOSN_JOYSTICKAXIS_ANALOG[] = { MenuGameFuncNone, "Horizontal aiming", "Move sideways", "Vertical aiming", "Move forward/back", };
static int32_t MEOSV_JOYSTICKAXIS_ANALOG[] = { -1, analog_turning, analog_strafing, analog_lookingupanddown, analog_moving, };
static MenuOptionSet_t MEOS_JOYSTICKAXIS_ANALOG = MAKE_MENUOPTIONSET( MEOSN_JOYSTICKAXIS_ANALOG, MEOSV_JOYSTICKAXIS_ANALOG, 0x0 );
static MenuOption_t MEO_JOYSTICKAXIS_ANALOG = MAKE_MENUOPTION( &MF_Bluefont, &MEOS_JOYSTICKAXIS_ANALOG, NULL );
static MenuEntry_t ME_JOYSTICKAXIS_ANALOG = MAKE_MENUENTRY( "Function:", &MF_Redfont, &MEF_BigSliders, &MEO_JOYSTICKAXIS_ANALOG, Option );

static MenuRangeFloat_t MEO_JOYSTICKAXIS_SENSITIVITY = MAKE_MENURANGE( NULL, &MF_Redfont, .2f, 10.f, 10.f, 50, DisplayTypeInteger|EnforceIntervals );
static MenuEntry_t ME_JOYSTICKAXIS_SENSITIVITY = MAKE_MENUENTRY( "Sensitivity:", &MF_Redfont, &MEF_BigOptionsRtSections, &MEO_JOYSTICKAXIS_SENSITIVITY, RangeFloat );

static MenuOption_t MEO_JOYSTICKAXIS_INVERT = MAKE_MENUOPTION( &MF_Redfont, &MEOS_OffOn, NULL );
static MenuEntry_t ME_JOYSTICKAXIS_INVERT = MAKE_MENUENTRY( "Invert input:", &MF_Redfont, &MEF_BigSliders, &MEO_JOYSTICKAXIS_INVERT, Option );
static MenuRangeInt32_t MEO_JOYSTICKAXIS_DEAD = MAKE_MENURANGE( NULL, &MF_Bluefont, 0, 4000, 0, 21, EnforceIntervals );
static MenuEntry_t ME_JOYSTICKAXIS_DEAD = MAKE_MENUENTRY( "Dead zone:", &MF_Redfont, &MEF_BigSliders, &MEO_JOYSTICKAXIS_DEAD, RangeInt32 );
static MenuRangeInt32_t MEO_JOYSTICKAXIS_SATU = MAKE_MENURANGE( NULL, &MF_Bluefont, 6000, 10000, 0, 21, EnforceIntervals );
static MenuEntry_t ME_JOYSTICKAXIS_SATU = MAKE_MENUENTRY( "Saturation:", &MF_Redfont, &MEF_BigSliders, &MEO_JOYSTICKAXIS_SATU, RangeInt32 );

static MenuOption_t MEO_JOYSTICKAXIS_DIGITALNEGATIVE = MAKE_MENUOPTION( &MF_Minifont, &MEOS_Gamefuncs, NULL );
static MenuEntry_t ME_JOYSTICKAXIS_DIGITALNEGATIVE = MAKE_MENUENTRY( "Digital -", &MF_Bluefont, &MEF_BigSliders, &MEO_JOYSTICKAXIS_DIGITALNEGATIVE, Option );
static MenuOption_t MEO_JOYSTICKAXIS_DIGITALPOSITIVE = MAKE_MENUOPTION( &MF_Minifont, &MEOS_Gamefuncs, NULL );
static MenuEntry_t ME_JOYSTICKAXIS_DIGITALPOSITIVE = MAKE_MENUENTRY( "Digital +", &MF_Bluefont, &MEF_BigSliders, &MEO_JOYSTICKAXIS_DIGITALPOSITIVE, Option );

static MenuOption_t MEO_JOYSTICKAXIS_TRIGGERFUNCTION = MAKE_MENUOPTION( &MF_Bluefont, &MEOS_Gamefuncs, NULL );
static MenuEntry_t ME_JOYSTICKAXIS_TRIGGERFUNCTION = MAKE_MENUENTRY( "Function:", &MF_Redfont, &MEF_BigSliders, &MEO_JOYSTICKAXIS_TRIGGERFUNCTION, Option );

static MenuEntry_t *MEL_JOYSTICKAXIS[] = {
    &ME_JOYSTICKAXIS_ANALOG,
    &ME_JOYSTICKAXIS_TRIGGERFUNCTION,
    &ME_JOYSTICKAXIS_SENSITIVITY,
    &ME_JOYSTICKAXIS_INVERT,
    &ME_JOYSTICKAXIS_DEAD,
    &ME_JOYSTICKAXIS_SATU,
    &ME_Space8_Redfont,
    &ME_JOYSTICKAXIS_DIGITALNEGATIVE,
    &ME_JOYSTICKAXIS_DIGITALPOSITIVE,
};

static MenuEntry_t *MEL_INTERNAL_JOYSTICKAXIS_DIGITAL[] = {
    &ME_JOYSTICKAXIS_DIGITALNEGATIVE,
    &ME_JOYSTICKAXIS_DIGITALPOSITIVE,
};

#ifdef USE_OPENGL
static MenuOption_t MEO_RENDERERSETUP_HIGHTILE = MAKE_MENUOPTION( &MF_Redfont, &MEOS_NoYes, &usehightile );
static MenuEntry_t ME_RENDERERSETUP_HIGHTILE = MAKE_MENUENTRY( "24-bit textures:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_RENDERERSETUP_HIGHTILE, Option );

static char const *MEOSN_RENDERERSETUP_TEXQUALITY [] = { "Full", "Half", "Barf", };
static MenuOptionSet_t MEOS_RENDERERSETUP_TEXQUALITY = MAKE_MENUOPTIONSET(MEOSN_RENDERERSETUP_TEXQUALITY, NULL, 0x2);
static MenuOption_t MEO_RENDERERSETUP_TEXQUALITY = MAKE_MENUOPTION(&MF_Redfont, &MEOS_RENDERERSETUP_TEXQUALITY, &r_downsize);
static MenuEntry_t ME_RENDERERSETUP_TEXQUALITY = MAKE_MENUENTRY("GL texture quality:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_RENDERERSETUP_TEXQUALITY, Option);


static MenuOption_t MEO_RENDERERSETUP_PRECACHE = MAKE_MENUOPTION( &MF_Redfont, &MEOS_OffOn, &ud.config.useprecache );
static MenuEntry_t ME_RENDERERSETUP_PRECACHE = MAKE_MENUENTRY( "Cache whole map:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_RENDERERSETUP_PRECACHE, Option );
# ifndef EDUKE32_GLES
static char const *MEOSN_RENDERERSETUP_TEXCACHE[] = { "Off", "On", "Compr.", };
static MenuOptionSet_t MEOS_RENDERERSETUP_TEXCACHE = MAKE_MENUOPTIONSET( MEOSN_RENDERERSETUP_TEXCACHE, NULL, 0x2 );
static MenuOption_t MEO_RENDERERSETUP_TEXCACHE = MAKE_MENUOPTION( &MF_Redfont, &MEOS_RENDERERSETUP_TEXCACHE, &glusetexcache );
static MenuEntry_t ME_RENDERERSETUP_TEXCACHE = MAKE_MENUENTRY( "Disk cache:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_RENDERERSETUP_TEXCACHE, Option );
# endif
//# ifdef USE_GLEXT
//static MenuOption_t MEO_RENDERERSETUP_DETAILTEX = MAKE_MENUOPTION( &MF_Redfont, &MEOS_NoYes, &r_detailmapping );
//static MenuEntry_t ME_RENDERERSETUP_DETAILTEX = MAKE_MENUENTRY( "Detail textures:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_RENDERERSETUP_DETAILTEX, Option );
//static MenuOption_t MEO_RENDERERSETUP_GLOWTEX = MAKE_MENUOPTION(&MF_Redfont, &MEOS_NoYes, &r_glowmapping);
//static MenuEntry_t ME_RENDERERSETUP_GLOWTEX = MAKE_MENUENTRY("Glow textures:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_RENDERERSETUP_GLOWTEX, Option);
//# endif
static MenuOption_t MEO_RENDERERSETUP_MODELS = MAKE_MENUOPTION( &MF_Redfont, &MEOS_NoYes, &usemodels );
static MenuEntry_t ME_RENDERERSETUP_MODELS = MAKE_MENUENTRY( "3D models:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_RENDERERSETUP_MODELS, Option );
#endif

#ifdef POLYMER
static MenuLink_t MEO_RENDERERSETUP_POLYMER = { MENU_POLYMER, MA_Advance, };
static MenuEntry_t ME_RENDERERSETUP_POLYMER = MAKE_MENUENTRY( "Polymer Setup", &MF_Redfont, &MEF_BigOptionsRt, &MEO_RENDERERSETUP_POLYMER, Link );

static char const *MEOSN_POLYMER_LIGHTS [] = { "Off", "Full", "Map only", };
static MenuOptionSet_t MEOS_POLYMER_LIGHTS = MAKE_MENUOPTIONSET(MEOSN_POLYMER_LIGHTS, NULL, 0x2);
static MenuOption_t MEO_POLYMER_LIGHTS = MAKE_MENUOPTION(&MF_Redfont, &MEOS_POLYMER_LIGHTS, &pr_lighting);
static MenuEntry_t ME_POLYMER_LIGHTS = MAKE_MENUENTRY("Dynamic lights:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_POLYMER_LIGHTS, Option);

static MenuRangeInt32_t MEO_POLYMER_LIGHTPASSES = MAKE_MENURANGE(&r_pr_maxlightpasses, &MF_Redfont, 1, PR_MAXPLANELIGHTS, 1, PR_MAXPLANELIGHTS, DisplayTypeInteger);
static MenuEntry_t ME_POLYMER_LIGHTPASSES = MAKE_MENUENTRY("Light cnt:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_POLYMER_LIGHTPASSES, RangeInt32);

static MenuOption_t MEO_POLYMER_SHADOWS = MAKE_MENUOPTION(&MF_Redfont, &MEOS_OffOn, &pr_shadows);
static MenuEntry_t ME_POLYMER_SHADOWS = MAKE_MENUENTRY("Dynamic shadows:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_POLYMER_SHADOWS, Option);

static MenuRangeInt32_t MEO_POLYMER_SHADOWCOUNT = MAKE_MENURANGE(&pr_shadowcount, &MF_Redfont, 1, 64, 1, 64, DisplayTypeInteger);
static MenuEntry_t ME_POLYMER_SHADOWCOUNT = MAKE_MENUENTRY("Shadow cnt:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_POLYMER_SHADOWCOUNT, RangeInt32);

static char const *MEOSN_POLYMER_SHADOWDETAIL [] = { "128px", "256px", "512px", "1024px", "2048px", "4096px", "8192px" };
static MenuOptionSet_t MEOS_POLYMER_SHADOWDETAIL = MAKE_MENUOPTIONSET(MEOSN_POLYMER_SHADOWDETAIL, NULL, 0x2);
static MenuOption_t MEO_POLYMER_SHADOWDETAIL = MAKE_MENUOPTION(&MF_Redfont, &MEOS_POLYMER_SHADOWDETAIL, &pr_shadowdetail);
static MenuEntry_t ME_POLYMER_SHADOWDETAIL = MAKE_MENUENTRY("Shadow res:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_POLYMER_SHADOWDETAIL, Option);
#endif

#ifdef USE_OPENGL
static MenuEntry_t *MEL_RENDERERSETUP[] = {
#ifdef TEXFILTER_MENU_OPTIONS
    &ME_RENDERERSETUP_TEXFILTER,
    &ME_RENDERERSETUP_ANISOTROPY,
#endif
    &ME_RENDERERSETUP_HIGHTILE,
//# ifdef USE_GLEXT
//    &ME_RENDERERSETUP_DETAILTEX,
//    &ME_RENDERERSETUP_GLOWTEX,
//# endif
    //&ME_RENDERERSETUP_TEXQUALITY,
    &ME_RENDERERSETUP_PRECACHE,
# ifndef EDUKE32_GLES
    &ME_RENDERERSETUP_TEXCACHE,
# endif
    &ME_RENDERERSETUP_MODELS,
#ifdef POLYMER
    &ME_RENDERERSETUP_POLYMER,
#endif
};

#ifdef POLYMER
static MenuEntry_t *MEL_RENDERERSETUP_POLYMER [] = {
    &ME_POLYMER_LIGHTS,
    &ME_POLYMER_LIGHTPASSES,
    &ME_POLYMER_SHADOWS,
    &ME_POLYMER_SHADOWCOUNT,
    &ME_POLYMER_SHADOWDETAIL,
};
#endif
#endif

#ifdef EDUKE32_ANDROID_MENU
static MenuRangeFloat_t MEO_COLCORR_GAMMA = MAKE_MENURANGE( &g_videoGamma, &MF_Bluefont, 1.f, MAX_GAMMA, 0.f, 39, DisplayTypeInteger );
#else
static MenuRangeFloat_t MEO_COLCORR_GAMMA = MAKE_MENURANGE( &g_videoGamma, &MF_Bluefont, MIN_GAMMA, MAX_GAMMA, 0.f, 51, DisplayTypePercent );
#endif
static MenuEntry_t ME_COLCORR_GAMMA = MAKE_MENUENTRY( "Brightness:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_COLCORR_GAMMA, RangeFloat );

static MenuRangeFloat_t MEO_COLCORR_CONTRAST = MAKE_MENURANGE( &g_videoContrast, &MF_Bluefont, MIN_CONTRAST, MAX_CONTRAST, 0.f, 51, DisplayTypePercent );
static MenuEntry_t ME_COLCORR_CONTRAST = MAKE_MENUENTRY( "Contrast:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_COLCORR_CONTRAST, RangeFloat );

static MenuRangeFloat_t MEO_COLCORR_SATURATION = MAKE_MENURANGE( &g_videoSaturation, &MF_Bluefont, MIN_SATURATION, MAX_SATURATION, 0.f, 51, DisplayTypePercent );
static MenuEntry_t ME_COLCORR_SATURATION = MAKE_MENUENTRY( "Saturation:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_COLCORR_SATURATION, RangeFloat );

static MenuLink_t MEO_COLCORR_RESET = { MENU_COLCORRRESETVERIFY, MA_None, };
static MenuEntry_t ME_COLCORR_RESET = MAKE_MENUENTRY( "Reset To Defaults", &MF_Redfont, &MEF_BigOptionsRt, &MEO_COLCORR_RESET, Link );
#ifdef EDUKE32_ANDROID_MENU
#define MIN_VISIBILITY 1.f
#else
#define MIN_VISIBILITY 0.02f
#endif
#define MAX_VISIBILITY 2.f
#define MIN_SPLIT_BRIGHTNESS 1.f
#define MAX_SPLIT_BRIGHTNESS 4.f
#ifndef EDUKE32_RETAIL_MENU
static MenuRangeFloat_t MEO_COLCORR_AMBIENT = MAKE_MENURANGE( &r_ambientlight, &MF_Bluefont, MIN_VISIBILITY, MAX_VISIBILITY, 0.f, 98, DisplayTypePercent);
static MenuEntry_t ME_COLCORR_AMBIENT = MAKE_MENUENTRY( "Visibility:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_COLCORR_AMBIENT, RangeFloat );
static MenuRangeFloat_t MEO_COLCORR_SPLITBRIGHT = MAKE_MENURANGE( &r_splitscreen_brightness, &MF_Bluefont, MIN_SPLIT_BRIGHTNESS, MAX_SPLIT_BRIGHTNESS, 0.f, 61, DisplayTypePercent );
static MenuEntry_t ME_COLCORR_SPLITBRIGHT = MAKE_MENUENTRY( "Luminosity:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_COLCORR_SPLITBRIGHT, RangeFloat );
#endif
static MenuEntry_t *MEL_COLCORR[] = {
    &ME_COLCORR_GAMMA,
#ifndef EDUKE32_ANDROID_MENU
    &ME_COLCORR_CONTRAST,
    &ME_COLCORR_SATURATION,
#endif
#ifndef EDUKE32_RETAIL_MENU
    &ME_COLCORR_AMBIENT,
    &ME_COLCORR_SPLITBRIGHT,
#endif
    &ME_Space8_Redfont,
    &ME_COLCORR_RESET,
};

static MenuEntry_t *MEL_SCREENSETUP[] = {
#ifdef EDUKE32_ANDROID_MENU
    &ME_SCREENSETUP_STATUSBARONTOP,
#endif
    &ME_SCREENSETUP_HUDSTYLE,
    &ME_SCREENSETUP_SCREENSIZE,
    &ME_SCREENSETUP_SBARSIZE,

    &ME_SCREENSETUP_CROSSHAIR,
    &ME_SCREENSETUP_CROSSHAIRSIZE,

    &ME_SCREENSETUP_LEVELSTATS,
    &ME_SCREENSETUP_TEXTSIZE,

    &ME_SCREENSETUP_SHOWPICKUPMESSAGES,
};

// Save and load will be filled in before every viewing of the save/load screen.
static MenuLink_t MEO_LOAD = { MENU_LOADVERIFY, MA_None, };
static MenuEntry_t ME_LOAD_TEMPLATE = MAKE_MENUENTRY( NULL, &MF_Minifont, &MEF_LoadSave, &MEO_LOAD, Link );
static MenuEntry_t ME_LOAD_EMPTY = MAKE_MENUENTRY( NULL, &MF_Minifont, &MEF_LoadSave, nullptr, Dummy );
static MenuEntry_t *ME_LOAD;
static MenuEntry_t **MEL_LOAD;

static char const s_NewSaveGame[] = "(New Save Game)";
static MenuString_t MEO_SAVE_TEMPLATE = MAKE_MENUSTRING( NULL, &MF_Minifont, MAXSAVEGAMENAME, 0 );
static MenuString_t MEO_SAVE_NEW = MAKE_MENUSTRING( NULL, &MF_Minifont, MAXSAVEGAMENAME, 0 );
static MenuString_t *MEO_SAVE;
static MenuEntry_t ME_SAVE_TEMPLATE = MAKE_MENUENTRY( NULL, &MF_Minifont, &MEF_LoadSave, &MEO_SAVE_TEMPLATE, String );
static MenuEntry_t ME_SAVE_NEW = MAKE_MENUENTRY( s_NewSaveGame, &MF_Minifont, &MEF_LoadSave, &MEO_SAVE_NEW, String );
static MenuEntry_t *ME_SAVE;
static MenuEntry_t **MEL_SAVE;

#ifdef __linux__
static int32_t alsadevice;
static std::vector<alsa_mididevinfo_t> alsadevices;
#endif

static int32_t soundrate, soundvoices, musicdevice, opl3stereo, extmusic;
static char sf2bankfile[BMAX_PATH];
static MenuOption_t MEO_SOUND = MAKE_MENUOPTION( &MF_Redfont, &MEOS_OffOn, &ud.config.SoundToggle );
static MenuEntry_t ME_SOUND = MAKE_MENUENTRY( "Sound:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_SOUND, Option );

static MenuOption_t MEO_SOUND_MUSIC = MAKE_MENUOPTION( &MF_Redfont, &MEOS_OffOn, &ud.config.MusicToggle );
static MenuEntry_t ME_SOUND_MUSIC = MAKE_MENUENTRY( "Music:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_SOUND_MUSIC, Option );

static char const s_Volume[] = "Volume:";

static MenuRangeInt32_t MEO_SOUND_VOLUME_MASTER = MAKE_MENURANGE( &ud.config.MasterVolume, &MF_Redfont, 0, 255, 0, 33, DisplayTypePercent );
static MenuEntry_t ME_SOUND_VOLUME_MASTER = MAKE_MENUENTRY( "Master:", &MF_Redfont, &MEF_BigOptions_Apply, &MEO_SOUND_VOLUME_MASTER, RangeInt32 );

static MenuRangeInt32_t MEO_SOUND_VOLUME_FX = MAKE_MENURANGE( &ud.config.FXVolume, &MF_Redfont, 0, 255, 0, 33, DisplayTypePercent );
static MenuEntry_t ME_SOUND_VOLUME_FX = MAKE_MENUENTRY( "SFX:", &MF_Redfont, &MEF_BigOptions_Apply, &MEO_SOUND_VOLUME_FX, RangeInt32 );


static MenuRangeInt32_t MEO_SOUND_VOLUME_MUSIC = MAKE_MENURANGE( &ud.config.MusicVolume, &MF_Redfont, 0, 255, 0, 33, DisplayTypePercent );
static MenuEntry_t ME_SOUND_VOLUME_MUSIC = MAKE_MENUENTRY( s_Volume, &MF_Redfont, &MEF_BigOptions_Apply, &MEO_SOUND_VOLUME_MUSIC, RangeInt32 );

#ifndef EDUKE32_STANDALONE
static MenuOption_t MEO_SOUND_DUKETALK = MAKE_MENUOPTION(&MF_Redfont, &MEOS_NoYes, NULL);
static MenuEntry_t ME_SOUND_DUKETALK = MAKE_MENUENTRY( "Duke talk:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_SOUND_DUKETALK, Option );
#else
static MenuOption_t MEO_SOUND_DUKETALK = MAKE_MENUOPTION(&MF_Redfont, &MEOS_YesNo, NULL);
static MenuEntry_t ME_SOUND_DUKETALK = MAKE_MENUENTRY("Silent protagonist:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_SOUND_DUKETALK, Option);
#endif

static MenuRangeInt32_t MEO_SOUND_VOLUME_VOICE = MAKE_MENURANGE( &ud.config.VoiceVolume, &MF_Redfont, 0, 255, 0, 33, DisplayTypePercent );
static MenuEntry_t ME_SOUND_VOLUME_VOICE = MAKE_MENUENTRY( "Speech:", &MF_Redfont, &MEF_BigOptions_Apply, &MEO_SOUND_VOLUME_VOICE, RangeInt32 );

static char const *MEOSN_SOUND_SAMPLINGRATE[] = { "22050Hz", "44100Hz", "48000Hz", };
static int32_t MEOSV_SOUND_SAMPLINGRATE[] = { 22050, 44100, 48000, };
static MenuOptionSet_t MEOS_SOUND_SAMPLINGRATE = MAKE_MENUOPTIONSET( MEOSN_SOUND_SAMPLINGRATE, MEOSV_SOUND_SAMPLINGRATE, 0x3 );
static MenuOption_t MEO_SOUND_SAMPLINGRATE = MAKE_MENUOPTION( &MF_Redfont, &MEOS_SOUND_SAMPLINGRATE, &soundrate );
static MenuEntry_t ME_SOUND_SAMPLINGRATE = MAKE_MENUENTRY( "Sample rate:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_SOUND_SAMPLINGRATE, Option );

#ifndef EDUKE32_RETAIL_MENU
static MenuOption_t MEO_SOUND_OPL3STEREO = MAKE_MENUOPTION(&MF_Redfont, &MEOS_NoYes, &opl3stereo);
static MenuEntry_t ME_SOUND_OPL3STEREO = MAKE_MENUENTRY( "OPL3 stereo mode:", &MF_Redfont, &MEF_BigOptionsRtSections, &MEO_SOUND_OPL3STEREO, Option );

static MenuRangeFloat_t MEO_SOUND_OPL3AMP
= MAKE_MENURANGE(&AL_PostAmp, &MF_Redfont, 1.f, 6.f, 6.f, 21, DisplayTypeInteger | EnforceIntervals);
static MenuEntry_t ME_SOUND_OPL3AMP = MAKE_MENUENTRY("OPL3 boost:", &MF_Redfont, &MEF_BigOptionsRtSections, &MEO_SOUND_OPL3AMP, RangeFloat);

#ifdef FORMAT_UPGRADE_ELIGIBLE
static MenuOption_t MEO_SOUND_EXTMUSIC = MAKE_MENUOPTION(&MF_Redfont, &MEOS_NoYes, &extmusic);
static MenuEntry_t  ME_SOUND_EXTMUSIC  = MAKE_MENUENTRY("Load OGG/FLAC music:", &MF_Redfont, &MEF_BigOptionsRtSections, &MEO_SOUND_EXTMUSIC, Option);
#endif

static MenuRangeInt32_t MEO_SOUND_NUMVOICES = MAKE_MENURANGE( &soundvoices, &MF_Redfont, 16, 128, 0, 8, DisplayTypeInteger );
static MenuEntry_t ME_SOUND_NUMVOICES = MAKE_MENUENTRY( "Voices:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_SOUND_NUMVOICES, RangeInt32 );

#ifdef __linux__
static char const *MEOSN_SOUND_ALSADEVICE[MAXVALIDMODES];
static MenuOptionSet_t MEOS_SOUND_ALSADEVICE = MAKE_MENUOPTIONSETDYN( MEOSN_SOUND_ALSADEVICE, NULL, 0, 0x0 );
static MenuOption_t MEO_SOUND_ALSADEVICE = MAKE_MENUOPTION( &MF_Redfont, &MEOS_SOUND_ALSADEVICE, &alsadevice );
static MenuEntry_t ME_SOUND_ALSADEVICE = MAKE_MENUENTRY( "Device:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_SOUND_ALSADEVICE, Option );
#endif

static char const *MEOSN_SOUND_MIDIDRIVER[] = {
    "OPL3 emu.",
#ifdef SPLITSCREEN_DESKTOP_WIN32
    "Windows MME",
#endif
    ".sf2 synth",
#ifdef __linux__
    "ALSA MIDI",
#endif
};
static int32_t MEOSV_SOUND_MIDIDRIVER[] = {
    ASS_OPL3,
#ifdef SPLITSCREEN_DESKTOP_WIN32
    ASS_WinMM,
#endif
    ASS_SF2,
#ifdef __linux__
    ASS_ALSA,
#endif
};

static MenuOptionSet_t MEOS_SOUND_MIDIDRIVER = MAKE_MENUOPTIONSET( MEOSN_SOUND_MIDIDRIVER, MEOSV_SOUND_MIDIDRIVER, 0x2 );
static MenuOption_t MEO_SOUND_MIDIDRIVER = MAKE_MENUOPTION( &MF_Redfont, &MEOS_SOUND_MIDIDRIVER, &musicdevice );
static MenuEntry_t ME_SOUND_MIDIDRIVER = MAKE_MENUENTRY( "MIDI driver:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_SOUND_MIDIDRIVER, Option );

static MenuLink_t MEO_SOUND_DEVSETUP = { MENU_SOUND_DEVSETUP, MA_Advance, };
static MenuEntry_t ME_SOUND_DEVSETUP = MAKE_MENUENTRY( "Device configuration", &MF_Redfont, &MEF_BigOptionsRt, &MEO_SOUND_DEVSETUP, Link );

static MenuLink_t MEO_SOUND_SF2 = { MENU_SOUND_SF2, MA_Advance, };
static MenuEntry_t ME_SOUND_SF2 = MAKE_MENUENTRY( sf2bankfile, &MF_Redfont, &MEF_BigOptionsRtSections, &MEO_SOUND_SF2, Link );
#endif

static MenuEntry_t ME_SOUND_RESTART = MAKE_MENUENTRY( "Apply Changes", &MF_Redfont, &MEF_BigOptions_Apply, &MEO_NULL, Link );

static MenuEntry_t *MEL_SOUND[] = {
    &ME_SOUND,
    &ME_SOUND_VOLUME_MASTER,
    &ME_SOUND_VOLUME_FX,
    &ME_SOUND_VOLUME_VOICE,
    &ME_SOUND_MUSIC,
    &ME_SOUND_VOLUME_MUSIC,
    &ME_SOUND_DUKETALK,
#ifndef EDUKE32_RETAIL_MENU
    &ME_SOUND_DEVSETUP,
#endif
};

static MenuEntry_t *MEL_SOUND_DEVSETUP[] = {
    &ME_SOUND_SAMPLINGRATE,
#ifndef EDUKE32_RETAIL_MENU
    &ME_SOUND_NUMVOICES,
    &ME_SOUND_MIDIDRIVER,
#ifdef __linux__
    &ME_SOUND_ALSADEVICE,
#endif
    &ME_SOUND_OPL3AMP,
    &ME_SOUND_OPL3STEREO,
    &ME_SOUND_SF2,
#ifdef FORMAT_UPGRADE_ELIGIBLE
    &ME_SOUND_EXTMUSIC,
#endif
#endif
    &ME_Space4_Redfont,
    &ME_SOUND_RESTART,
};


static MenuOption_t MEO_SAVESETUP_AUTOSAVE = MAKE_MENUOPTION( &MF_Redfont, &MEOS_OffOn, &ud.autosave );
static MenuEntry_t ME_SAVESETUP_AUTOSAVE = MAKE_MENUENTRY( "Checkpoints:", &MF_Redfont, &MEF_BigOptionsRt, &MEO_SAVESETUP_AUTOSAVE, Option );

static MenuOption_t MEO_SAVESETUP_AUTOSAVEDELETION = MAKE_MENUOPTION( &MF_Redfont, &MEOS_NoYes, &ud.autosavedeletion );
static MenuEntry_t ME_SAVESETUP_AUTOSAVEDELETION = MAKE_MENUENTRY( "Auto-Delete:", &MF_Redfont, &MEF_BigOptions_Apply, &MEO_SAVESETUP_AUTOSAVEDELETION, Option );
static MenuRangeInt32_t MEO_SAVESETUP_MAXAUTOSAVES = MAKE_MENURANGE( &ud.maxautosaves, &MF_Redfont, 1, 10, 0, 10, DisplayTypeInteger );
static MenuEntry_t ME_SAVESETUP_MAXAUTOSAVES = MAKE_MENUENTRY( "Limit:", &MF_Redfont, &MEF_BigOptions_Apply, &MEO_SAVESETUP_MAXAUTOSAVES, RangeInt32 );

static MenuEntry_t ME_SAVESETUP_CLEANUP = MAKE_MENUENTRY( "Clean Up Saves", &MF_Redfont, &MEF_BigOptionsRt, &MEO_NULL, Link );

#ifdef EDUKE32_STANDALONE
static MenuEntry_t ME_SAVESETUP_RESETSTATS = MAKE_MENUENTRY( "Reset Stats/Achievements", &MF_Redfont, &MEF_BigOptionsRt, &MEO_NULL, Link );
#endif

static MenuEntry_t *MEL_SAVESETUP[] = {
    &ME_SAVESETUP_AUTOSAVE,
    &ME_SAVESETUP_AUTOSAVEDELETION,
    &ME_SAVESETUP_MAXAUTOSAVES,
    &ME_SAVESETUP_CLEANUP,
#ifdef EDUKE32_STANDALONE
    &ME_SAVESETUP_RESETSTATS,
#endif
};


MAKE_MENU_TOP_ENTRYLINK( "Player Setup", MEF_CenterMenu, NETWORK_PLAYERSETUP, MENU_PLAYER );
MAKE_MENU_TOP_ENTRYLINK( "Join Game", MEF_CenterMenu, NETWORK_JOINGAME, MENU_NETJOIN );
MAKE_MENU_TOP_ENTRYLINK( "Host Game", MEF_CenterMenu, NETWORK_HOSTGAME, MENU_NETHOST );

static MenuEntry_t *MEL_NETWORK[] = {
    &ME_NETWORK_PLAYERSETUP,
    &ME_NETWORK_JOINGAME,
    &ME_NETWORK_HOSTGAME,
};

static char const *MEOSN_PLAYER_SETUP_PLAYER[] = { "Player 1", "Player 2", "Player 3", "Player 4", };
static int32_t MEOSV_PLAYER_SETUP_PLAYER[] = { 0, 1, 2, 3, };
static MenuOptionSet_t MEOS_PLAYER_SETUP_PLAYER = MAKE_MENUOPTIONSET( MEOSN_PLAYER_SETUP_PLAYER, MEOSV_PLAYER_SETUP_PLAYER, 0x0 );
static MenuOption_t MEO_PLAYER_SETUP_PLAYER = MAKE_MENUOPTION( &MF_Bluefont, &MEOS_PLAYER_SETUP_PLAYER, &g_menuPlayerSetupPlayer );
static MenuEntry_t ME_PLAYER_SETUP_PLAYER = MAKE_MENUENTRY( "Edit player:", &MF_Bluefont, &MEF_PlayerNarrow, &MEO_PLAYER_SETUP_PLAYER, Option );

static MenuString_t MEO_PLAYER_NAME = MAKE_MENUSTRING( szPlayerName, &MF_Bluefont, MAXPLAYERNAME, 0 );
static MenuEntry_t ME_PLAYER_NAME = MAKE_MENUENTRY( "Name", &MF_Bluefont, &MEF_PlayerNarrow, &MEO_PLAYER_NAME, String );
static char const *MEOSN_PLAYER_COLOR[] = { "Auto", "Blue", "Red", "Green", "Gray", "Dark gray", "Dark green", "Brown", "Dark blue", "Bright red", "Yellow", };
static int32_t MEOSV_PLAYER_COLOR[] = { 0, 9, 10, 11, 12, 13, 14, 15, 16, 21, 23, };
static MenuOptionSet_t MEOS_PLAYER_COLOR = MAKE_MENUOPTIONSET( MEOSN_PLAYER_COLOR, MEOSV_PLAYER_COLOR, 0x2 );
static MenuOption_t MEO_PLAYER_COLOR = MAKE_MENUOPTION( &MF_Bluefont, &MEOS_PLAYER_COLOR, &ud.color );
static MenuEntry_t ME_PLAYER_COLOR = MAKE_MENUENTRY( "Color", &MF_Bluefont, &MEF_PlayerNarrow, &MEO_PLAYER_COLOR, Option );
static char const *MEOSN_PLAYER_TEAM[] = { "Blue", "Red", "Green", "Gray", };
static MenuOptionSet_t MEOS_PLAYER_TEAM = MAKE_MENUOPTIONSET( MEOSN_PLAYER_TEAM, NULL, 0x2 );
static MenuOption_t MEO_PLAYER_TEAM = MAKE_MENUOPTION( &MF_Bluefont, &MEOS_PLAYER_TEAM, &ud.team );
static MenuEntry_t ME_PLAYER_TEAM = MAKE_MENUENTRY( "Team", &MF_Bluefont, &MEF_PlayerNarrow, &MEO_PLAYER_TEAM, Option );

static MenuOption_t MEO_PLAYER_AUTOAIM = MAKE_MENUOPTION( &MF_Bluefont, &MEOS_GAMESETUP_AIM_AUTO, NULL );
static MenuEntry_t ME_PLAYER_AUTOAIM = MAKE_MENUENTRY( "Auto aim", &MF_Bluefont, &MEF_PlayerNarrow, &MEO_PLAYER_AUTOAIM, Option );
static MenuOption_t MEO_PLAYER_ALWAYS_RUN = MAKE_MENUOPTION( &MF_Bluefont, &MEOS_NoYes, NULL );
static MenuEntry_t ME_PLAYER_ALWAYS_RUN = MAKE_MENUENTRY( "Auto run", &MF_Bluefont, &MEF_PlayerNarrow, &MEO_PLAYER_ALWAYS_RUN, Option );
static MenuOption_t MEO_PLAYER_EQUIP_PICKUPS = MAKE_MENUOPTION( &MF_Bluefont, &MEOS_GAMESETUP_WEAPSWITCH_PICKUP, NULL );
static MenuEntry_t ME_PLAYER_EQUIP_PICKUPS = MAKE_MENUENTRY( "Equip pickups", &MF_Bluefont, &MEF_PlayerNarrow, &MEO_PLAYER_EQUIP_PICKUPS, Option );
static MenuEntry_t ME_PLAYER_DISCONNECT = MAKE_MENUENTRY( "Disconnect player", &MF_Bluefont, &MEF_PlayerNarrow, &MEO_NULL, Link );

static MenuEntry_t *MEL_PLAYER[] = {
    &ME_PLAYER_SETUP_PLAYER,
    &ME_Space4_Bluefont,
    &ME_PLAYER_NAME,
    &ME_Space4_Bluefont,
    &ME_PLAYER_COLOR,
    &ME_Space4_Bluefont,
    &ME_PLAYER_TEAM,
    &ME_Space4_Bluefont,
    &ME_PLAYER_AUTOAIM,
    &ME_Space4_Bluefont,
    &ME_PLAYER_ALWAYS_RUN,
    &ME_Space4_Bluefont,
    &ME_PLAYER_EQUIP_PICKUPS,
    &ME_Space4_Bluefont,
    &ME_PLAYER_DISCONNECT,
};

static MenuString_t MEO_MACROS_TEMPLATE = MAKE_MENUSTRING( NULL, &MF_Bluefont, MAXRIDECULELENGTH, 0 );
static MenuString_t MEO_MACROS[10];
static MenuEntry_t ME_MACROS_TEMPLATE = MAKE_MENUENTRY( NULL, &MF_Bluefont, &MEF_Macros, &MEO_MACROS_TEMPLATE, String );
static MenuEntry_t ME_MACROS[MAXRIDECULE];
static MenuEntry_t *MEL_MACROS[MAXRIDECULE];

static char const *MenuUserMap = "User Map";
static char const *MenuSkillNone = "None";

static char const *MEOSN_NetGametypes[MAXGAMETYPES];
static char const *MEOSN_NetEpisodes[MAXVOLUMES+1];
static int32_t MEOSV_NetEpisodes[MAXVOLUMES+1];
static char const *MEOSN_NetLevels[MAXVOLUMES][MAXLEVELS];
static char const *MEOSN_NetSkills[MAXSKILLS+1];

static MenuLink_t MEO_NETHOST_OPTIONS = { MENU_NETOPTIONS, MA_Advance, };
static MenuEntry_t ME_NETHOST_OPTIONS = MAKE_MENUENTRY( "Game Options", &MF_Redfont, &MEF_VideoSetup, &MEO_NETHOST_OPTIONS, Link );
static MenuEntry_t ME_NETHOST_LAUNCH = MAKE_MENUENTRY( "Launch Game", &MF_Redfont, &MEF_VideoSetup, &MEO_NULL, Link );

static MenuEntry_t *MEL_NETHOST[] = {
    &ME_NETHOST_OPTIONS,
    &ME_NETHOST_LAUNCH,
};

static MenuOptionSet_t MEOS_NETOPTIONS_GAMETYPE = MAKE_MENUOPTIONSET( MEOSN_NetGametypes, NULL, 0x0 );
static MenuOption_t MEO_NETOPTIONS_GAMETYPE = MAKE_MENUOPTION( &MF_Bluefont, &MEOS_NETOPTIONS_GAMETYPE, &ud.m_coop );
static MenuEntry_t ME_NETOPTIONS_GAMETYPE = MAKE_MENUENTRY( "Game Type", &MF_Redfont, &MEF_NetSetup, &MEO_NETOPTIONS_GAMETYPE, Option );
static MenuOptionSet_t MEOS_NETOPTIONS_EPISODE = MAKE_MENUOPTIONSET( MEOSN_NetEpisodes, MEOSV_NetEpisodes, 0x0 );
static int32_t NetEpisode;
static MenuOption_t MEO_NETOPTIONS_EPISODE = MAKE_MENUOPTION( &MF_Bluefont, &MEOS_NETOPTIONS_EPISODE, &NetEpisode );
static MenuEntry_t ME_NETOPTIONS_EPISODE = MAKE_MENUENTRY( "Episode", &MF_Redfont, &MEF_NetSetup, &MEO_NETOPTIONS_EPISODE, Option );
static MenuOptionSet_t MEOS_NETOPTIONS_LEVEL_TEMPLATE = MAKE_MENUOPTIONSETNULL;
static MenuOptionSet_t MEOS_NETOPTIONS_LEVEL[MAXVOLUMES];
static MenuOption_t MEO_NETOPTIONS_LEVEL = MAKE_MENUOPTION( &MF_Bluefont, NULL, &ud.m_level_number );
static MenuEntry_t ME_NETOPTIONS_LEVEL = MAKE_MENUENTRY( "Level", &MF_Redfont, &MEF_NetSetup, &MEO_NETOPTIONS_LEVEL, Option );
static MenuLink_t MEO_NETOPTIONS_USERMAP = { MENU_NETUSERMAP, MA_Advance, };
static MenuEntry_t ME_NETOPTIONS_USERMAP = MAKE_MENUENTRY( "User Map", &MF_Redfont, &MEF_NetSetup, &MEO_NETOPTIONS_USERMAP, Link );
static MenuOptionSet_t MEOS_NETOPTIONS_MONSTERS = MAKE_MENUOPTIONSET( MEOSN_NetSkills, NULL, 0x0 );
static MenuOption_t MEO_NETOPTIONS_MONSTERS = MAKE_MENUOPTION( &MF_Bluefont, &MEOS_NETOPTIONS_MONSTERS, NULL );
static MenuEntry_t ME_NETOPTIONS_MONSTERS = MAKE_MENUENTRY( "Monsters", &MF_Redfont, &MEF_NetSetup, &MEO_NETOPTIONS_MONSTERS, Option );
static MenuOption_t MEO_NETOPTIONS_MARKERS = MAKE_MENUOPTION( &MF_Bluefont, &MEOS_OffOn, &ud.m_marker );
static MenuEntry_t ME_NETOPTIONS_MARKERS = MAKE_MENUENTRY( "Markers", &MF_Redfont, &MEF_NetSetup, &MEO_NETOPTIONS_MARKERS, Option );
static MenuOption_t MEO_NETOPTIONS_MAPEXITS = MAKE_MENUOPTION( &MF_Bluefont, &MEOS_OnOff, &ud.m_noexits );
static MenuEntry_t ME_NETOPTIONS_MAPEXITS = MAKE_MENUENTRY( "Map Exits", &MF_Redfont, &MEF_NetSetup, &MEO_NETOPTIONS_MAPEXITS, Option );
static MenuOption_t MEO_NETOPTIONS_FRFIRE = MAKE_MENUOPTION( &MF_Bluefont, &MEOS_OffOn, &ud.m_ffire );
static MenuEntry_t ME_NETOPTIONS_FRFIRE = MAKE_MENUENTRY( "Fr. Fire", &MF_Redfont, &MEF_NetSetup, &MEO_NETOPTIONS_FRFIRE, Option );
static MenuEntry_t ME_NETOPTIONS_ACCEPT = MAKE_MENUENTRY( "Accept", &MF_Redfont, &MEF_NetSetup_Confirm, &MEO_NETWORK_HOSTGAME, Link );

static MenuEntry_t *MEL_NETOPTIONS[] = {
    &ME_NETOPTIONS_GAMETYPE,
    &ME_NETOPTIONS_EPISODE,
    &ME_NETOPTIONS_LEVEL,
    &ME_NETOPTIONS_MONSTERS,
    &ME_NETOPTIONS_MARKERS,
    &ME_NETOPTIONS_MAPEXITS,
    &ME_NETOPTIONS_ACCEPT,
};

static char MenuServer[BMAX_PATH] = "localhost";
static MenuString_t MEO_NETJOIN_SERVER = MAKE_MENUSTRING( MenuServer, &MF_Bluefont, BMAX_PATH, 0 );
static MenuEntry_t ME_NETJOIN_SERVER = MAKE_MENUENTRY( "Server", &MF_Redfont, &MEF_VideoSetup, &MEO_NETJOIN_SERVER, String );
#define MAXPORTSTRINGLENGTH 6 // unsigned 16-bit integer
static char MenuPort[MAXPORTSTRINGLENGTH] = "19014";
static MenuString_t MEO_NETJOIN_PORT = MAKE_MENUSTRING( MenuPort, &MF_Bluefont, MAXPORTSTRINGLENGTH, INPUT_NUMERIC );
static MenuEntry_t ME_NETJOIN_PORT = MAKE_MENUENTRY( "Port", &MF_Redfont, &MEF_VideoSetup, &MEO_NETJOIN_PORT, String );
static MenuEntry_t ME_NETJOIN_CONNECT = MAKE_MENUENTRY( "Connect", &MF_Redfont, &MEF_VideoSetup_Apply, &MEO_NULL, Link );

static MenuEntry_t *MEL_NETJOIN[] = {
    &ME_NETJOIN_SERVER,
    &ME_NETJOIN_PORT,
    &ME_NETJOIN_CONNECT,
};

// Setup screens: a mode's options on one page, with the map's picture beside them. A row shows its value only.
static MenuFont_t MF_LevelSetupMap, MF_LevelSetupRow; // set in Menu_Init()

// Menu_PlaceLevelSetupRows() fills these in.
static MenuMenuFormat_t MMF_LevelSetup =         { {  MENU_MARGIN_CENTER<<16, 40<<16, }, 200<<16 };
static MenuEntryFormat_t MEF_LevelSetupMap =     {     0,      0,          0 };
static MenuEntryFormat_t MEF_LevelSetupRow =     {     0,      0,     30<<16 };
static MenuEntryFormat_t MEF_LevelSetupLastRow = {     0,      0,     30<<16 };

#define MAKE_LEVELSETUP_ROW( EntryName, Names, Values, Variable ) \
static MenuOptionSet_t MEOS_ ## EntryName = MAKE_MENUOPTIONSET( Names, Values, 0x2 );\
static MenuOption_t MEO_ ## EntryName = MAKE_MENUOPTION( &MF_LevelSetupRow, &MEOS_ ## EntryName, &Variable );\
static MenuEntry_t ME_ ## EntryName = MAKE_MENUENTRY( "", &MF_LevelSetupRow, &MEF_LevelSetupRow, &MEO_ ## EntryName, Option )

static char const *MEOSN_LEVELSETUP_PLAYERS[] = { "1 Player", "2 Players", "3 Players", "4 Players" };
static int32_t MEOSV_LEVELSETUP_PLAYERS[] = { 1, 2, 3, 4 };
static char const *MEOSN_LEVELSETUP_SKILL[] = { "Piece Of Cake", "Let's Rock", "Come Get Some", "Damn I'm Good" };
static char const *MEOSN_DUKEMATCHSETUP_BOTS[] = {
    "No Duke Bots", "1 Duke Bot", "2 Duke Bots", "3 Duke Bots", "4 Duke Bots", "5 Duke Bots",
    "6 Duke Bots", "7 Duke Bots", "8 Duke Bots", "9 Duke Bots", "10 Duke Bots",
};
static char const *MEOSN_DUKEMATCHSETUP_TYPE[] = { "Normal", "Time Limit", "Kill Count", "Survivor" };  // DM_TYPE_*
static char const *MEOSN_DUKEMATCHSETUP_TIME[] = { "5 Minutes", "10 Minutes", "15 Minutes", "20 Minutes", "30 Minutes" };
static int32_t MEOSV_DUKEMATCHSETUP_TIME[] = { 5, 10, 15, 20, 30 };
static char const *MEOSN_DUKEMATCHSETUP_FRAGS[] = { "10 Frags", "20 Frags", "30 Frags", "50 Frags", "100 Frags" };
static int32_t MEOSV_DUKEMATCHSETUP_FRAGS[] = { 10, 20, 30, 50, 100 };
static char const *MEOSN_DUKEMATCHSETUP_LIVES[] = { "1 Life", "3 Lives", "5 Lives", "10 Lives" };
static int32_t MEOSV_DUKEMATCHSETUP_LIVES[] = { 1, 3, 5, 10 };
static char const *MEOSN_SURVIVALSETUP_FFIRE[] = { "Friendly Fire Off", "Friendly Fire On" };

static char const *MEOSN_DUKEMATCHSETUP_MAP[MAXVOLUMES * MAXLEVELS];
static int32_t MEOSV_DUKEMATCHSETUP_MAP[MAXVOLUMES * MAXLEVELS];
static char const *MEOSN_SURVIVALSETUP_MAP[8];
static int32_t MEOSV_SURVIVALSETUP_MAP[8];

static int32_t g_simplePendingLocalPlayerCount = 2;

static MenuOptionSet_t MEOS_DUKEMATCHSETUP_MAP = MAKE_MENUOPTIONSETDYN( MEOSN_DUKEMATCHSETUP_MAP, MEOSV_DUKEMATCHSETUP_MAP, 0, 0x2|0x4 );
static MenuOption_t MEO_DUKEMATCHSETUP_MAP = MAKE_MENUOPTION( &MF_LevelSetupMap, &MEOS_DUKEMATCHSETUP_MAP, &ud.config.DukeMatchMap );
static MenuEntry_t ME_DUKEMATCHSETUP_MAP = MAKE_MENUENTRY( "", &MF_LevelSetupMap, &MEF_LevelSetupMap, &MEO_DUKEMATCHSETUP_MAP, Option );
MAKE_LEVELSETUP_ROW( DUKEMATCHSETUP_PLAYERS, MEOSN_LEVELSETUP_PLAYERS, MEOSV_LEVELSETUP_PLAYERS, ud.config.DukeMatchPlayers );
MAKE_LEVELSETUP_ROW( DUKEMATCHSETUP_BOTS, MEOSN_DUKEMATCHSETUP_BOTS, NULL, ud.config.DukeMatchBots );
MAKE_LEVELSETUP_ROW( DUKEMATCHSETUP_SKILL, MEOSN_LEVELSETUP_SKILL, NULL, ud.config.DukeMatchBotSkill );
MAKE_LEVELSETUP_ROW( DUKEMATCHSETUP_TYPE, MEOSN_DUKEMATCHSETUP_TYPE, NULL, ud.config.DukeMatchType );
MAKE_LEVELSETUP_ROW( DUKEMATCHSETUP_TIME, MEOSN_DUKEMATCHSETUP_TIME, MEOSV_DUKEMATCHSETUP_TIME, ud.config.DukeMatchTimeLimit );
MAKE_LEVELSETUP_ROW( DUKEMATCHSETUP_FRAGS, MEOSN_DUKEMATCHSETUP_FRAGS, MEOSV_DUKEMATCHSETUP_FRAGS, ud.config.DukeMatchFragLimit );
MAKE_LEVELSETUP_ROW( DUKEMATCHSETUP_LIVES, MEOSN_DUKEMATCHSETUP_LIVES, MEOSV_DUKEMATCHSETUP_LIVES, ud.config.DukeMatchLives );
static MenuEntry_t ME_DUKEMATCHSETUP_START = MAKE_MENUENTRY( "Start Match", &MF_Redfont, &MEF_CenterMenu, &MEO_NULL, Link );

static MenuEntry_t *MEL_DUKEMATCHSETUP[] = {
    &ME_DUKEMATCHSETUP_MAP,
    &ME_DUKEMATCHSETUP_PLAYERS,
    &ME_DUKEMATCHSETUP_BOTS,
    &ME_DUKEMATCHSETUP_SKILL,
    &ME_DUKEMATCHSETUP_TYPE,
    &ME_DUKEMATCHSETUP_TIME,
    &ME_DUKEMATCHSETUP_FRAGS,
    &ME_DUKEMATCHSETUP_LIVES,
    &ME_DUKEMATCHSETUP_START,
};

static MenuOptionSet_t MEOS_SURVIVALSETUP_MAP = MAKE_MENUOPTIONSETDYN( MEOSN_SURVIVALSETUP_MAP, MEOSV_SURVIVALSETUP_MAP, 0, 0x2|0x4 );
static MenuOption_t MEO_SURVIVALSETUP_MAP = MAKE_MENUOPTION( &MF_LevelSetupMap, &MEOS_SURVIVALSETUP_MAP, &ud.config.SurvivalMap );
static MenuEntry_t ME_SURVIVALSETUP_MAP = MAKE_MENUENTRY( "", &MF_LevelSetupMap, &MEF_LevelSetupMap, &MEO_SURVIVALSETUP_MAP, Option );
MAKE_LEVELSETUP_ROW( SURVIVALSETUP_PLAYERS, MEOSN_LEVELSETUP_PLAYERS, MEOSV_LEVELSETUP_PLAYERS, ud.config.SurvivalPlayers );
MAKE_LEVELSETUP_ROW( SURVIVALSETUP_SKILL, MEOSN_LEVELSETUP_SKILL, NULL, ud.config.SurvivalDifficulty );
MAKE_LEVELSETUP_ROW( SURVIVALSETUP_FFIRE, MEOSN_SURVIVALSETUP_FFIRE, NULL, ud.config.SurvivalFriendlyFire );
static MenuEntry_t ME_SURVIVALSETUP_START = MAKE_MENUENTRY( "Start Survival", &MF_Redfont, &MEF_CenterMenu, &MEO_NULL, Link );

static MenuEntry_t *MEL_SURVIVALSETUP[] = {
    &ME_SURVIVALSETUP_MAP,
    &ME_SURVIVALSETUP_PLAYERS,
    &ME_SURVIVALSETUP_SKILL,
    &ME_SURVIVALSETUP_FFIRE,
    &ME_SURVIVALSETUP_START,
};


#define NoTitle NULL

#define MAKE_MENUMENU(Title, Format, Entries) { Title, Format, Entries, ARRAY_SIZE(Entries), 0, 0, 0 }
#define MAKE_MENUMENU_CUSTOMSIZE(Title, Format, Entries) { Title, Format, Entries, 0, 0, 0, 0 }

static MenuMenu_t M_MAIN = MAKE_MENUMENU( NoTitle, &MMF_Top_Main, MEL_MAIN );
static MenuMenu_t M_MAIN_INGAME = MAKE_MENUMENU( NoTitle, &MMF_Top_MainInGame, MEL_MAIN_INGAME );
static MenuMenu_t M_EPISODE = MAKE_MENUMENU( "Select An Episode", &MMF_Top_Episode, MEL_EPISODE );
static MenuMenu_t M_EXTRACONTENT = MAKE_MENUMENU( "Extra Content", &MMF_Top_ExtraContent, MEL_EXTRACONTENT );
static MenuMenu_t M_GAMEMODE = MAKE_MENUMENU( "Select Game Type", &MMF_Top_GameModeCentered, MEL_GAMEMODE );
static MenuMenu_t M_LEVELSELECT = MAKE_MENUMENU( "Select A Level", &MMF_Top_LevelSelect, MEL_LEVEL );
static MenuMenu_t M_LEVELREPLAY = MAKE_MENUMENU( "Levels", &MMF_Top_LevelReplay, MEL_REPLAY_LEVEL );
static MenuMenu_t M_PLAYERCOUNT = MAKE_MENUMENU( "Select Players", &MMF_Top_GameModeCentered, MEL_PLAYERCOUNT );
static MenuMenu_t M_DUKEMATCHSETUP = MAKE_MENUMENU( "Duke Match Options", &MMF_LevelSetup, MEL_DUKEMATCHSETUP );
static MenuMenu_t M_SURVIVALSETUP = MAKE_MENUMENU( "Survival Options", &MMF_LevelSetup, MEL_SURVIVALSETUP );
static MenuMenu_t M_SKILL = MAKE_MENUMENU( "Select Difficulty", &MMF_Top_Skill, MEL_SKILL );
static MenuMenu_t M_NEWGAMECUSTOM = MAKE_MENUMENU( s_NewGame, &MMF_Top_NewGameCustom, MEL_NEWGAMECUSTOM );
static MenuMenu_t M_NEWGAMECUSTOMSUB = MAKE_MENUMENU( s_NewGame, &MMF_Top_NewGameCustomSub, MEL_NEWGAMECUSTOMSUB );
static MenuMenu_t M_NEWGAMECUSTOML3 = MAKE_MENUMENU( s_NewGame, &MMF_Top_NewGameCustomL3, MEL_NEWGAMECUSTOML3 );
#ifndef EDUKE32_RETAIL_MENU
static MenuMenu_t M_GAMESETUP = MAKE_MENUMENU( "Game Setup", &MMF_BigOptions, MEL_GAMESETUP );
#endif
static MenuMenu_t M_OPTIONS = MAKE_MENUMENU( s_Options, &MMF_Top_OptionsCentered, MEL_OPTIONS );
static MenuMenu_t M_VIDEOSETUP = MAKE_MENUMENU( "Video Mode", &MMF_BigOptions, MEL_VIDEOSETUP );
static MenuMenu_t M_KEYBOARDSETUP = MAKE_MENUMENU( "Keyboard Setup", &MMF_Top_Options, MEL_KEYBOARDSETUP );
static MenuMenu_t M_CONTROLS = MAKE_MENUMENU( "Control Setup", &MMF_BigOptions, MEL_CONTROLS );
static MenuMenu_t M_ASSIGNINPUT = MAKE_MENUMENU( "Player Input", &MMF_BigOptions, MEL_ASSIGNINPUT );
static MenuMenu_t M_CHEATS = MAKE_MENUMENU( "Cheats", &MMF_SmallOptions, MEL_CHEATS );
static MenuMenu_t M_MOUSESETUP = MAKE_MENUMENU( "Mouse Setup", &MMF_BigOptions, MEL_MOUSESETUP );
#ifdef EDUKE32_ANDROID_MENU
static MenuMenu_t M_TOUCHSETUP = MAKE_MENUMENU( "Touch Setup", &MMF_Top_Options, MEL_TOUCHSETUP );
static MenuMenu_t M_TOUCHSENS = MAKE_MENUMENU( "Sensitivity", &MMF_BigOptions, MEL_TOUCHSENS);
static MenuPanel_t M_TOUCHBUTTONS = { "Button Setup", MENU_TOUCHSETUP, MA_Return, MENU_TOUCHSETUP, MA_Advance, };
#endif
static MenuMenu_t M_JOYSTICKSETUP = MAKE_MENUMENU( "Controller Setup", &MMF_BigOptions, MEL_JOYSTICKSETUP );
static MenuMenu_t M_JOYSTICKADV  = MAKE_MENUMENU( "Controller Setup", &MMF_BigOptions, MEL_JOYSTICKADV );
static MenuMenu_t M_JOYSTICKBTNS = MAKE_MENUMENU( "Controller Buttons", &MMF_MouseJoySetupBtns, MEL_JOYSTICKBTNS );
static MenuMenu_t M_JOYSTICKAXES = MAKE_MENUMENU( "Analog Inputs", &MMF_BigSliders, MEL_JOYSTICKAXES );
static MenuMenu_t M_KEYBOARDKEYS = MAKE_MENUMENU( "Key Configuration", &MMF_KeyboardSetupFuncs, MEL_KEYBOARDSETUPFUNCS );
static MenuMenu_t M_MOUSEBTNS = MAKE_MENUMENU( "Mouse Buttons", &MMF_MouseJoySetupBtns, MEL_MOUSESETUPBTNS );
static MenuMenu_t M_JOYSTICKAXIS = MAKE_MENUMENU( NULL, &MMF_BigSliders, MEL_JOYSTICKAXIS );
#ifdef USE_OPENGL
static MenuMenu_t M_RENDERERSETUP = MAKE_MENUMENU( "Renderer Setup", &MMF_BigOptionsScrolling, MEL_RENDERERSETUP );
#ifdef POLYMER
static MenuMenu_t M_POLYMER = MAKE_MENUMENU( "Polymer Setup", &MMF_BigOptionsScrolling, MEL_RENDERERSETUP_POLYMER);
#endif
#endif
static MenuMenu_t M_COLCORR = MAKE_MENUMENU( "Color Correction", &MMF_ColorCorrect, MEL_COLCORR );
static MenuMenu_t M_SCREENSETUP = MAKE_MENUMENU( "HUD Setup", &MMF_BigOptions, MEL_SCREENSETUP );
static MenuMenu_t M_DISPLAYSETUP = MAKE_MENUMENU( "Display Setup", &MMF_BigOptions, MEL_DISPLAYSETUP );
static MenuMenu_t M_LOAD = MAKE_MENUMENU_CUSTOMSIZE( s_LoadGame, &MMF_LoadSave, MEL_LOAD );
static MenuMenu_t M_SAVE = MAKE_MENUMENU_CUSTOMSIZE( s_SaveGame, &MMF_LoadSave, MEL_SAVE );
static MenuMenu_t M_SOUND = MAKE_MENUMENU( "Sound Setup", &MMF_BigOptions, MEL_SOUND );
static MenuMenu_t M_SOUND_DEVSETUP = MAKE_MENUMENU( "Device Configuration", &MMF_BigOptions, MEL_SOUND_DEVSETUP );
static MenuMenu_t M_SAVESETUP = MAKE_MENUMENU( "Save Setup", &MMF_BigOptions, MEL_SAVESETUP );
static MenuMenu_t M_NETWORK = MAKE_MENUMENU( "Network Game", &MMF_Top_Joystick_Network, MEL_NETWORK );
static MenuMenu_t M_PLAYER = MAKE_MENUMENU( "Player Setup", &MMF_SmallOptions, MEL_PLAYER );
static MenuMenu_t M_MACROS = MAKE_MENUMENU( "Multiplayer Macros", &MMF_Macros, MEL_MACROS );
static MenuMenu_t M_NETHOST = MAKE_MENUMENU( "Host Network Game", &MMF_SmallOptionsNarrow, MEL_NETHOST );
static MenuMenu_t M_NETOPTIONS = MAKE_MENUMENU( "Net Game Options", &MMF_NetSetup, MEL_NETOPTIONS );
static MenuMenu_t M_NETJOIN = MAKE_MENUMENU( "Join Network Game", &MMF_SmallOptionsNarrow, MEL_NETJOIN );

#ifdef EDUKE32_RETAIL_MENU
static MenuPanel_t M_STORY = { NoTitle, MENU_STORY, MA_Return, MENU_STORY, MA_Advance, };
#else
static MenuPanel_t M_STORY = { NoTitle, MENU_F1HELP, MA_Return, MENU_F1HELP, MA_Advance, };
#endif

static MenuPanel_t M_F1HELP = { NoTitle, MENU_STORY, MA_Return, MENU_STORY, MA_Advance, };
static MenuPanel_t M_CREDITS = { NoTitle, MENU_CREDITS5, MA_Return, MENU_CREDITS2, MA_Advance, };
static MenuPanel_t M_CREDITS2 = { NoTitle, MENU_CREDITS, MA_Return, MENU_CREDITS3, MA_Advance, };
static MenuPanel_t M_CREDITS3 = { NoTitle, MENU_CREDITS2, MA_Return, MENU_CREDITS4, MA_Advance, };
static MenuPanel_t M_CREDITS4 = { "About " APPNAME, MENU_CREDITS3, MA_Return, MENU_CREDITS5, MA_Advance, };
static MenuPanel_t M_CREDITS5 = { "About " APPNAME, MENU_CREDITS4, MA_Return, MENU_CREDITS, MA_Advance, };

#define CURSOR_CENTER_2LINE { MENU_MARGIN_CENTER<<16, 120<<16, }
#define CURSOR_CENTER_3LINE { MENU_MARGIN_CENTER<<16, 129<<16, }
#define CURSOR_BOTTOMRIGHT { 304<<16, 186<<16, }

static MenuVerify_t M_SAVECLEANVERIFY = { CURSOR_CENTER_3LINE, MENU_SAVESETUP, MA_None, };
static MenuVerify_t M_RESETSTATSVERIFY = { CURSOR_CENTER_3LINE, MENU_SAVESETUP, MA_None, };
static MenuVerify_t M_QUIT = { CURSOR_CENTER_2LINE, MENU_CLOSE, MA_None, };
static MenuVerify_t M_QUITTOTITLE = { CURSOR_CENTER_2LINE, MENU_CLOSE, MA_None, };
static MenuVerify_t M_LOADVERIFY = { CURSOR_CENTER_3LINE, MENU_CLOSE, MA_None, };
static MenuVerify_t M_LOADDELVERIFY = { CURSOR_CENTER_3LINE, MENU_LOAD, MA_None, };
static MenuVerify_t M_NEWVERIFY = { CURSOR_CENTER_2LINE, MENU_GAMEMODE, MA_Advance, };
static MenuVerify_t M_SAVEVERIFY = { CURSOR_CENTER_2LINE, MENU_SAVE, MA_None, };
static MenuVerify_t M_SAVEDELVERIFY = { CURSOR_CENTER_3LINE, MENU_SAVE, MA_None, };
static MenuVerify_t M_LEVELREPLAYVERIFY = { CURSOR_CENTER_3LINE, MENU_CLOSE, MA_None, };
static MenuVerify_t M_RESETPLAYER = { CURSOR_CENTER_3LINE, MENU_CLOSE, MA_None, };

static MenuVerify_t M_COLCORRRESETVERIFY = { CURSOR_CENTER_2LINE, MENU_COLCORR, MA_None, };
static MenuVerify_t M_KEYSRESETVERIFY = { CURSOR_CENTER_2LINE, MENU_KEYBOARDSETUP, MA_None, };
static MenuVerify_t M_KEYSCLASSICVERIFY = { CURSOR_CENTER_2LINE, MENU_KEYBOARDSETUP, MA_None, };
static MenuVerify_t M_JOYSTANDARDVERIFY = { CURSOR_CENTER_2LINE, MENU_JOYSTICKSETUP, MA_None, };
static MenuVerify_t M_KEYOVERRIDEVERIFY = { CURSOR_BOTTOMRIGHT, MENU_KEYBOARDKEYS, MA_None, };

static MenuMessage_t M_NETWAITMASTER = { CURSOR_BOTTOMRIGHT, MENU_NULL, MA_None, };
static MenuMessage_t M_NETWAITVOTES = { CURSOR_BOTTOMRIGHT, MENU_NULL, MA_None, };
static MenuMessage_t M_BUYDUKE = { CURSOR_BOTTOMRIGHT, MENU_EPISODE, MA_Return, };
static MenuMessage_t M_ADDONMESSAGE = { CURSOR_BOTTOMRIGHT, MENU_EPISODE, MA_Return, };

static MenuTextForm_t M_ADULTPASSWORD = { NULL, "Enter Password:", MAXPWLOCKOUT, MTF_Password };
static MenuTextForm_t M_CHEATENTRY = { NULL, "Enter Cheat Code:", MAXCHEATLEN, 0 };
static MenuTextForm_t M_CHEAT_WARP = { NULL, "Enter Warp #:", 4, 0 };
static MenuTextForm_t M_CHEAT_SKILL = { NULL, "Enter Skill #:", 2, 0 };

#define MAKE_MENUFILESELECT(a, dir, b, c, d) { a, { &MMF_FileSelectLeft, &MMF_FileSelectRight }, { &MF_Minifont, &MF_Minifont }, dir, b, c, d, { NULL, NULL }, { 0, 0 }, { 3<<16, 3<<16 }, FNLIST_INITIALIZER, 0 }

static char lastuserdir[BMAX_PATH];
static MenuFileSelect_t M_USERMAP = MAKE_MENUFILESELECT( "Select A User Map", "/usermaps/", "*.map", boardfilename, lastuserdir);

#ifndef EDUKE32_RETAIL_MENU
static char lastsfdir[BMAX_PATH];
static MenuFileSelect_t M_SOUND_SF2 = MAKE_MENUFILESELECT( "Select Sound Bank", "/", "*.sf2", sf2bankfile, lastsfdir);
#endif

// MUST be in ascending order of MenuID enum values due to binary search
static Menu_t Menus[] = {
    { &M_MAIN, MENU_MAIN, MENU_CLOSE, MA_None, Menu },
    { &M_MAIN_INGAME, MENU_MAIN_INGAME, MENU_CLOSE, MA_None, Menu },
    { &M_EPISODE, MENU_EPISODE, MENU_MAIN, MA_Return, Menu },
    { &M_USERMAP, MENU_USERMAP, MENU_EPISODE, MA_Return, FileSelect },
    { &M_NEWGAMECUSTOM, MENU_NEWGAMECUSTOM, MENU_MAIN, MA_Return, Menu },
    { &M_NEWGAMECUSTOMSUB, MENU_NEWGAMECUSTOMSUB, MENU_NEWGAMECUSTOM, MA_Return, Menu },
    { &M_NEWGAMECUSTOML3, MENU_NEWGAMECUSTOML3, MENU_NEWGAMECUSTOMSUB, MA_Return, Menu },
    { &M_GAMEMODE, MENU_GAMEMODE, MENU_MAIN, MA_Return, Menu },
    { &M_LEVELSELECT, MENU_LEVELSELECT, MENU_EPISODE, MA_Return, Menu },
    { &M_PLAYERCOUNT, MENU_PLAYERCOUNT, MENU_GAMEMODE, MA_Return, Menu },
    { &M_ADDONMESSAGE, MENU_ADDONMESSAGE, MENU_EPISODE, MA_Return, Message },
    { &M_EXTRACONTENT, MENU_EXTRACONTENT, MENU_EPISODE, MA_Return, Menu },
    { &M_SKILL, MENU_SKILL, MENU_PREVIOUS, MA_Return, Menu },
    { &M_LEVELREPLAY, MENU_LEVELREPLAY, MENU_MAIN_INGAME, MA_Return, Menu },
    { &M_LEVELREPLAYVERIFY, MENU_LEVELREPLAYVERIFY, MENU_LEVELREPLAY, MA_Return, Verify },
    { &M_DUKEMATCHSETUP, MENU_DUKEMATCHSETUP, MENU_GAMEMODE, MA_Return, Menu },
    { &M_SURVIVALSETUP, MENU_SURVIVALSETUP, MENU_GAMEMODE, MA_Return, Menu },
#ifndef EDUKE32_RETAIL_MENU
    { &M_GAMESETUP, MENU_GAMESETUP, MENU_OPTIONS, MA_Return, Menu },
#endif
    { &M_OPTIONS, MENU_OPTIONS, MENU_MAIN, MA_Return, Menu },
    { &M_VIDEOSETUP, MENU_VIDEOSETUP, MENU_DISPLAYSETUP, MA_Return, Menu },
    { &M_KEYBOARDSETUP, MENU_KEYBOARDSETUP, MENU_CONTROLS, MA_Return, Menu },
    { &M_MOUSESETUP, MENU_MOUSESETUP, MENU_CONTROLS, MA_Return, Menu },
    { &M_JOYSTICKSETUP, MENU_JOYSTICKSETUP, MENU_CONTROLS, MA_Return, Menu },
    { &M_JOYSTICKBTNS, MENU_JOYSTICKBTNS, MENU_JOYSTICKADV, MA_Return, Menu },
    { &M_JOYSTICKAXES, MENU_JOYSTICKAXES, MENU_JOYSTICKADV, MA_Return, Menu },
    { &M_KEYBOARDKEYS, MENU_KEYBOARDKEYS, MENU_KEYBOARDSETUP, MA_Return, Menu },
    { &M_MOUSEBTNS, MENU_MOUSEBTNS, MENU_MOUSESETUP, MA_Return, Menu },
    { &M_JOYSTICKADV, MENU_JOYSTICKADV, MENU_JOYSTICKSETUP, MA_Return, Menu },
    { &M_JOYSTICKAXIS, MENU_JOYSTICKAXIS, MENU_JOYSTICKAXES, MA_Return, Menu },
#ifdef EDUKE32_ANDROID_MENU
    { &M_TOUCHSETUP, MENU_TOUCHSETUP, MENU_OPTIONS, MA_Return, Menu },
    { &M_TOUCHSENS, MENU_TOUCHSENS, MENU_TOUCHSETUP, MA_Return, Menu },
    { &M_TOUCHBUTTONS, MENU_TOUCHBUTTONS, MENU_TOUCHSETUP, MA_Return, Panel },
#endif
    { &M_CONTROLS, MENU_CONTROLS, MENU_OPTIONS, MA_Return, Menu },
    { &M_ASSIGNINPUT, MENU_ASSIGNINPUT, MENU_CONTROLS, MA_Return, Menu },
#ifdef USE_OPENGL
    { &M_RENDERERSETUP, MENU_RENDERER, MENU_DISPLAYSETUP, MA_Return, Menu },
#endif
    { &M_COLCORR, MENU_COLCORR, MENU_DISPLAYSETUP, MA_Return, Menu },
    { &M_COLCORR, MENU_COLCORR_INGAME, MENU_CLOSE, MA_Return, Menu },
    { &M_SCREENSETUP, MENU_SCREENSETUP, MENU_DISPLAYSETUP, MA_Return, Menu },
    { &M_DISPLAYSETUP, MENU_DISPLAYSETUP, MENU_OPTIONS, MA_Return, Menu },
#if defined POLYMER
    { &M_POLYMER, MENU_POLYMER, MENU_RENDERER, MA_Return, Menu },
#endif
    { &M_LOAD, MENU_LOAD, MENU_MAIN, MA_Return, List },
    { &M_SAVE, MENU_SAVE, MENU_MAIN, MA_Return, List },
    { &M_STORY, MENU_STORY, MENU_MAIN, MA_Return, Panel },
    { &M_F1HELP, MENU_F1HELP, MENU_MAIN, MA_Return, Panel },
    { &M_QUIT, MENU_QUIT, MENU_PREVIOUS, MA_Return, Verify },
    { &M_QUITTOTITLE, MENU_QUITTOTITLE, MENU_PREVIOUS, MA_Return, Verify },
    { &M_QUIT, MENU_QUIT_INGAME, MENU_CLOSE, MA_None, Verify },
    { &M_NETHOST, MENU_NETSETUP, MENU_MAIN, MA_Return, Menu },
    { &M_NETWAITMASTER, MENU_NETWAITMASTER, MENU_MAIN, MA_Return, Message },
    { &M_NETWAITVOTES, MENU_NETWAITVOTES, MENU_MAIN, MA_Return, Message },
    { &M_SOUND, MENU_SOUND, MENU_OPTIONS, MA_Return, Menu },
    { &M_SOUND, MENU_SOUND_INGAME, MENU_CLOSE, MA_Return, Menu },
    { &M_SOUND_DEVSETUP, MENU_SOUND_DEVSETUP, MENU_SOUND, MA_Return, Menu },
#ifndef EDUKE32_RETAIL_MENU
    { &M_SOUND_SF2, MENU_SOUND_SF2, MENU_SOUND_DEVSETUP, MA_Return, FileSelect },
#endif
    { &M_SAVESETUP, MENU_SAVESETUP, MENU_OPTIONS, MA_Return, Menu },
    { &M_SAVECLEANVERIFY, MENU_SAVECLEANVERIFY, MENU_SAVESETUP, MA_None, Verify },
    { &M_RESETSTATSVERIFY, MENU_RESETSTATSVERIFY, MENU_SAVESETUP, MA_None, Verify },
#ifdef EDUKE32_RETAIL_MENU
    { &M_CHEATS, MENU_CHEATS, MENU_OPTIONS, MA_Return, Menu },
#else
    { &M_CHEATS, MENU_CHEATS, MENU_GAMESETUP, MA_Return, Menu },
#endif
    { &M_CHEATENTRY, MENU_CHEATENTRY, MENU_CHEATS, MA_None, TextForm },
    { &M_CHEAT_WARP, MENU_CHEAT_WARP, MENU_CHEATS, MA_None, TextForm },
    { &M_CHEAT_SKILL, MENU_CHEAT_SKILL, MENU_CHEATS, MA_None, TextForm },
    { &M_CREDITS, MENU_CREDITS, MENU_MAIN, MA_Return, Panel },
    { &M_CREDITS2, MENU_CREDITS2, MENU_MAIN, MA_Return, Panel },
    { &M_CREDITS3, MENU_CREDITS3, MENU_MAIN, MA_Return, Panel },
    { &M_CREDITS4, MENU_CREDITS4, MENU_MAIN, MA_Return, Panel },
    { &M_CREDITS5, MENU_CREDITS5, MENU_MAIN, MA_Return, Panel },
    { &M_LOADVERIFY, MENU_LOADVERIFY, MENU_LOAD, MA_None, Verify },
    { &M_LOADDELVERIFY, MENU_LOADDELVERIFY, MENU_LOAD, MA_None, Verify },
    { &M_NEWVERIFY, MENU_NEWVERIFY, MENU_PREVIOUS, MA_Return, Verify },
    { &M_SAVEVERIFY, MENU_SAVEVERIFY, MENU_SAVE, MA_None, Verify },
    { &M_SAVEDELVERIFY, MENU_SAVEDELVERIFY, MENU_SAVE, MA_None, Verify },
    { &M_COLCORRRESETVERIFY, MENU_COLCORRRESETVERIFY, MENU_COLCORR, MA_None, Verify },
    { &M_KEYSRESETVERIFY, MENU_KEYSRESETVERIFY, MENU_KEYBOARDSETUP, MA_None, Verify },
    { &M_KEYSCLASSICVERIFY, MENU_KEYSCLASSICVERIFY, MENU_KEYBOARDSETUP, MA_None, Verify },
    { &M_JOYSTANDARDVERIFY, MENU_JOYDEFAULTVERIFY, MENU_JOYSTICKSETUP, MA_None, Verify },
    { &M_KEYOVERRIDEVERIFY, MENU_KEYOVERRIDEVERIFY, MENU_KEYBOARDKEYS, MA_None, Verify },
    { &M_ADULTPASSWORD, MENU_ADULTPASSWORD, MENU_GAMESETUP, MA_None, TextForm },
    { &M_RESETPLAYER, MENU_RESETPLAYER, MENU_CLOSE, MA_None, Verify },
    { &M_BUYDUKE, MENU_BUYDUKE, MENU_EPISODE, MA_Return, Message },
    { &M_NETWORK, MENU_NETWORK, MENU_MAIN, MA_Return, Menu },
    { &M_PLAYER, MENU_PLAYER, MENU_OPTIONS, MA_Return, Menu },
    { &M_MACROS, MENU_MACROS, MENU_PLAYER, MA_Return, Menu },
    { &M_NETHOST, MENU_NETHOST, MENU_NETWORK, MA_Return, Menu },
    { &M_NETOPTIONS, MENU_NETOPTIONS, MENU_NETWORK, MA_Return, Menu },
    { &M_USERMAP, MENU_NETUSERMAP, MENU_NETOPTIONS, MA_Return, FileSelect },
    { &M_NETJOIN, MENU_NETJOIN, MENU_NETWORK, MA_Return, Menu },
};

static CONSTEXPR const uint16_t numMenus = ARRAY_SIZE(Menus);

Menu_t *m_currentMenu = &Menus[0];
static Menu_t *m_previousMenu = &Menus[0];
static Menu_t * m_parentMenu;

MenuID_t g_currentMenu;
static MenuID_t g_previousMenu;

#define MenuMenu_ChangeEntryList(m, el)\
    do {\
        m.entrylist = el;\
        m.numEntries = ARRAY_SIZE(el);\
    } while (0)

static void MenuEntry_DisableOnCondition(MenuEntry_t * const entry, const int32_t condition)
{
    if (condition)
        entry->flags |= MEF_Disabled;
    else
        entry->flags &= ~MEF_Disabled;
}
static void MenuEntry_LookDisabledOnCondition(MenuEntry_t * const entry, const int32_t condition)
{
    if (condition)
        entry->flags |= MEF_LookDisabled;
    else
        entry->flags &= ~MEF_LookDisabled;
}
static void MenuEntry_HideOnCondition(MenuEntry_t * const entry, const int32_t condition)
{
    if (condition)
        entry->flags |= MEF_Hidden;
    else
        entry->flags &= ~MEF_Hidden;
}

static int32_t Menu_FileExistsInSearchPath(char const *filename)
{
    char *foundPath = nullptr;
    int32_t const oldPathSearchMode = pathsearchmode;

    pathsearchmode = 1;
    int32_t const found = findfrompath(filename, &foundPath) >= 0;
    pathsearchmode = oldPathSearchMode;

    if (foundPath != nullptr)
        Xfree(foundPath);

    if (found)
        return 1;

    BFILE * const fp = Bfopen(filename, "rb");
    if (fp == nullptr)
        return 0;

    Bfclose(fp);
    return 1;
}

static int32_t Menu_IsAddonEpisodeAvailable(MenuAddonEpisode_t const &addon)
{
    auto const caribbeanHasCompanion = []() -> int32_t
    {
        for (auto const filename : Menu_CaribbeanCompanionFilenames)
            if (Menu_FileExistsInSearchPath(filename))
                return 1;

        return 0;
    };

    if (addon.addonNum == ADDON_CARIBBEAN)
    {
        if (FindGroup(DUKECB_CRC) != nullptr || FindGroup(VACA13_CRC) != nullptr
            || FindGroup((int32_t)0x65B5F690) != nullptr || FindGroup((int32_t)0x64CF2351) != nullptr)
            return 1;

        if (FindGroup(VACA15_CRC) != nullptr || FindGroup(VACAPP_CRC) != nullptr)
            return caribbeanHasCompanion();
    }

    for (int32_t i = 0; i < addon.crcCount; ++i)
        if (FindGroup(addon.crcs[i]) != nullptr)
            return 1;

    int32_t foundMainFile = 0;
    for (int32_t i = 0; i < addon.filenameCount; ++i)
    {
        if (Menu_FileExistsInSearchPath(addon.filenames[i]))
        {
            foundMainFile = 1;
            break;
        }
    }

    if (!foundMainFile)
        return 0;

    if (addon.addonNum == ADDON_CARIBBEAN)
        return 1;

    return 1;
}

static int32_t Menu_RelaunchWithAddon(int32_t const addonNum, char const * const extraArgs = nullptr)
{
#ifdef SPLITSCREEN_DESKTOP_WIN32
    char exePath[BMAX_PATH];
    if (GetModuleFileNameA(nullptr, exePath, ARRAY_SIZE(exePath)) == 0)
        return 0;

    char commandLine[BMAX_PATH * 6 + 256];
    if (addonNum > ADDON_NONE)
        Bsnprintf(commandLine, sizeof(commandLine), "\"%s\" -noinstancechecking%s -addon %d%s%s", exePath, g_parametersForRelaunch, addonNum,
                  extraArgs != nullptr && extraArgs[0] != '\0' ? " " : "",
                  extraArgs != nullptr ? extraArgs : "");
    else
        Bsnprintf(commandLine, sizeof(commandLine), "\"%s\" -noinstancechecking%s%s%s", exePath, g_parametersForRelaunch,
                  extraArgs != nullptr && extraArgs[0] != '\0' ? " " : "",
                  extraArgs != nullptr ? extraArgs : "");

    Test_AddRelaunchArgs(commandLine, sizeof(commandLine));

    CONFIG_WriteSetup(0);

    S_StopMusic();
    S_MusicShutdown();
    S_SoundShutdown();

    STARTUPINFOA startupInfo {};
    PROCESS_INFORMATION processInfo {};
    startupInfo.cb = sizeof(startupInfo);
    startupInfo.dwFlags = STARTF_USESHOWWINDOW;
    startupInfo.wShowWindow = SW_SHOWNORMAL;

    if (!CreateProcessA(nullptr, commandLine, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startupInfo, &processInfo))
    {
        G_ClearSplitScreenRelaunchState();
        S_SoundStartup();
        S_MusicStartup();
        S_ClearSoundLocks();
        S_RestartMusic();
        return 0;
    }

    CloseHandle(processInfo.hProcess);
    CloseHandle(processInfo.hThread);

    app_exit(EXIT_SUCCESS);
#elif defined EDUKE32_UWP
    // UWP can't start a new process, but it can ask the system to restart the app.
    // The relaunch state file the callers write first (splitscreen_relaunch.tmp, read
    // back at startup by G_ReadSplitScreenRelaunchState) carries the add-on and what
    // to start or load, so no command line is needed.
    (void)addonNum;
    (void)extraArgs;

    CONFIG_WriteSetup(0);

    S_StopMusic();
    S_MusicShutdown();
    S_SoundShutdown();

    if (uwp_request_restart())
        return 1;  // the system closes the app and starts it again

    G_ClearSplitScreenRelaunchState();
    S_SoundStartup();
    S_MusicStartup();
    S_ClearSoundLocks();
    S_RestartMusic();
    return 0;
#else
    (void)addonNum;
    (void)extraArgs;
    return 0;
#endif
}

#ifdef SPLITSCREEN_DESKTOP_WIN32
static char g_updateStatus[128] = "";
static char g_updateLatestVersion[64] = "";
static int32_t g_updateLatestBuild = 0;
static char g_updateDownloadUrl[1024] = "";
static HANDLE g_updateCheckProcess = nullptr;
static char g_updateCheckScriptPath[BMAX_PATH] = "";
static char g_updateCheckResultPath[BMAX_PATH] = "";
static int32_t g_updateInstallAvailable = 0;
static HANDLE g_updateDownloadThread = nullptr;
static LONG g_updateDownloadResult = 0;
static char g_updateDownloadZipPath[BMAX_PATH] = "";

enum SplitScreenUpdateInstallMode_t
{
    UPDATE_INSTALL_NONE,
    UPDATE_INSTALL_NEW_VERSION,
    UPDATE_INSTALL_REINSTALL_LATEST,
};

// "v0.7 build 6", or just the tag when the release title has no build number.
static char const *Menu_SplitScreenLatestReleaseName(void)
{
    static char name[96];

    if (g_updateLatestBuild > 0)
        Bsnprintf(name, sizeof(name), "%s build %d", g_updateLatestVersion, g_updateLatestBuild);
    else
        Bstrncpyz(name, g_updateLatestVersion, sizeof(name));

    return name;
}

static void Menu_PowerShellQuote(char * const out, size_t const outSize, char const * const in)
{
    size_t pos = 0;

    if (outSize == 0)
        return;

    out[pos++] = '\'';

    for (char const *p = in; *p != '\0' && pos + 2 < outSize; ++p)
    {
        out[pos++] = *p;
        if (*p == '\'' && pos + 1 < outSize)
            out[pos++] = '\'';
    }

    if (pos + 1 < outSize)
        out[pos++] = '\'';

    out[pos] = '\0';
}

static int32_t Menu_WriteTextFile(char const * const path, char const * const text)
{
    FILE * const fp = fopen(path, "wb");
    if (fp == nullptr)
        return 0;

    fputs(text, fp);
    fclose(fp);
    return 1;
}

static void Menu_TrimLineEnd(char * const text)
{
    size_t length = Bstrlen(text);
    while (length > 0 && (text[length - 1] == '\r' || text[length - 1] == '\n' || text[length - 1] == ' ' || text[length - 1] == '\t'))
        text[--length] = '\0';
}

static int32_t Menu_RunPowerShellScript(char const * const scriptPath, int32_t const waitForExit, int32_t const visible)
{
    char commandLine[BMAX_PATH * 2 + 128];
    Bsnprintf(commandLine, sizeof(commandLine), "\"powershell.exe\" -NoProfile -ExecutionPolicy Bypass -File \"%s\"", scriptPath);

    STARTUPINFOA startupInfo {};
    PROCESS_INFORMATION processInfo {};
    startupInfo.cb = sizeof(startupInfo);
    startupInfo.dwFlags = STARTF_USESHOWWINDOW;
    startupInfo.wShowWindow = visible ? SW_SHOWNORMAL : SW_HIDE;

    if (!CreateProcessA(nullptr, commandLine, nullptr, nullptr, FALSE, visible ? 0 : CREATE_NO_WINDOW, nullptr, nullptr, &startupInfo, &processInfo))
        return 0;

    if (waitForExit)
        WaitForSingleObject(processInfo.hProcess, 30000);

    DWORD exitCode = 1;
    GetExitCodeProcess(processInfo.hProcess, &exitCode);

    CloseHandle(processInfo.hProcess);
    CloseHandle(processInfo.hThread);

    return !waitForExit || exitCode == 0;
}

static HANDLE Menu_StartPowerShellScript(char const * const scriptPath, int32_t const visible)
{
    char commandLine[BMAX_PATH * 2 + 128];
    Bsnprintf(commandLine, sizeof(commandLine), "\"powershell.exe\" -NoProfile -ExecutionPolicy Bypass -File \"%s\"", scriptPath);

    STARTUPINFOA startupInfo {};
    PROCESS_INFORMATION processInfo {};
    startupInfo.cb = sizeof(startupInfo);
    startupInfo.dwFlags = STARTF_USESHOWWINDOW;
    startupInfo.wShowWindow = visible ? SW_SHOWNORMAL : SW_HIDE;

    if (!CreateProcessA(nullptr, commandLine, nullptr, nullptr, FALSE, visible ? 0 : CREATE_NO_WINDOW, nullptr, nullptr, &startupInfo, &processInfo))
        return nullptr;

    CloseHandle(processInfo.hThread);
    return processInfo.hProcess;
}

static int32_t Menu_ParseVersionNumbers(char const *version, int32_t out[3])
{
    out[0] = out[1] = out[2] = 0;

    int32_t count = 0;
    for (char const *p = version; *p != '\0' && count < 3; )
    {
        while (*p != '\0' && (*p < '0' || *p > '9'))
            ++p;

        if (*p == '\0')
            break;

        out[count++] = Batol(p);

        while (*p >= '0' && *p <= '9')
            ++p;
    }

    return count > 0;
}

static int32_t Menu_IsVersionNewer(char const * const latest, char const * const current)
{
    int32_t latestParts[3], currentParts[3];
    if (!Menu_ParseVersionNumbers(latest, latestParts) || !Menu_ParseVersionNumbers(current, currentParts))
        return Bstrcmp(latest, current) != 0;

    for (int32_t i = 0; i < 3; ++i)
    {
        if (latestParts[i] > currentParts[i])
            return 1;
        if (latestParts[i] < currentParts[i])
            return 0;
    }

    return 0;
}

static int32_t Menu_ReadSplitScreenUpdateResult(char const * const resultPath, char * const version, size_t const versionSize, char * const downloadUrl, size_t const downloadUrlSize, int32_t * const build)
{
    if (build != nullptr)
        *build = 0;

    FILE * const fp = fopen(resultPath, "rb");
    if (fp == nullptr)
        return 0;

    if (fgets(version, versionSize, fp) == nullptr || fgets(downloadUrl, downloadUrlSize, fp) == nullptr)
    {
        fclose(fp);
        return 0;
    }

    char buildLine[32];
    if (build != nullptr && fgets(buildLine, sizeof(buildLine), fp) != nullptr)
    {
        int32_t const number = (int32_t)Batol(buildLine);
        *build = number > 0 ? number : 0;
    }

    fclose(fp);
    Menu_TrimLineEnd(version);
    Menu_TrimLineEnd(downloadUrl);
    return version[0] != '\0' && downloadUrl[0] != '\0';
}

static int32_t Menu_ReadTextFileIntoBuffer(char const * const path, char * const out, size_t const outSize)
{
    if (outSize == 0)
        return 0;

    out[0] = '\0';

    FILE * const fp = fopen(path, "rb");
    if (fp == nullptr)
        return 0;

    size_t const bytesRead = fread(out, 1, outSize - 1, fp);
    fclose(fp);

    out[bytesRead] = '\0';
    return bytesRead > 0;
}

static int32_t Menu_ExtractJsonStringValue(char const * const json, char const * const key, char * const out, size_t const outSize)
{
    if (outSize == 0)
        return 0;

    out[0] = '\0';

    char keyPattern[128];
    Bsnprintf(keyPattern, sizeof(keyPattern), "\"%s\"", key);

    char const *keyPos = Bstrstr(json, keyPattern);
    if (keyPos == nullptr)
        return 0;

    char const *value = Bstrchr(keyPos + Bstrlen(keyPattern), ':');
    if (value == nullptr)
        return 0;

    ++value;
    while (*value == ' ' || *value == '\t' || *value == '\r' || *value == '\n')
        ++value;

    if (*value != '"')
        return 0;

    ++value;

    size_t pos = 0;
    while (*value != '\0' && *value != '"' && pos + 1 < outSize)
    {
        if (*value == '\\' && value[1] != '\0')
            ++value;

        out[pos++] = *value++;
    }

    out[pos] = '\0';
    return out[0] != '\0';
}

// Like Menu_ExtractJsonStringValue, but only matches a key of the outermost object, so a
// "name" inside "author" or "assets" is never taken for the release's own "name".
static int32_t Menu_ExtractJsonTopLevelString(char const * const json, char const * const key, char * const out, size_t const outSize)
{
    size_t const keyLength = Bstrlen(key);
    int32_t depth = 0;

    for (char const *p = json; *p != '\0'; ++p)
    {
        if (*p == '{' || *p == '[')
            ++depth;
        else if (*p == '}' || *p == ']')
            --depth;
        else if (*p == '"')
        {
            char const * const start = p + 1;

            for (++p; *p != '\0' && *p != '"'; ++p)
                if (*p == '\\' && p[1] != '\0')
                    ++p;

            if (*p == '\0')
                return 0;

            if (depth != 1 || (size_t)(p - start) != keyLength || Bstrncmp(start, key, keyLength) != 0)
                continue;

            char const *after = p + 1;
            while (*after == ' ' || *after == '\t' || *after == '\r' || *after == '\n')
                ++after;

            if (*after == ':')
                return Menu_ExtractJsonStringValue(start - 1, key, out, outSize);
        }
    }

    return 0;
}

// The N of "build N" in a release title such as "v0.7 (build 6)"; 0 if none.
static int32_t Menu_ParseReleaseBuild(char const * const title)
{
    for (char const *p = title; *p != '\0'; ++p)
    {
        if (Bstrncasecmp(p, "build", 5) != 0)
            continue;

        char const *number = p + 5;
        while (*number == ' ' || *number == '#')
            ++number;

        if (*number >= '0' && *number <= '9')
            return Batol(number);
    }

    return 0;
}

static int32_t Menu_ExtractReleaseBuild(char const * const json)
{
    char releaseTitle[256];
    return Menu_ExtractJsonTopLevelString(json, "name", releaseTitle, sizeof(releaseTitle)) ? Menu_ParseReleaseBuild(releaseTitle) : 0;
}

// A higher version is newer. The same version is newer only when its build number is higher;
// a release whose title has no build number (0) never counts as newer than the same version.
static int32_t Menu_IsUpdateNewer(char const * const latestVersion, int32_t const latestBuild, char const * const currentVersion, int32_t const currentBuild)
{
    if (Menu_IsVersionNewer(latestVersion, currentVersion))
        return 1;

    if (Menu_IsVersionNewer(currentVersion, latestVersion))
        return 0;

    return latestBuild > currentBuild;
}

static int32_t Menu_ExtractReleaseZipUrl(char const * const json, char * const out, size_t const outSize)
{
    char const *search = json;
    char fallback[1024] = "";

    while ((search = Bstrstr(search, "\"browser_download_url\"")) != nullptr)
    {
        char url[1024];
        if (Menu_ExtractJsonStringValue(search, "browser_download_url", url, sizeof(url)) && Bstrstr(url, ".zip") != nullptr)
        {
            if (Bstrstr(url, "windows") != nullptr && Bstrstr(url, "x64") != nullptr)
            {
                Bstrncpyz(out, url, outSize);
                return 1;
            }

            if (fallback[0] == '\0')
                Bstrncpyz(fallback, url, sizeof(fallback));
        }

        search += 22;
    }

    if (fallback[0] == '\0')
        return 0;

    Bstrncpyz(out, fallback, outSize);
    return 1;
}

static int32_t Menu_DownloadFileUrlMon(char const * const url, char const * const destination)
{
    HMODULE const urlmon = LoadLibraryA("urlmon.dll");
    if (urlmon == nullptr)
        return 0;

    typedef HRESULT (WINAPI *URLDownloadToFileAFunc)(void *, LPCSTR, LPCSTR, DWORD, void *);
    auto const download = (URLDownloadToFileAFunc)GetProcAddress(urlmon, "URLDownloadToFileA");
    if (download == nullptr)
    {
        FreeLibrary(urlmon);
        return 0;
    }

    HRESULT const result = download(nullptr, url, destination, 0, nullptr);
    FreeLibrary(urlmon);
    return SUCCEEDED(result);
}

static int32_t Menu_DownloadFileWinInet(char const * const url, char const * const destination)
{
    HMODULE const wininet = LoadLibraryA("wininet.dll");
    if (wininet == nullptr)
        return 0;

    typedef void * HINTERNET_LOCAL;
    typedef HINTERNET_LOCAL (WINAPI *InternetOpenAFunc)(LPCSTR, DWORD, LPCSTR, LPCSTR, DWORD);
    typedef HINTERNET_LOCAL (WINAPI *InternetOpenUrlAFunc)(HINTERNET_LOCAL, LPCSTR, LPCSTR, DWORD, DWORD, DWORD_PTR);
    typedef BOOL (WINAPI *InternetReadFileFunc)(HINTERNET_LOCAL, LPVOID, DWORD, LPDWORD);
    typedef BOOL (WINAPI *InternetCloseHandleFunc)(HINTERNET_LOCAL);

    auto const internetOpen = (InternetOpenAFunc)GetProcAddress(wininet, "InternetOpenA");
    auto const internetOpenUrl = (InternetOpenUrlAFunc)GetProcAddress(wininet, "InternetOpenUrlA");
    auto const internetReadFile = (InternetReadFileFunc)GetProcAddress(wininet, "InternetReadFile");
    auto const internetCloseHandle = (InternetCloseHandleFunc)GetProcAddress(wininet, "InternetCloseHandle");

    if (internetOpen == nullptr || internetOpenUrl == nullptr || internetReadFile == nullptr || internetCloseHandle == nullptr)
    {
        FreeLibrary(wininet);
        return 0;
    }

    FILE * const fp = fopen(destination, "wb");
    if (fp == nullptr)
    {
        FreeLibrary(wininet);
        return 0;
    }

    DWORD constexpr INTERNET_OPEN_TYPE_PRECONFIG_LOCAL = 0;
    DWORD constexpr INTERNET_FLAG_RELOAD_LOCAL = 0x80000000u;
    DWORD constexpr INTERNET_FLAG_NO_CACHE_WRITE_LOCAL = 0x04000000u;
    DWORD constexpr INTERNET_FLAG_SECURE_LOCAL = 0x00800000u;

    HINTERNET_LOCAL const session = internetOpen("DukeSplitScreen", INTERNET_OPEN_TYPE_PRECONFIG_LOCAL, nullptr, nullptr, 0);
    if (session == nullptr)
    {
        fclose(fp);
        FreeLibrary(wininet);
        return 0;
    }

    HINTERNET_LOCAL const request = internetOpenUrl(session, url, nullptr, 0,
                                                    INTERNET_FLAG_RELOAD_LOCAL | INTERNET_FLAG_NO_CACHE_WRITE_LOCAL | INTERNET_FLAG_SECURE_LOCAL, 0);
    if (request == nullptr)
    {
        internetCloseHandle(session);
        fclose(fp);
        FreeLibrary(wininet);
        return 0;
    }

    char buffer[32768];
    BOOL ok = TRUE;

    for (;;)
    {
        DWORD bytesRead = 0;
        ok = internetReadFile(request, buffer, ARRAY_SIZE(buffer), &bytesRead);
        if (!ok || bytesRead == 0)
            break;

        if (fwrite(buffer, 1, bytesRead, fp) != bytesRead)
        {
            ok = FALSE;
            break;
        }
    }

    internetCloseHandle(request);
    internetCloseHandle(session);
    fclose(fp);
    FreeLibrary(wininet);

    return ok;
}

static int32_t Menu_DownloadUpdatePackage(char const * const url, char const * const destination)
{
    remove(destination);
    return Menu_DownloadFileWinInet(url, destination) || Menu_DownloadFileUrlMon(url, destination);
}

struct splitScreenUpdateDownloadParams_t
{
    char url[1024];
    char destination[BMAX_PATH];
};

static DWORD WINAPI Menu_DownloadSplitScreenUpdateThread(void * const data)
{
    splitScreenUpdateDownloadParams_t * const params = (splitScreenUpdateDownloadParams_t *)data;
    int32_t const ok = params != nullptr && Menu_DownloadUpdatePackage(params->url, params->destination);
    delete params;
    InterlockedExchange(&g_updateDownloadResult, ok ? 1 : -1);
    return 0;
}

static void Menu_WindowsCommandLineQuote(char * const out, size_t const outSize, char const * const in)
{
    size_t pos = 0;

    if (outSize == 0)
        return;

    out[pos++] = '"';

    for (char const *p = in; *p != '\0' && pos + 2 < outSize; ++p)
    {
        if (*p == '"' || *p == '\\')
            out[pos++] = '\\';

        out[pos++] = *p;
    }

    if (pos + 1 < outSize)
        out[pos++] = '"';

    out[pos] = '\0';
}

static void Menu_CreateParentDirectories(char const * const filename)
{
    char path[BMAX_PATH];
    Bstrncpyz(path, filename, ARRAY_SIZE(path));

    for (char *p = path; *p != '\0'; ++p)
    {
        if (*p != '/' && *p != '\\')
            continue;

        char const saved = *p;
        *p = '\0';

        if (path[0] != '\0' && !(path[1] == ':' && path[2] == '\0'))
            CreateDirectoryA(path, nullptr);

        *p = saved;
    }
}

static int32_t Menu_UpdatePathHasSuffix(char const * const path, char const * const suffix)
{
    size_t const pathLen = Bstrlen(path);
    size_t const suffixLen = Bstrlen(suffix);

    return pathLen >= suffixLen && Bstrcasecmp(path + pathLen - suffixLen, suffix) == 0;
}

static int32_t Menu_ShouldSkipUpdateEntry(char const * const rel)
{
    if (rel[0] == '\0' || rel[0] == '/' || rel[0] == '\\' || Bstrchr(rel, ':') != nullptr)
        return 1;

    if (Bstrstr(rel, "../") != nullptr || Bstrstr(rel, "/../") != nullptr || Bstrstr(rel, "..\\") != nullptr || Bstrstr(rel, "\\..\\") != nullptr)
        return 1;

    if (Bstrncasecmp(rel, "saves/", 6) == 0 || Bstrncasecmp(rel, "save/", 5) == 0 || Bstrncasecmp(rel, "screenshots/", 12) == 0)
        return 1;

    return Menu_UpdatePathHasSuffix(rel, ".grp") || Menu_UpdatePathHasSuffix(rel, ".cfg") ||
           Menu_UpdatePathHasSuffix(rel, ".esv") || Menu_UpdatePathHasSuffix(rel, ".esv.addon") || Menu_UpdatePathHasSuffix(rel, ".esv.details") ||
           Menu_UpdatePathHasSuffix(rel, ".esv.progress") || Menu_UpdatePathHasSuffix(rel, ".esv.pickups") ||
           Menu_UpdatePathHasSuffix(rel, ".sav") || Menu_UpdatePathHasSuffix(rel, ".log");
}

static char const *Menu_StripUpdatePackageRoot(char const * const rel)
{
    char const * const slash = Bstrchr(rel, '/');
    if (slash == nullptr)
        return rel;

    size_t const firstPartLen = slash - rel;
    char firstPart[BMAX_PATH];
    if (firstPartLen >= ARRAY_SIZE(firstPart))
        return rel;

    Bmemcpy(firstPart, rel, firstPartLen);
    firstPart[firstPartLen] = '\0';

    if (Bstrncasecmp(firstPart, "eduke32-split-screen-", 21) == 0)
        return slash + 1;

    return rel;
}

static int32_t Menu_NormalizeUpdateEntryName(char * const out, size_t const outSize, char const * raw)
{
    if (outSize == 0)
        return 0;

    if (raw[0] == '|')
        ++raw;

    size_t pos = 0;
    for (; *raw != '\0' && pos + 1 < outSize; ++raw)
        out[pos++] = (*raw == '\\') ? '/' : *raw;

    out[pos] = '\0';

    char const * const stripped = Menu_StripUpdatePackageRoot(out);
    if (stripped != out)
        Bmemmove(out, stripped, Bstrlen(stripped) + 1);

    return !Menu_ShouldSkipUpdateEntry(out);
}

static int32_t Menu_ExtractUpdateZip(char const * const zipPath, char const * const rootPath)
{
    if (kzaddstack(zipPath) < 0)
        return 0;

    char found[BMAX_PATH];
    char rel[BMAX_PATH];
    char dest[BMAX_PATH];
    char buffer[32768];
    int32_t extracted = 0;

    Bstrcpy(found, "*");
    kzfindfilestart(found);

    while (kzfindfile(found))
    {
        if (found[0] != '|')
            continue;

        if (!Menu_NormalizeUpdateEntryName(rel, ARRAY_SIZE(rel), found))
            continue;

        size_t const relLen = Bstrlen(rel);
        if (relLen == 0 || rel[relLen - 1] == '/')
            continue;

        if (!kzopen(found))
            continue;

        Bsnprintf(dest, ARRAY_SIZE(dest), "%s/%s", rootPath, rel);
        Bcorrectfilename(dest, 0);
        Menu_CreateParentDirectories(dest);

        FILE * const fp = fopen(dest, "wb");
        if (fp == nullptr)
        {
            kzclose();
            kzuninit();
            return 0;
        }

        int32_t remaining = kzfilelength();
        while (remaining > 0)
        {
            int32_t const chunk = min<int32_t>(remaining, ARRAY_SIZE(buffer));
            if (kzread(buffer, chunk) != chunk || fwrite(buffer, 1, chunk, fp) != (size_t)chunk)
            {
                fclose(fp);
                kzclose();
                kzuninit();
                return 0;
            }

            remaining -= chunk;
        }

        fclose(fp);
        kzclose();
        ++extracted;
    }

    kzuninit();
    return extracted > 0;
}

static void Menu_AttachUpdaterConsole(void)
{
    AllocConsole();
    FILE *dummy;
    freopen_s(&dummy, "CONOUT$", "w", stdout);
    freopen_s(&dummy, "CONOUT$", "w", stderr);
    freopen_s(&dummy, "CONIN$", "r", stdin);
    setvbuf(stdout, nullptr, _IONBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
    SetConsoleTitleA("Duke Split Screen Updater");
}

static int32_t Menu_StartUpdatedGame(char const * const exePath, char const * const rootPath)
{
    char exeQuoted[BMAX_PATH * 2];
    Menu_WindowsCommandLineQuote(exeQuoted, sizeof(exeQuoted), exePath);

    char commandLine[BMAX_PATH * 2 + 64];
    Bsnprintf(commandLine, sizeof(commandLine), "%s -noinstancechecking", exeQuoted);

    STARTUPINFOA startupInfo {};
    PROCESS_INFORMATION processInfo {};
    startupInfo.cb = sizeof(startupInfo);

    if (!CreateProcessA(nullptr, commandLine, nullptr, nullptr, FALSE, 0, nullptr, rootPath, &startupInfo, &processInfo))
        return 0;

    CloseHandle(processInfo.hThread);
    CloseHandle(processInfo.hProcess);
    return 1;
}

int32_t Menu_RunSplitScreenUpdaterMode(int argc, char const* const* argv)
{
    if (argc < 7 || Bstrcmp(argv[1], "-splitscreen-updater") != 0)
        return 0;

    DWORD const pidToWait = (DWORD)Bstrtoul(argv[2], nullptr, 10);
    char const * const rootPath = argv[3];
    char const * const exePath = argv[4];
    char const * const zipPath = argv[5];
    char const * const version = argv[6];

    Menu_AttachUpdaterConsole();

    printf("\nDuke Nukem 3D Split-Screen updater\n");
    printf("Updating Duke Split Screen to %s\n\n", version);
    printf("Please wait. Do not close this window.\n\n");

    printf("[1/4] Waiting for the game to close...\n");
    HANDLE const process = OpenProcess(SYNCHRONIZE, FALSE, pidToWait);
    if (process != nullptr)
    {
        WaitForSingleObject(process, 30000);
        CloseHandle(process);
    }
    Sleep(500);

    printf("[2/4] Checking downloaded package...\n");
    FILE * const zipFile = fopen(zipPath, "rb");
    if (zipFile == nullptr)
        goto fail;
    fclose(zipFile);

    printf("[3/4] Installing files...\n");
    if (!Menu_ExtractUpdateZip(zipPath, rootPath))
        goto fail;

    printf("[4/4] Restarting Duke Split Screen...\n");
    remove(zipPath);

    if (!Menu_StartUpdatedGame(exePath, rootPath))
        goto fail;

    printf("\nUpdate installed.\n");
    Sleep(1000);
    return 1;

fail:
    printf("\nUpdate failed.\n");
    printf("The game folder was left untouched where possible.\n");
    printf("Press Enter to close this window.\n");
    getchar();
    return 1;
}

static int32_t Menu_DownloadTextWinInet(char const * const url, char * const out, size_t const outSize)
{
    if (outSize == 0)
        return 0;

    out[0] = '\0';

    HMODULE const wininet = LoadLibraryA("wininet.dll");
    if (wininet == nullptr)
        return 0;

    typedef void * HINTERNET_LOCAL;
    typedef HINTERNET_LOCAL (WINAPI *InternetOpenAFunc)(LPCSTR, DWORD, LPCSTR, LPCSTR, DWORD);
    typedef HINTERNET_LOCAL (WINAPI *InternetOpenUrlAFunc)(HINTERNET_LOCAL, LPCSTR, LPCSTR, DWORD, DWORD, DWORD_PTR);
    typedef BOOL (WINAPI *InternetReadFileFunc)(HINTERNET_LOCAL, LPVOID, DWORD, LPDWORD);
    typedef BOOL (WINAPI *InternetCloseHandleFunc)(HINTERNET_LOCAL);

    auto const internetOpen = (InternetOpenAFunc)GetProcAddress(wininet, "InternetOpenA");
    auto const internetOpenUrl = (InternetOpenUrlAFunc)GetProcAddress(wininet, "InternetOpenUrlA");
    auto const internetReadFile = (InternetReadFileFunc)GetProcAddress(wininet, "InternetReadFile");
    auto const internetCloseHandle = (InternetCloseHandleFunc)GetProcAddress(wininet, "InternetCloseHandle");

    if (internetOpen == nullptr || internetOpenUrl == nullptr || internetReadFile == nullptr || internetCloseHandle == nullptr)
    {
        FreeLibrary(wininet);
        return 0;
    }

    DWORD constexpr INTERNET_OPEN_TYPE_PRECONFIG_LOCAL = 0;
    DWORD constexpr INTERNET_FLAG_RELOAD_LOCAL = 0x80000000u;
    DWORD constexpr INTERNET_FLAG_NO_CACHE_WRITE_LOCAL = 0x04000000u;
    DWORD constexpr INTERNET_FLAG_SECURE_LOCAL = 0x00800000u;

    HINTERNET_LOCAL const session = internetOpen("DukeSplitScreen", INTERNET_OPEN_TYPE_PRECONFIG_LOCAL, nullptr, nullptr, 0);
    if (session == nullptr)
    {
        FreeLibrary(wininet);
        return 0;
    }

    char const headers[] = "Accept: application/vnd.github+json\r\n";
    HINTERNET_LOCAL const request = internetOpenUrl(session, url, headers, ARRAY_SIZE(headers) - 1,
                                                    INTERNET_FLAG_RELOAD_LOCAL | INTERNET_FLAG_NO_CACHE_WRITE_LOCAL | INTERNET_FLAG_SECURE_LOCAL, 0);
    if (request == nullptr)
    {
        internetCloseHandle(session);
        FreeLibrary(wininet);
        return 0;
    }

    size_t pos = 0;
    BOOL ok = TRUE;
    while (pos + 1 < outSize)
    {
        DWORD bytesRead = 0;
        ok = internetReadFile(request, out + pos, (DWORD)min<size_t>(4096, outSize - pos - 1), &bytesRead);
        if (!ok || bytesRead == 0)
            break;

        pos += bytesRead;
    }

    out[pos] = '\0';

    internetCloseHandle(request);
    internetCloseHandle(session);
    FreeLibrary(wininet);

    return ok && pos > 0;
}

static int32_t Menu_QueryLatestSplitScreenReleaseUrlMon(char * const version, size_t const versionSize, char * const downloadUrl, size_t const downloadUrlSize, int32_t * const build)
{
    char json[65536];
    char const apiUrl[] = "https://api.github.com/repos/ranitado/eduke32-split-screen/releases/latest";

    *build = 0;

    if (Menu_DownloadTextWinInet(apiUrl, json, sizeof(json)))
    {
        *build = Menu_ExtractReleaseBuild(json);
        return Menu_ExtractJsonStringValue(json, "tag_name", version, versionSize)
            && Menu_ExtractReleaseZipUrl(json, downloadUrl, downloadUrlSize);
    }

    char tempPath[BMAX_PATH];
    if (!GetTempPathA(ARRAY_SIZE(tempPath), tempPath))
        return 0;

    char jsonPath[BMAX_PATH];
    Bsnprintf(jsonPath, sizeof(jsonPath), "%seduke32-split-screen-release-%lu.json", tempPath, (unsigned long)GetCurrentProcessId());
    remove(jsonPath);

    if (!Menu_DownloadFileUrlMon(apiUrl, jsonPath))
        return 0;

    int32_t const readOk = Menu_ReadTextFileIntoBuffer(jsonPath, json, sizeof(json));
    remove(jsonPath);

    if (!readOk)
        return 0;

    *build = Menu_ExtractReleaseBuild(json);
    return Menu_ExtractJsonStringValue(json, "tag_name", version, versionSize)
        && Menu_ExtractReleaseZipUrl(json, downloadUrl, downloadUrlSize);
}

static int32_t Menu_WriteSplitScreenUpdateCheckScript(char const * const scriptPath, char const * const resultPath)
{
    char resultPathPS[BMAX_PATH * 2];
    Menu_PowerShellQuote(resultPathPS, sizeof(resultPathPS), resultPath);

    char script[4096];
    Bsnprintf(script, sizeof(script),
        "$ErrorActionPreference='Stop'\r\n"
        "[Net.ServicePointManager]::SecurityProtocol=[Net.SecurityProtocolType]::Tls12\r\n"
        "$headers=@{'User-Agent'='DukeSplitScreen'}\r\n"
        "$rel=Invoke-RestMethod -UseBasicParsing -Headers $headers -Uri 'https://api.github.com/repos/ranitado/eduke32-split-screen/releases/latest'\r\n"
        "$asset=$rel.assets|Where-Object{$_.name -like '*windows*x64*.zip'}|Select-Object -First 1\r\n"
        "if(-not $asset){$asset=$rel.assets|Where-Object{$_.name -like '*.zip'}|Select-Object -First 1}\r\n"
        "if(-not $asset){throw 'No release zip found'}\r\n"
        "$build=0\r\n"
        "if([string]$rel.name -match '(?i)build[ #]*(\\d+)'){$build=[int]$Matches[1]}\r\n"
        "Set-Content -LiteralPath %s -Encoding ASCII -Value ($rel.tag_name + \"`n\" + $asset.browser_download_url + \"`n\" + $build)\r\n",
        resultPathPS);

    return Menu_WriteTextFile(scriptPath, script);
}

static int32_t Menu_QueryLatestSplitScreenRelease(char * const version, size_t const versionSize, char * const downloadUrl, size_t const downloadUrlSize)
{
    char tempPath[BMAX_PATH];
    if (!GetTempPathA(ARRAY_SIZE(tempPath), tempPath))
        return 0;

    char scriptPath[BMAX_PATH], resultPath[BMAX_PATH];
    Bsnprintf(scriptPath, sizeof(scriptPath), "%seduke32-split-screen-check-%lu.ps1", tempPath, (unsigned long)GetCurrentProcessId());
    Bsnprintf(resultPath, sizeof(resultPath), "%seduke32-split-screen-check-%lu.txt", tempPath, (unsigned long)GetCurrentProcessId());

    if (!Menu_WriteSplitScreenUpdateCheckScript(scriptPath, resultPath))
        return 0;

    int32_t const ok = Menu_RunPowerShellScript(scriptPath, 1, 0);
    remove(scriptPath);

    if (!ok)
    {
        remove(resultPath);
        return 0;
    }

    int32_t const readOk = Menu_ReadSplitScreenUpdateResult(resultPath, version, versionSize, downloadUrl, downloadUrlSize, nullptr);
    remove(resultPath);
    return readOk;
}

static int32_t Menu_LaunchSplitScreenUpdater(char const * const zipPath)
{
    char exePath[BMAX_PATH];
    if (GetModuleFileNameA(nullptr, exePath, ARRAY_SIZE(exePath)) == 0)
        return 0;

    char rootPath[BMAX_PATH];
    Bstrncpyz(rootPath, exePath, sizeof(rootPath));
    char * const slash = Bstrrchr(rootPath, '\\');
    if (slash == nullptr)
        return 0;
    *slash = '\0';

    char tempPath[BMAX_PATH];
    if (!GetTempPathA(ARRAY_SIZE(tempPath), tempPath))
        return 0;

    char updaterPath[BMAX_PATH];
    Bsnprintf(updaterPath, sizeof(updaterPath), "%seduke32-split-screen-updater-%lu.exe", tempPath, (unsigned long)GetCurrentProcessId());

    if (!CopyFileA(exePath, updaterPath, FALSE))
        return 0;

    char updaterQuoted[BMAX_PATH * 2], rootQuoted[BMAX_PATH * 2], exeQuoted[BMAX_PATH * 2], zipQuoted[BMAX_PATH * 2], versionQuoted[256];
    Menu_WindowsCommandLineQuote(updaterQuoted, sizeof(updaterQuoted), updaterPath);
    Menu_WindowsCommandLineQuote(rootQuoted, sizeof(rootQuoted), rootPath);
    Menu_WindowsCommandLineQuote(exeQuoted, sizeof(exeQuoted), exePath);
    Menu_WindowsCommandLineQuote(zipQuoted, sizeof(zipQuoted), zipPath);
    Menu_WindowsCommandLineQuote(versionQuoted, sizeof(versionQuoted), g_updateLatestVersion[0] != '\0' ? Menu_SplitScreenLatestReleaseName() : "latest version");

    char commandLine[BMAX_PATH * 6];
    Bsnprintf(commandLine, sizeof(commandLine), "%s -splitscreen-updater %lu %s %s %s %s",
              updaterQuoted, (unsigned long)GetCurrentProcessId(), rootQuoted, exeQuoted, zipQuoted, versionQuoted);

    STARTUPINFOA startupInfo {};
    PROCESS_INFORMATION processInfo {};
    startupInfo.cb = sizeof(startupInfo);

    if (!CreateProcessA(updaterPath, commandLine, nullptr, nullptr, FALSE, 0, nullptr, rootPath, &startupInfo, &processInfo))
    {
        DeleteFileA(updaterPath);
        return 0;
    }

    CloseHandle(processInfo.hThread);
    CloseHandle(processInfo.hProcess);
    return 1;
}

static void Menu_FinishSplitScreenUpdateCheck(int32_t const ok)
{
    char latestVersion[64], downloadUrl[1024];
    int32_t latestBuild = 0;

    g_updateInstallAvailable = UPDATE_INSTALL_NONE;
    g_updateLatestVersion[0] = '\0';
    g_updateLatestBuild = 0;
    g_updateDownloadUrl[0] = '\0';

    if ((!ok || !Menu_ReadSplitScreenUpdateResult(g_updateCheckResultPath, latestVersion, sizeof(latestVersion), downloadUrl, sizeof(downloadUrl), &latestBuild))
        && !Menu_QueryLatestSplitScreenReleaseUrlMon(latestVersion, sizeof(latestVersion), downloadUrl, sizeof(downloadUrl), &latestBuild))
    {
        Bstrncpyz(g_updateStatus, "Update check failed", sizeof(g_updateStatus));
        return;
    }

    Bstrncpyz(g_updateLatestVersion, latestVersion, sizeof(g_updateLatestVersion));
    g_updateLatestBuild = latestBuild;
    Bstrncpyz(g_updateDownloadUrl, downloadUrl, sizeof(g_updateDownloadUrl));

    if (!Menu_IsUpdateNewer(latestVersion, latestBuild, SPLITSCREEN_MOD_VERSION, SPLITSCREEN_MOD_BUILD))
    {
        Bsnprintf(g_updateStatus, sizeof(g_updateStatus), "No new updates  Latest: %s", Menu_SplitScreenLatestReleaseName());
        g_updateInstallAvailable = UPDATE_INSTALL_REINSTALL_LATEST;
        return;
    }

    Bsnprintf(g_updateStatus, sizeof(g_updateStatus), "Update found: %s", Menu_SplitScreenLatestReleaseName());
    g_updateInstallAvailable = UPDATE_INSTALL_NEW_VERSION;
}

static void Menu_UpdateSplitScreenUpdateCheck(void)
{
    if (g_updateDownloadThread != nullptr)
    {
        DWORD exitCode = 0;
        if (GetExitCodeThread(g_updateDownloadThread, &exitCode) && exitCode == STILL_ACTIVE)
            return;

        CloseHandle(g_updateDownloadThread);
        g_updateDownloadThread = nullptr;

        if (InterlockedCompareExchange(&g_updateDownloadResult, 0, 0) != 1)
        {
            remove(g_updateDownloadZipPath);
            g_updateDownloadZipPath[0] = '\0';
            Bstrncpyz(g_updateStatus, "Download failed", sizeof(g_updateStatus));
            return;
        }

        Bsnprintf(g_updateStatus, sizeof(g_updateStatus), "Installing %s...", Menu_SplitScreenLatestReleaseName());
        if (!Menu_LaunchSplitScreenUpdater(g_updateDownloadZipPath))
        {
            remove(g_updateDownloadZipPath);
            g_updateDownloadZipPath[0] = '\0';
            Bstrncpyz(g_updateStatus, "Could not start updater", sizeof(g_updateStatus));
            return;
        }

        CONFIG_WriteSetup(0);
        app_exit(EXIT_SUCCESS);
    }

    if (g_updateCheckProcess == nullptr)
        return;

    DWORD exitCode = 1;
    if (!GetExitCodeProcess(g_updateCheckProcess, &exitCode))
    {
        CloseHandle(g_updateCheckProcess);
        g_updateCheckProcess = nullptr;
        remove(g_updateCheckScriptPath);
        remove(g_updateCheckResultPath);
        Bstrncpyz(g_updateStatus, "Update check failed", sizeof(g_updateStatus));
        return;
    }

    if (exitCode == STILL_ACTIVE)
        return;

    CloseHandle(g_updateCheckProcess);
    g_updateCheckProcess = nullptr;
    remove(g_updateCheckScriptPath);

    Menu_FinishSplitScreenUpdateCheck(exitCode == 0);
    remove(g_updateCheckResultPath);
}

static void Menu_StartSplitScreenUpdateCheck(void)
{
    if (g_updateCheckProcess != nullptr)
    {
        Bstrncpyz(g_updateStatus, "Searching...", sizeof(g_updateStatus));
        return;
    }

    char tempPath[BMAX_PATH];
    if (!GetTempPathA(ARRAY_SIZE(tempPath), tempPath))
    {
        Bstrncpyz(g_updateStatus, "Update check failed", sizeof(g_updateStatus));
        return;
    }

    Bsnprintf(g_updateCheckScriptPath, sizeof(g_updateCheckScriptPath), "%seduke32-split-screen-check-%lu.ps1", tempPath, (unsigned long)GetCurrentProcessId());
    Bsnprintf(g_updateCheckResultPath, sizeof(g_updateCheckResultPath), "%seduke32-split-screen-check-%lu.txt", tempPath, (unsigned long)GetCurrentProcessId());
    remove(g_updateCheckResultPath);

    g_updateInstallAvailable = UPDATE_INSTALL_NONE;
    g_updateLatestVersion[0] = '\0';
    g_updateLatestBuild = 0;
    g_updateDownloadUrl[0] = '\0';
    Bstrncpyz(g_updateStatus, "Searching...", sizeof(g_updateStatus));

    if (!Menu_WriteSplitScreenUpdateCheckScript(g_updateCheckScriptPath, g_updateCheckResultPath))
    {
        Bstrncpyz(g_updateStatus, "Update check failed", sizeof(g_updateStatus));
        return;
    }

    g_updateCheckProcess = Menu_StartPowerShellScript(g_updateCheckScriptPath, 0);
    if (g_updateCheckProcess == nullptr)
    {
        remove(g_updateCheckScriptPath);
        Menu_FinishSplitScreenUpdateCheck(0);
        remove(g_updateCheckResultPath);
    }
}

static void Menu_InstallSplitScreenUpdate(void)
{
    if (g_updateDownloadThread != nullptr)
    {
        Bsnprintf(g_updateStatus, sizeof(g_updateStatus), "Downloading %s...", Menu_SplitScreenLatestReleaseName());
        return;
    }

    if (g_updateInstallAvailable == UPDATE_INSTALL_NONE || g_updateDownloadUrl[0] == '\0')
    {
        Bstrncpyz(g_updateStatus, "No update ready", sizeof(g_updateStatus));
        return;
    }

    char tempPath[BMAX_PATH];
    if (!GetTempPathA(ARRAY_SIZE(tempPath), tempPath))
    {
        Bstrncpyz(g_updateStatus, "Could not prepare update", sizeof(g_updateStatus));
        return;
    }

    Bsnprintf(g_updateDownloadZipPath, sizeof(g_updateDownloadZipPath), "%seduke32-split-screen-update-%lu.zip",
              tempPath, (unsigned long)GetCurrentProcessId());
    remove(g_updateDownloadZipPath);

    splitScreenUpdateDownloadParams_t * const params = new splitScreenUpdateDownloadParams_t;
    Bstrncpyz(params->url, g_updateDownloadUrl, sizeof(params->url));
    Bstrncpyz(params->destination, g_updateDownloadZipPath, sizeof(params->destination));

    InterlockedExchange(&g_updateDownloadResult, 0);
    g_updateDownloadThread = CreateThread(nullptr, 0, Menu_DownloadSplitScreenUpdateThread, params, 0, nullptr);
    if (g_updateDownloadThread == nullptr)
    {
        delete params;
        g_updateDownloadZipPath[0] = '\0';
        Bstrncpyz(g_updateStatus, "Could not start download", sizeof(g_updateStatus));
        return;
    }

    Bsnprintf(g_updateStatus, sizeof(g_updateStatus), "Downloading %s...", Menu_SplitScreenLatestReleaseName());
}
#endif

static void Menu_ResetTitleScreenTiles(void)
{
    artClearMapArt();
    tileInvalidate(MENUSCREEN, -1, 255);
    renderFlushPerms();
    videoClearScreen(0L);
    videoNextPage();
}

static int32_t Menu_GetAddonForSave(savebrief_t const &sv)
{
    if (!sv.isValid())
        return g_addonNum;

    int32_t const metadataAddon = G_ReadSaveAddonMetadata(sv.path);
    if (metadataAddon >= ADDON_NONE)
        return metadataAddon;

    savehead_t h {};
    if (G_LoadSaveHeaderNew(sv.path, &h) < 0)
        return g_addonNum;

    char const * const board = h.boardfn;
    if (Bstrstr(board, "DUKEDC") || Bstrstr(board, "dukedc"))
        return ADDON_DUKEDC;
    if (Bstrstr(board, "NWINTER") || Bstrstr(board, "nwinter"))
        return ADDON_NWINTER;
    if (Bstrstr(board, "VACATION") || Bstrstr(board, "vacation") || Bstrstr(board, "VACA") || Bstrstr(board, "vaca"))
        return ADDON_CARIBBEAN;

    if (!Bstrcasecmp(h.scriptname, "DUKEDC.CON"))
        return ADDON_DUKEDC;
    if (!Bstrcasecmp(h.scriptname, "NWINTER.CON"))
        return ADDON_NWINTER;
    if (!Bstrcasecmp(h.scriptname, "VACATION.CON"))
        return ADDON_CARIBBEAN;
    if (Bstrstr(h.savename, "CARIBBEAN") || Bstrstr(h.savename, "Caribbean") || Bstrstr(h.savename, "caribbean"))
        return ADDON_CARIBBEAN;
    if (!Bstrcasecmp(h.scriptname, "GAME.CON"))
        return ADDON_NONE;

    return g_addonNum;
}

static void Menu_PrepareAddonEpisodeEntries(void)
{
    for (int32_t i = 0; i < MENU_ADDON_EPISODE_COUNT; ++i)
    {
        g_addonEpisodeAvailable[i] = Menu_IsAddonEpisodeAvailable(Menu_AddonEpisodes[i]);
        MEO_ADDON_EPISODE[i].linkID = g_addonEpisodeAvailable[i] ? Menu_GetPostContentSimpleNewGameMenu(Menu_AddonEpisodes[i].addonNum) : MENU_ADDONMESSAGE;
        MEO_ADDON_EPISODE[i].animation = MA_Advance;

        ME_ADDON_EPISODE[i] = ME_EPISODE_TEMPLATE;
        ME_ADDON_EPISODE[i].name = Menu_AddonEpisodes[i].name;
        ME_ADDON_EPISODE[i].entry = &MEO_ADDON_EPISODE[i];

        MenuEntry_LookDisabledOnCondition(&ME_ADDON_EPISODE[i], !g_addonEpisodeAvailable[i]);
        MEL_EXTRACONTENT[i] = &ME_ADDON_EPISODE[i];
    }
}

static void Menu_BuildEpisodeMenuEntryList(int32_t const showUserMap)
{
    int32_t entryIndex = 0;

    if (g_developerMode)
    {
        for (int32_t i = 0; i < g_volumeCnt; ++i)
            MEL_EPISODE[entryIndex++] = &ME_EPISODE[i];
    }
    else
    {
        MEL_EPISODE[entryIndex++] = &ME_EPISODE_BASEGAME;
    }

    if (MENU_ADDON_EPISODE_COUNT > 0)
        MEL_EPISODE[entryIndex++] = &ME_EPISODE_EXTRACONTENT;

    if (g_developerMode && showUserMap)
    {
        MEL_EPISODE[entryIndex++] = &ME_Space4_Redfont;
        MEL_EPISODE[entryIndex++] = &ME_EPISODE_USERMAP;
    }
}

static int32_t Menu_GetEpisodeMenuEntryCount(int32_t const showUserMap)
{
    if (VOLUMEONE)
        return g_volumeCnt;

    if (g_developerMode)
        return g_volumeCnt + 1 + (showUserMap ? 2 : 0);

    return 2;
}

static int32_t Menu_GetEpisodeMenuStyleEntryCount(int32_t const showUserMap)
{
    if (VOLUMEONE)
        return g_volumeCnt;

    if (g_developerMode)
        return g_volumeCnt + 1 + (showUserMap ? 1 : 0);

    return 2;
}

static void Menu_UpdateEpisodeMenu(int32_t const showUserMap)
{
    Menu_PrepareAddonEpisodeEntries();
    MenuEntry_HideOnCondition(&ME_EPISODE_USERMAP, !g_developerMode || !showUserMap);
    Menu_BuildEpisodeMenuEntryList(showUserMap);

    M_EPISODE.title = g_developerMode ? "Select An Episode" : "Select Content";
    M_EPISODE.numEntries = Menu_GetEpisodeMenuEntryCount(showUserMap);
    M_EXTRACONTENT.numEntries = MENU_ADDON_EPISODE_COUNT;
    MEO_EPISODE.linkID = Menu_GetPostEpisodeSimpleNewGameMenu();
    MEO_EPISODE_BASEGAME.linkID = Menu_GetPostContentSimpleNewGameMenu(ADDON_NONE);
    Menu_SetEpisodeStyleOffset(!g_developerMode && !VOLUMEONE ? 1 : Menu_GetEpisodeMenuStyleEntryCount(showUserMap));

    if (!g_developerMode && !VOLUMEONE)
        MMF_Top_Episode.pos.y += 5 << 16;
}

static int32_t Menu_GetAddonEpisodeIndex(MenuEntry_t const *entry)
{
    for (int32_t i = 0; i < MENU_ADDON_EPISODE_COUNT; ++i)
        if (entry == &ME_ADDON_EPISODE[i])
            return i;

    return -1;
}

static int32_t Menu_GetActiveContentEntryIndex(void)
{
    if (g_addonNum == ADDON_NONE)
        return 0;

    for (int32_t i = 0; i < MENU_ADDON_EPISODE_COUNT; ++i)
    {
        if (g_addonNum == Menu_AddonEpisodes[i].addonNum)
            return MENU_ADDON_EPISODE_COUNT > 0 ? (g_developerMode ? g_volumeCnt : 1) : 0;
    }

    return 0;
}

static void Menu_SetAddonEpisodeMessage(int32_t const addonIndex)
{
    MenuAddonEpisode_t const &addon = Menu_AddonEpisodes[addonIndex];

    if (!g_addonEpisodeAvailable[addonIndex])
    {
#ifdef EDUKE32_UWP
        // Xbox: add-on files are uploaded to LocalState, or copied there at startup
        // from the USB folder.
        if (addon.addonNum == ADDON_CARIBBEAN)
            Bsnprintf(g_addonEpisodeMessage, sizeof(g_addonEpisodeMessage),
                "Duke Caribbean data not found.\n"
                "Upload VACATION.GRP, and VACATION.CON\n"
                "or VACATION.PRG if your copy has\n"
                "one, to LocalState with the Device\n"
                "Portal, or put them in DukeSplitScreen\n"
                "on a USB drive. Then restart the game.");
        else
            Bsnprintf(g_addonEpisodeMessage, sizeof(g_addonEpisodeMessage),
                "%s data not found.\n"
                "Upload %s to LocalState\n"
                "with the Device Portal, or put it\n"
                "in DukeSplitScreen on a USB drive.\n"
                "Then restart the game.",
                addon.name, addon.requiredFile);
#else
        if (addon.addonNum == ADDON_CARIBBEAN)
            Bsnprintf(g_addonEpisodeMessage, sizeof(g_addonEpisodeMessage),
                "Duke Caribbean data is incomplete.\n"
                "Use a complete VACATION.GRP or add\n"
                "VACATION.PRG / VACATION.CON.");
        else
            Bsnprintf(g_addonEpisodeMessage, sizeof(g_addonEpisodeMessage),
                "%s data not found.\n"
                "Copy %s next to the executable\n"
                "and restart DukeSplitScreen.",
                addon.name, addon.requiredFile);
#endif
        return;
    }

    if (g_addonNum == addon.addonNum)
    {
        Bsnprintf(g_addonEpisodeMessage, sizeof(g_addonEpisodeMessage),
            "%s is already active.\n"
            "Select one of its episodes above.",
            addon.name);
        return;
    }

    Bsnprintf(g_addonEpisodeMessage, sizeof(g_addonEpisodeMessage),
        "Could not restart DukeSplitScreen.\n"
        "Close the game and try again.");
}

static int32_t M_RunMenu_Menu(Menu_t *cm, MenuMenu_t *menu, MenuEntry_t *currentry, int32_t state, vec2_t origin, int actually_draw = 1);
static void Menu_EntryFocus(/*MenuEntry_t *entry*/);

static MenuEntry_t *Menu_AdjustForCurrentEntryAssignment(MenuMenu_t *menu)
{
    MenuEntry_t *currentry = menu->entrylist[menu->currentEntry];

    Bassert(currentry);

    menu->scrollPos = max<int32_t>(menu->scrollPos, 0);

    Menu_EntryFocus(/*currentry*/);

    if (currentry->ybottom - menu->scrollPos > klabs(menu->format->bottomcutoff))
        menu->scrollPos = currentry->ybottom - klabs(menu->format->bottomcutoff);
    else if (currentry->ytop - menu->scrollPos < menu->format->pos.y)
        menu->scrollPos = currentry->ytop - menu->format->pos.y;

    menu->scrollPos = max<int32_t>(menu->scrollPos, 0);

    return currentry;
}

static MenuEntry_t *Menu_AdjustForCurrentEntryAssignmentBlind(MenuMenu_t *menu)
{
    M_RunMenu_Menu(nullptr, menu, nullptr, 0, { 0, 0 }, 0);
    return Menu_AdjustForCurrentEntryAssignment(menu);
}

static int32_t SELECTDIR_z = 65536;

void Menu_PopulateNewGameCustom(void)
{
    M_NEWGAMECUSTOM.title = s_NewGame;

    int e = 0;
    int visible = 0;
    for (MenuGameplayEntry const & entry : g_MenuGameplayEntries)
    {
        if (!entry.isValid())
            break;

        MEL_NEWGAMECUSTOM[e] = &ME_NEWGAMECUSTOMENTRIES[e];

        if (!(MEL_NEWGAMECUSTOM[e]->flags & MEF_Hidden))
            ++visible;

        ++e;
    }
    M_NEWGAMECUSTOM.numEntries = e;
    MMF_Top_NewGameCustom.pos.y = (58 + (3-visible)*6)<<16;
}

void Menu_PopulateNewGameCustomSub(int e)
{
    if ((unsigned)e >= MAXMENUGAMEPLAYENTRIES)
        return;

    MenuGameplayEntry const & entry = g_MenuGameplayEntries[e];
    if (!entry.isValid())
        return;

    M_NEWGAMECUSTOMSUB.title = entry.name;

    int s = 0;
    int visible = 0;
    for (int i = 0; i < MAXMENUGAMEPLAYENTRIES; i++)
    {
        MenuGameplayEntry const & subentry  = entry.subentries[i];
        if (!subentry.isValid())
            break;

        MEL_NEWGAMECUSTOMSUB[s] = &ME_NEWGAMECUSTOMSUBENTRIES[e][s];

        if (!(MEL_NEWGAMECUSTOMSUB[s]->flags & MEF_Hidden))
            ++visible;

        ++s;
    }
    M_NEWGAMECUSTOMSUB.numEntries = s;
    MMF_Top_NewGameCustomSub.pos.y = (58 + (3-visible)*6)<<16;
}

void Menu_PopulateNewGameCustomL3(int e, int s)
{
    if ((unsigned)e >= MAXMENUGAMEPLAYENTRIES || (unsigned)s >= MAXMENUGAMEPLAYENTRIES)
        return;

    MenuGameplayEntry const & entryl1 = g_MenuGameplayEntries[e];
    if (!entryl1.isValid())
        return;

    MenuGameplayEntry const & entryl2 = entryl1.subentries[s];
    if (!entryl2.isValid())
        return;

    M_NEWGAMECUSTOML3.title = entryl2.name;

    int t = 0;
    int visible = 0;
    for (int i = 0; i < MAXMENUGAMEPLAYENTRIES; i++)
    {
        MenuGameplayEntry const & entryl3  = entryl2.subentries[i];

        if (!entryl3.isValid())
            break;

        MEL_NEWGAMECUSTOML3[t] = &ME_NEWGAMECUSTOML3ENTRIES[e][s][t];

        if (!(MEL_NEWGAMECUSTOML3[t]->flags & MEF_Hidden))
            ++visible;

        ++t;
    }
    M_NEWGAMECUSTOML3.numEntries = t;
    MMF_Top_NewGameCustomL3.pos.y = (58 + (3-visible)*6)<<16;
}

static int Menu_GetSelectedJoystickController(void)
{
    g_menuJoystickController = clamp<int32_t>(g_menuJoystickController, 0, MAXSPLITSCREENCONTROLLERS - 1);
    return g_menuJoystickController;
}

static int32_t (*Menu_GetSelectedJoystickFunctions(void))[2]
{
    int const controllerIndex = Menu_GetSelectedJoystickController();
    return controllerIndex == 0 ? ud.config.JoystickFunctions : ud.config.SplitScreenJoystickFunctions[controllerIndex - 1];
}

static int32_t (*Menu_GetSelectedJoystickDigitalFunctions(void))[2]
{
    int const controllerIndex = Menu_GetSelectedJoystickController();
    return controllerIndex == 0 ? ud.config.JoystickDigitalFunctions : ud.config.SplitScreenJoystickDigitalFunctions[controllerIndex - 1];
}

static int32_t *Menu_GetSelectedJoystickAnalogueAxes(void)
{
    int const controllerIndex = Menu_GetSelectedJoystickController();
    return controllerIndex == 0 ? ud.config.JoystickAnalogueAxes : ud.config.SplitScreenJoystickAnalogueAxes[controllerIndex - 1];
}

static float *Menu_GetSelectedJoystickAnalogueSensitivity(void)
{
    int const controllerIndex = Menu_GetSelectedJoystickController();
    return controllerIndex == 0 ? ud.config.JoystickAnalogueSensitivity : ud.config.SplitScreenJoystickAnalogueSensitivity[controllerIndex - 1];
}

static int32_t *Menu_GetSelectedJoystickAnalogueInvert(void)
{
    int const controllerIndex = Menu_GetSelectedJoystickController();
    return controllerIndex == 0 ? ud.config.JoystickAnalogueInvert : ud.config.SplitScreenJoystickAnalogueInvert[controllerIndex - 1];
}

static int32_t *Menu_GetSelectedJoystickAnalogueDead(void)
{
    int const controllerIndex = Menu_GetSelectedJoystickController();
    return controllerIndex == 0 ? ud.config.JoystickAnalogueDead : ud.config.SplitScreenJoystickAnalogueDead[controllerIndex - 1];
}

static int32_t *Menu_GetSelectedJoystickAnalogueSaturate(void)
{
    int const controllerIndex = Menu_GetSelectedJoystickController();
    return controllerIndex == 0 ? ud.config.JoystickAnalogueSaturate : ud.config.SplitScreenJoystickAnalogueSaturate[controllerIndex - 1];
}

static int32_t *Menu_GetSelectedJoystickAimWeight(void)
{
    int const controllerIndex = Menu_GetSelectedJoystickController();
    return controllerIndex == 0 ? &ud.config.JoystickAimWeight : &ud.config.SplitScreenJoystickAimWeight[controllerIndex - 1];
}

static int32_t *Menu_GetSelectedJoystickViewCentering(void)
{
    int const controllerIndex = Menu_GetSelectedJoystickController();
    return controllerIndex == 0 ? &ud.config.JoystickViewCentering : &ud.config.SplitScreenJoystickViewCentering[controllerIndex - 1];
}

static int32_t *Menu_GetSelectedJoystickAimAssist(void)
{
    int const controllerIndex = Menu_GetSelectedJoystickController();
    return controllerIndex == 0 ? &ud.config.JoystickAimAssist : &ud.config.SplitScreenJoystickAimAssist[controllerIndex - 1];
}

static int32_t *Menu_GetSelectedJoystickRumble(void)
{
    int const controllerIndex = Menu_GetSelectedJoystickController();
    return controllerIndex == 0 ? &ud.config.controllerRumble : &ud.config.SplitScreenJoystickRumble[controllerIndex - 1];
}

static int Menu_IsEditingPrimaryJoystick(void)
{
    return Menu_GetSelectedJoystickController() == 0;
}

static void Menu_UpdateJoystickAdvancedEntries(void)
{
    int32_t * const viewCentering = Menu_GetSelectedJoystickViewCentering();
    *viewCentering = CONFIG_NormalizeControllerViewCentering(*viewCentering);

    MEO_JOYSTICK_WEIGHTED_AIMING.variable = Menu_GetSelectedJoystickAimWeight();
    MEO_JOYSTICK_VIEW_CENTERING.data = viewCentering;
    MEO_JOYSTICK_AIM_ASSIST.data = Menu_GetSelectedJoystickAimAssist();
}

static void Menu_UpdateJoystickAimEntries(void)
{
    ME_JOYSTICK_HORIZONTALAIMSENSITIVITY.flags |= MEF_Hidden;
    ME_JOYSTICK_VERTICALAIMSENSITIVITY.flags |= MEF_Hidden;
    ME_JOYSTICK_LOOKINVERT.flags |= MEF_Hidden;
    MEO_JOYSTICK_RUMBLE.data = Menu_GetSelectedJoystickRumble();

    g_turnAxis = g_lookAxis = -1;

    auto analogAxes        = Menu_GetSelectedJoystickAnalogueAxes();
    auto analogSensitivity = Menu_GetSelectedJoystickAnalogueSensitivity();
    auto analogInvert      = Menu_GetSelectedJoystickAnalogueInvert();

    for (int i=0;i<MAXJOYAXES;i++)
    {
        if (analogAxes[i] == analog_turning)
        {
            MEO_JOYSTICK_HORIZONTALAIMSENSITIVITY.variable = &analogSensitivity[i];
            ME_JOYSTICK_HORIZONTALAIMSENSITIVITY.flags &= ~MEF_Hidden;
            g_turnAxis = i;
            break;
        }
    }

    for (int i=0;i<MAXJOYAXES;i++)
    {
        if (analogAxes[i] == analog_lookingupanddown)
        {
            MEO_JOYSTICK_VERTICALAIMSENSITIVITY.variable = &analogSensitivity[i];
            ME_JOYSTICK_VERTICALAIMSENSITIVITY.flags &= ~MEF_Hidden;
            MEO_JOYSTICK_LOOKINVERT.data = &analogInvert[i];
            ME_JOYSTICK_LOOKINVERT.flags &= ~MEF_Hidden;
            g_lookAxis = i;
            break;
        }
    }
}

static void Menu_PopulateJoystick(void)
{
    auto joystickFunctions = Menu_GetSelectedJoystickFunctions();
    auto joystickDigitalFunctions = Menu_GetSelectedJoystickDigitalFunctions();

    for (int i = 0; i < joystick.numButtons + 4*joystick.numHats + 2*joystick.isGameController; ++i)
    {
        if (i < joystick.numButtons)
        {
            if (i == CONTROLLER_BUTTON_START || !joyHasButton(i))
            {
                ME_JOYSTICKBTNS[i] ={};
                ME_JOYSTICKBTNS[i].flags = MEF_Hidden;
                continue;
            }

            auto const name = joyGetName(1, i);
            Bassert(name != nullptr);

            Bstrncpy(MenuJoystickNames[i], name, MAXJOYBUTTONSTRINGLENGTH);
        }
        else
        {
            if (joystick.numHats && i < joystick.numButtons + 4*joystick.numHats)
            {
                Bsnprintf(MenuJoystickNames[i], MAXJOYBUTTONSTRINGLENGTH, "Hat %d %s", ((i - joystick.numButtons) >> 2),
                          MenuJoystickHatDirections[((i - joystick.numButtons)) % 4]);
            }
            else if (joystick.isGameController)
            {
                auto const name = joyGetName(0, i - joystick.numButtons + 4);
                Bassert(name != nullptr);
                Bstrncpy(MenuJoystickNames[i], name, MAXJOYBUTTONSTRINGLENGTH);
            }
        }

        MEL_JOYSTICKBTNS[i] = &ME_JOYSTICKBTNS[i];
        ME_JOYSTICKBTNS[i] = ME_MOUSEJOYSETUPBTNS_TEMPLATE;
        ME_JOYSTICKBTNS[i].name = MenuJoystickNames[i];
        ME_JOYSTICKBTNS[i].entry = &MEO_JOYSTICKBTNS[i];
        MEO_JOYSTICKBTNS[i] = MEO_MOUSEJOYSETUPBTNS_TEMPLATE;

        if (i < joystick.numButtons + 4*joystick.numHats)
            MEO_JOYSTICKBTNS[i].data = &joystickFunctions[i][0];
        else if (joystick.isGameController)
            MEO_JOYSTICKBTNS[i].data = &joystickDigitalFunctions[i - joystick.numButtons - 4*joystick.numHats + 4][1];
    }

    M_JOYSTICKBTNS.numEntries = joystick.numButtons + 4*joystick.numHats + 2*joystick.isGameController;

    for (int i = 0; i < joystick.numAxes; ++i)
    {
        auto const name = joyGetName(0, i);
        Bassert(name != nullptr);
        ME_JOYSTICKAXES[i] = ME_JOYSTICKAXES_TEMPLATE;
        Bstrncpy(MenuJoystickAxes[i], name, MAXJOYBUTTONSTRINGLENGTH);
        ME_JOYSTICKAXES[i].name = MenuJoystickAxes[i];
        MEL_JOYSTICKAXES[i] = &ME_JOYSTICKAXES[i];
    }
    M_JOYSTICKAXES.numEntries = joystick.numAxes;
}

static int Menu_GetSelectedPlayerSetupPlayer(void)
{
    g_menuPlayerSetupPlayer = clamp<int32_t>(g_menuPlayerSetupPlayer, 0, MAXSPLITSCREENCONTROLLERS - 1);
    return g_menuPlayerSetupPlayer;
}

static int Menu_IsEditingPrimaryPlayerSetup(void)
{
    return Menu_GetSelectedPlayerSetupPlayer() == 0;
}

static int32_t *Menu_GetSelectedPlayerColor(void)
{
    int const playerNum = Menu_GetSelectedPlayerSetupPlayer();
    return playerNum == 0 ? &ud.color : &ud.config.SplitScreenPlayerColor[G_GetSplitScreenPlayerConfigIndex(playerNum)];
}

static int32_t *Menu_GetSelectedPlayerTeam(void)
{
    int const playerNum = Menu_GetSelectedPlayerSetupPlayer();
    return playerNum == 0 ? &ud.team : &ud.config.SplitScreenPlayerTeam[G_GetSplitScreenPlayerConfigIndex(playerNum)];
}

static char *Menu_GetSelectedPlayerName(void)
{
    int const playerNum = Menu_GetSelectedPlayerSetupPlayer();
    return playerNum == 0 ? szPlayerName : ud.config.SplitScreenPlayerName[G_GetSplitScreenPlayerConfigIndex(playerNum)];
}

static int32_t *Menu_GetSelectedPlayerAutoAim(void)
{
    int const playerNum = Menu_GetSelectedPlayerSetupPlayer();
    return playerNum == 0 ? &ud.config.AutoAim : &ud.config.SplitScreenPlayerAutoAim[G_GetSplitScreenPlayerConfigIndex(playerNum)];
}

static int32_t *Menu_GetSelectedPlayerAlwaysRun(void)
{
    int const playerNum = Menu_GetSelectedPlayerSetupPlayer();
    return &ud.config.SplitScreenPlayerAlwaysRun[G_GetSplitScreenPlayerConfigIndex(playerNum)];
}

static int32_t *Menu_GetSelectedPlayerWeaponSwitch(void)
{
    int const playerNum = Menu_GetSelectedPlayerSetupPlayer();
    return playerNum == 0 ? &ud.weaponswitch : &ud.config.SplitScreenPlayerWeaponSwitch[G_GetSplitScreenPlayerConfigIndex(playerNum)];
}

static int32_t Menu_GetEquipPickupOption(int32_t const weaponSwitch)
{
    return (weaponSwitch & 1) ? ((weaponSwitch & 4) ? 2 : 1) : 0;
}

static void Menu_SetSelectedPlayerEquipPickupOption(int32_t const newOption)
{
    int32_t * const weaponSwitch = Menu_GetSelectedPlayerWeaponSwitch();
    *weaponSwitch &= ~(1|4);

    switch (newOption)
    {
        case 2:
            *weaponSwitch |= 4;
            fallthrough__;
        case 1:
            *weaponSwitch |= 1;
            break;
        default:
            break;
    }
}

// A setting changed in the menus is written (eduke32.cfg and settings.cfg, as the exit save does) once
// the menu is closed, or a second after the last change while it stays open: the Xbox app is suspended
// and then terminated, it hardly ever gets to the exit save (G_Shutdown).
static int32_t  m_settingsChanged;
static uint32_t m_settingsChangedTime;

static void Menu_SettingsChanged(void)
{
    m_settingsChanged = 1;
    m_settingsChangedTime = timerGetTicks();
}

// Every frame, from M_DisplayMenus.
static void Menu_SaveChangedSettings(void)
{
    if (!m_settingsChanged)
        return;

    if ((g_player[myconnectindex].ps->gm & MODE_MENU) && timerGetTicks() - m_settingsChangedTime < 1000)
        return;

    m_settingsChanged = 0;
    CONFIG_WriteSetup(2);  // 2: the config stays loaded, the game goes on
}

static void Menu_ApplySelectedPlayerSetup(void)
{
    if (Menu_IsEditingPrimaryPlayerSetup())
    {
        ud.config.AutoAim = clamp(ud.config.AutoAim, 0, 2);
        ud.config.SplitScreenPlayerAutoAim[0] = ud.config.AutoAim;
        ud.auto_run = ud.config.SplitScreenPlayerAlwaysRun[0] != 0;
        Bstrncpyz(ud.config.SplitScreenPlayerName[0], szPlayerName, sizeof(ud.config.SplitScreenPlayerName[0]));
        if ((unsigned)myconnectindex < MAXPLAYERS)
            Bstrncpyz(g_player[myconnectindex].user_name, szPlayerName, sizeof(g_player[myconnectindex].user_name));
        G_UpdatePlayerFromMenu();
        P_SetupMiscInputSettings();
        Menu_SettingsChanged();
        return;
    }

    int const playerNum = Menu_GetSelectedPlayerSetupPlayer();
    if ((unsigned)playerNum >= MAXPLAYERS)
        return;

    if (g_player[playerNum].ps != nullptr)
    {
        auto * const ps = g_player[playerNum].ps;
        int const team = *Menu_GetSelectedPlayerTeam();
        int const color = *Menu_GetSelectedPlayerColor();
        int const palette = (g_gametypeFlags[ud.coop] & GAMETYPE_TDM) ? G_GetTeamPalette(team) : color;

        Bstrncpyz(g_player[playerNum].user_name, Menu_GetSelectedPlayerName(), sizeof(g_player[playerNum].user_name));
        g_player[playerNum].pteam = team;
        ps->team = team;
        ps->palookup = g_player[playerNum].pcolor = palette;

        if (sprite[ps->i].picnum == APLAYER && sprite[ps->i].pal != 1)
            sprite[ps->i].pal = g_player[playerNum].pcolor;

        P_ApplyMiscInputSettings(playerNum);
    }

    Menu_SettingsChanged();
}

static void Menu_UpdatePlayerSetupEntries(void)
{
    int const selectedPlayer = Menu_GetSelectedPlayerSetupPlayer();

    MEO_PLAYER_NAME.variable = Menu_GetSelectedPlayerName();
    MEO_PLAYER_COLOR.data = Menu_GetSelectedPlayerColor();
    MEO_PLAYER_TEAM.data = Menu_GetSelectedPlayerTeam();
    MEO_PLAYER_AUTOAIM.data = Menu_GetSelectedPlayerAutoAim();
    MEO_PLAYER_ALWAYS_RUN.data = Menu_GetSelectedPlayerAlwaysRun();
    ME_PLAYER_NAME.flags &= ~MEF_Hidden;
    MenuEntry_HideOnCondition(&ME_PLAYER_DISCONNECT,
        Menu_IsEditingPrimaryPlayerSetup()
        || (g_player[myconnectindex].ps->gm & MODE_GAME) == 0
        || !G_IsSplitScreenPlayerActive(selectedPlayer));
}

static void Menu_UpdateControlSetupEntries(void)
{
    MEO_CONTROLS_AIM_AUTO.data = Menu_GetSelectedPlayerAutoAim();
}

static char const s_ellipsis[] = "...";

#define MAX_GAMEFUNC_CONFLICTS 8
#define OVERRIDE_MESSAGE_BUFSIZE (MAX_GAMEFUNC_CONFLICTS * (MAXGAMEFUNCLEN + 1) + ARRAY_SIZE(s_ellipsis))

// these values are used for the keybind override verification
static MenuCustom2Col_t* s_savedKeyColumn = nullptr;
static int32_t s_savedScanCode = 0xFF;

static int32_t numConflictingGamefuncs = 0;
static char s_overrideGamefuncMessage[OVERRIDE_MESSAGE_BUFSIZE];
static void Menu_RefreshBoundGamefuncNames(const int32_t sc)
{
    numConflictingGamefuncs = 0;
    s_overrideGamefuncMessage[0] = '\0';
    size_t bytesWritten = 0;
    for (int i = 0; i < M_KEYBOARDKEYS.numEntries && numConflictingGamefuncs <= MAX_GAMEFUNC_CONFLICTS; ++i)
    {
        if (i == M_KEYBOARDKEYS.currentEntry)
            continue;

        MenuEntry_t* entryPtr = M_KEYBOARDKEYS.entrylist[i];
        if (entryPtr == nullptr)
            continue;

        auto iterCol = (MenuCustom2Col_t*) entryPtr->entry;
        if ((*iterCol->column[0] == sc) | (*iterCol->column[1] == sc))
        {
            size_t const bytesRemaining = OVERRIDE_MESSAGE_BUFSIZE - bytesWritten;
            char const * const name = numConflictingGamefuncs < MAX_GAMEFUNC_CONFLICTS
                                    ? M_KEYBOARDKEYS.entrylist[i]->name
                                    : s_ellipsis;
            bytesWritten += Bsnprintf(s_overrideGamefuncMessage + bytesWritten, bytesRemaining, "%s\n", name);
            ++numConflictingGamefuncs;
        }
    }
}

static void Menu_EraseMatchingBinds(const int32_t sc)
{
    char key[2];
    for (int i = 0; i < M_KEYBOARDKEYS.numEntries; i++)
    {
        if (i == M_KEYBOARDKEYS.currentEntry)
            continue;

        MenuEntry_t* entryPtr = M_KEYBOARDKEYS.entrylist[i];
        if (entryPtr == nullptr)
            continue;

        auto iterCol = (MenuCustom2Col_t*) entryPtr->entry;
        if ((*iterCol->column[0] != sc) && (*iterCol->column[1] != sc))
            continue;

        key[0] = ud.config.KeyboardKeys[iterCol->linkIndex][0];
        key[1] = ud.config.KeyboardKeys[iterCol->linkIndex][1];

        if (*iterCol->column[0] == sc) *iterCol->column[0] = 0xFF;
        if (*iterCol->column[1] == sc) *iterCol->column[1] = 0xFF;

        CONFIG_MapKey(iterCol->linkIndex,
            ud.config.KeyboardKeys[iterCol->linkIndex][0], key[0],
            ud.config.KeyboardKeys[iterCol->linkIndex][1], key[1]);
    }
}

static void Menu_SetKeyboardScanCode(MenuCustom2Col_t* columnEntry, const int32_t colidx, const int32_t sc, const bool eraseBinds)
{
    char key[2];
    key[0] = ud.config.KeyboardKeys[columnEntry->linkIndex][0];
    key[1] = ud.config.KeyboardKeys[columnEntry->linkIndex][1];

    if (eraseBinds) Menu_EraseMatchingBinds(sc);
    *columnEntry->column[colidx] = sc;

    CONFIG_MapKey(columnEntry->linkIndex,
                    ud.config.KeyboardKeys[columnEntry->linkIndex][0], key[0],
                    ud.config.KeyboardKeys[columnEntry->linkIndex][1], key[1]);
    Menu_SettingsChanged();
}

/*
This function prepares data after ART and CON have been processed.
It also initializes some data in loops rather than statically at compile time.
*/
void Menu_Init(void)
{
    int32_t i, j, k;
    int32_t const *init_keybind_order = NULL;

    // always prefer custom order, defined by DEF script
    if (keybind_order_custom[0] >= 0)
        init_keybind_order = keybind_order_custom;
    else
    {
        // else, change based on cvar
        if (cvar_kbo_type == 1)
            init_keybind_order = keybind_order_modern;
        else
            init_keybind_order = keybind_order_classic;
    }

    bool do_reorder_keys = (init_keybind_order && init_keybind_order[0] >= 0);

    if (FURY)
    {
        MMF_Top_Skill.pos.x = (320<<15);
        ME_SKILL_TEMPLATE.format = &MEF_LeftMenu;
    }

    // prepare menu fonts
    // check if tilenum is -1 in case it was set in EVENT_SETDEFAULTS
    if ((unsigned)MF_Redfont.tilenum >= MAXTILES) MF_Redfont.tilenum = BIGALPHANUM;
    if ((unsigned)MF_Bluefont.tilenum >= MAXTILES) MF_Bluefont.tilenum = STARTALPHANUM;
    if ((unsigned)MF_Minifont.tilenum >= MAXTILES) MF_Minifont.tilenum = MINIFONT;
    MF_Redfont.emptychar.y = tilesiz[MF_Redfont.tilenum].y<<16;
    MF_Bluefont.emptychar.y = tilesiz[MF_Bluefont.tilenum].y<<16;
    MF_Minifont.emptychar.y = tilesiz[MF_Minifont.tilenum].y<<16;
    if (!minitext_lowercase)
        MF_Minifont.textflags |= TEXT_UPPERCASE;

    // setup screens: the longest map name fits between the arrows, the rows and their cursor beside the picture
    MF_LevelSetupMap = MF_LevelSetupRow = MF_Redfont;
    MF_LevelSetupMap.zoom = 58982;
    MF_LevelSetupRow.zoom = 40960;
    MF_LevelSetupRow.cursorLeftPosition = 12<<16;
    MF_LevelSetupRow.cursorScale = 49152;

    // prepare gamefuncs and keys
    MEOSN_Gamefuncs[0] = MenuGameFuncNone;
    MEOSV_Gamefuncs[0] = -1;

    k = 1;
    for (i = 0; i < NUMGAMEFUNCTIONS; ++i)
    {
        Bstrcpy(MenuGameFuncs[i], gamefunctions[i]);

        for (j = 0; j < MAXGAMEFUNCLEN; ++j)
            if (MenuGameFuncs[i][j] == '_')
                MenuGameFuncs[i][j] = ' ';

        j = (do_reorder_keys) ? init_keybind_order[i] : i;

        if (j >= 0 && gamefunctions[j][0] != '\0')
        {
            MEOSN_Gamefuncs[k] = MenuGameFuncs[j];
            MEOSV_Gamefuncs[k] = j;
            ++k;
        }
    }

    // 4 -- unsorted list
    MEOS_Gamefuncs.features |= (do_reorder_keys) ? 4 : 0;
    MEOS_Gamefuncs.numOptions = k;

    for (i = 1; i < NUMKEYS-1; ++i)
        MEOSN_Keys[i] = g_keyNameTable[i];
    MEOSN_Keys[0] = MenuKeyNone;
    MEOSN_Keys[NUMKEYS-1] = MenuKeyNone;


    // prepare episodes
    k = 0;
    for (i = 0; i < g_volumeCnt; ++i)
    {
        if (g_volumeNames[i][0])
        {
            if (!(g_volumeFlags[i] & EF_HIDEFROMSP))
            {
                MEL_EPISODE[i] = &ME_EPISODE[i];
                ME_EPISODE[i] = ME_EPISODE_TEMPLATE;
                ME_EPISODE[i].name = g_volumeNames[i];
            }

            // if (!(EpisodeFlags[i] & EF_HIDEFROMMP))
            {
                MEOSN_NetEpisodes[k] = g_volumeNames[i];
                MEOSV_NetEpisodes[k] = i;

                k++;
            }
        }

        // prepare levels
        MEOS_NETOPTIONS_LEVEL[i] = MEOS_NETOPTIONS_LEVEL_TEMPLATE;
        for (j = 0; j < MAXLEVELS; ++j)
        {
            MEOSN_NetLevels[i][j] = g_mapInfo[MAXLEVELS*i+j].name;
            if (g_mapInfo[i*MAXLEVELS+j].filename != NULL)
                MEOS_NETOPTIONS_LEVEL[i].numOptions = j+1;
        }
        MEOS_NETOPTIONS_LEVEL[i].optionNames = MEOSN_NetLevels[i];
    }
    Menu_UpdateEpisodeMenu(1);
#if 1 //ifndef EDUKE32_SIMPLE_MENU
    MEOSN_NetEpisodes[k] = MenuUserMap;
    MEOSV_NetEpisodes[k] = MAXVOLUMES;
#else
    M_EPISODE.numEntries = g_volumeCnt;
    k--;
#endif
    MEOS_NETOPTIONS_EPISODE.numOptions = k + 1;
    NetEpisode = MEOSV_NetEpisodes[0];
    MMF_Top_Episode.pos.y = (58 + (3-k)*6)<<16;
    MEO_EPISODE.linkID = Menu_GetPostEpisodeSimpleNewGameMenu();
    MEO_GAMEMODE_SINGLE.linkID = MENU_EPISODE;
    MEO_GAMEMODE_COOPERATIVE.linkID = MENU_PLAYERCOUNT;
    MEO_GAMEMODE_DUKEMATCH.linkID = MENU_DUKEMATCHSETUP;
    M_EPISODE.currentEntry = ud.default_volume;
    M_GAMEMODE.currentEntry = clamp(Menu_GetSelectedSimpleGameMode(), 0, M_GAMEMODE.numEntries - 1);

    // prepare new game custom :O
    if (g_MenuGameplayEntries[0].isValid())
    {
        MEO_MAIN_NEWGAME.linkID = M_NEWVERIFY.linkID = MENU_NEWGAMECUSTOM;

        int l1 = 0;
        for (MenuGameplayEntry const & l1entry : g_MenuGameplayEntries)
        {
            if (!l1entry.isValid())
                break;

            MenuEntry_t & l1_me = ME_NEWGAMECUSTOMENTRIES[l1];
            l1_me = ME_EPISODE_TEMPLATE;
            MenuLink_t & l1_meo = MEO_NEWGAMECUSTOM[l1];
            l1_meo = MEO_NEWGAMECUSTOM_TEMPLATE;
            l1_me.entry = &l1_meo;

            l1_me.name = l1entry.name;
            if (l1entry.flags & MGE_Locked)
                l1_me.flags |= MEF_Disabled;
            if (l1entry.flags & MGE_Hidden)
                l1_me.flags |= MEF_Hidden;

            int l2 = 0;
            for (int i = 0; i < MAXMENUGAMEPLAYENTRIES; i++)
            {
                MenuGameplayEntry const & l2entry  = l1entry.subentries[i];
                if (!l2entry.isValid())
                    break;

                MenuEntry_t & l2_me = ME_NEWGAMECUSTOMSUBENTRIES[l1][l2];
                l2_me = ME_EPISODE_TEMPLATE;
                MenuLink_t & l2_meo = MEO_NEWGAMECUSTOMSUB[l1][l2];
                l2_meo = MEO_NEWGAMECUSTOMSUB_TEMPLATE;
                l2_me.entry = &l2_meo;

                l2_me.name = l2entry.name;
                if (l2entry.flags & MGE_Locked)
                    l2_me.flags |= MEF_Disabled;
                if (l2entry.flags & MGE_Hidden)
                    l2_me.flags |= MEF_Hidden;

                int l3 = 0;
                for (int j = 0; j < MAXMENUGAMEPLAYENTRIES; j++)
                {
                    MenuGameplayEntry const & l3entry  = l2entry.subentries[j];

                    if (!l3entry.isValid())
                        break;

                    MenuEntry_t & l3_me = ME_NEWGAMECUSTOML3ENTRIES[l1][l2][l3];
                    l3_me = ME_EPISODE_TEMPLATE;
                    MenuLink_t & l3_meo = MEO_NEWGAMECUSTOML3[l1][l2][l3];
                    l3_meo = MEO_NEWGAMECUSTOML3_TEMPLATE;
                    l3_me.entry = &l3_meo;

                    l3_me.name = l3entry.name;
                    if (l3entry.flags & MGE_Locked)
                        l3_me.flags |= MEF_Disabled;
                    if (l3entry.flags & MGE_Hidden)
                        l3_me.flags |= MEF_Hidden;

                    if (l3entry.flags & MGE_UserContent)
                        l3_meo.linkID = MENU_USERMAP;

                    ++l3;
                }
                if (l2entry.flags & MGE_UserContent)
                    l2_meo.linkID = MENU_USERMAP;
                else if (l3 == 0)
                    l2_meo.linkID = MENU_SKILL;

                ++l2;
            }

            if (l1entry.flags & MGE_UserContent)
                l1_meo.linkID = MENU_USERMAP;
            else if (l2 == 0)
                l1_meo.linkID = MENU_SKILL;

            ++l1;
        }
    }

    // prepare skills
    for (i = 0; i < g_maxDefinedSkill; ++i)
    {
        MEL_SKILL[i] = &ME_SKILL[i];
        ME_SKILL[i] = ME_SKILL_TEMPLATE;

        if (g_skillNames[i][0])
        {
            ME_SKILL[i].name = g_skillNames[i];
            MEOSN_NetSkills[i] = g_skillNames[i];
        }
        else
        {
            ME_SKILL[i].name = s_Undefined;
            MEOSN_NetSkills[i] = s_Undefined;
            ME_SKILL[i].flags |= MEF_Hidden;
        }
    }
    M_SKILL.numEntries = g_maxDefinedSkill;
    MEOS_NETOPTIONS_MONSTERS.numOptions = g_maxDefinedSkill + 1;
    MEOSN_NetSkills[g_maxDefinedSkill] = MenuSkillNone;
    MMF_Top_Skill.pos.y = (58 + (4 - g_maxDefinedSkill)*6)<<16;

    // If no skills defined, skill menu will be skipped and default skill is used.
    if (!g_maxDefinedSkill)
        M_SKILL.currentEntry = ud.default_skill;
    else
    {
        // Otherwise, check if the default skill is out of range or undefined.
        k = min(MAXSKILLS - 1, ud.default_skill);
        if (g_skillNames[k][0])
            M_SKILL.currentEntry = k;
        else
        {
            for (i = 0; i < MAXSKILLS; ++i)
                if (g_skillNames[i][0])
                {
                    M_SKILL.currentEntry = i;
                    break;
                }
        }

        Menu_AdjustForCurrentEntryAssignmentBlind(&M_SKILL);
    }

    // prepare multiplayer gametypes
    k = -1;
    for (i = 0; i < MAXGAMETYPES; ++i)
        if (g_gametypeNames[i][0])
        {
            MEOSN_NetGametypes[i] = g_gametypeNames[i];
            k = i;
        }
    ++k;
    MEOS_NETOPTIONS_GAMETYPE.numOptions = k;
    if (NAM_WW2GI)
        ME_NETOPTIONS_MONSTERS.name = "Enemies";

    // prepare cheats
    for (i = 0; i < NUMCHEATFUNCS; ++i)
        MEL_CHEATS[i+1] = &ME_CheatCodes[i];

    // prepare text chat macros
    for (i = 0; i < MAXRIDECULE; ++i)
    {
        MEL_MACROS[i] = &ME_MACROS[i];
        ME_MACROS[i] = ME_MACROS_TEMPLATE;
        ME_MACROS[i].entry = &MEO_MACROS[i];
        MEO_MACROS[i] = MEO_MACROS_TEMPLATE;

        MEO_MACROS[i].variable = ud.ridecule[i];
    }

    // prepare input
    for (i = 0; i < NUMGAMEFUNCTIONS; ++i)
    {
        if (MenuGameFuncs[i][0] == '\0')
        {
            MEL_KEYBOARDSETUPFUNCS[i] = NULL;
            continue;
        }

        MEL_KEYBOARDSETUPFUNCS[i] = &ME_KEYBOARDSETUPFUNCS[i];
        ME_KEYBOARDSETUPFUNCS[i] = ME_KEYBOARDSETUPFUNCS_TEMPLATE;
        ME_KEYBOARDSETUPFUNCS[i].name = MenuGameFuncs[i];
        ME_KEYBOARDSETUPFUNCS[i].entry = &MEO_KEYBOARDSETUPFUNCS[i];
        MEO_KEYBOARDSETUPFUNCS[i] = MEO_KEYBOARDSETUPFUNCS_TEMPLATE;
        MEO_KEYBOARDSETUPFUNCS[i].column[0] = &ud.config.KeyboardKeys[i][0];
        MEO_KEYBOARDSETUPFUNCS[i].column[1] = &ud.config.KeyboardKeys[i][1];
        MEO_KEYBOARDSETUPFUNCS[i].linkIndex = i;
    }

    //reorder entries if defined
    if (do_reorder_keys)
    {
        MenuEntry_t* tempkeyboardfuncs[NUMGAMEFUNCTIONS];
        for (i = 0; i < NUMGAMEFUNCTIONS; ++i)
        {
            if (init_keybind_order[i] >= 0)
                tempkeyboardfuncs[i] = MEL_KEYBOARDSETUPFUNCS[init_keybind_order[i]];
            else
                tempkeyboardfuncs[i] = NULL;
        }
        Bmemcpy(MEL_KEYBOARDSETUPFUNCS, tempkeyboardfuncs, NUMGAMEFUNCTIONS * sizeof(MenuEntry_t*));
    }

    M_KEYBOARDKEYS.numEntries = NUMGAMEFUNCTIONS;
    for (i = 0; i < ARRAY_SSIZE(MenuMouseData); ++i)
    {
        auto &mb = MenuMouseData[i];
        MEL_MOUSESETUPBTNS[i] = &ME_MOUSESETUPBTNS[i];
        ME_MOUSESETUPBTNS[i] = ME_MOUSEJOYSETUPBTNS_TEMPLATE;
        ME_MOUSESETUPBTNS[i].name = mb.name;
        ME_MOUSESETUPBTNS[i].entry = &MEO_MOUSESETUPBTNS[i];
        MEO_MOUSESETUPBTNS[i] = MEO_MOUSEJOYSETUPBTNS_TEMPLATE;
        MEO_MOUSESETUPBTNS[i].data = &ud.config.MouseFunctions[mb.buttonIndex][mb.doubleClick];
    }

    Menu_PopulateJoystick();

    // prepare sound setup
#ifndef EDUKE32_STANDALONE
    if (WW2GI)
        ME_SOUND_DUKETALK.name = "GI talk:";
    else if (NAM)
        ME_SOUND_DUKETALK.name = "Grunt talk:";
    else if (FURY)
    {
        ME_SOUND_DUKETALK.name = "Silent protagonist:";
        MEO_SOUND_DUKETALK.options = &MEOS_YesNo;
    }
#endif

    if (FURY)
    {
        g_textstat &= ~RS_TOPLEFT;
        MF_Redfont.textflags |= TEXT_VARHEIGHT;
        MF_Bluefont.textflags |= TEXT_VARHEIGHT;

        MF_Redfont.between.x = 2<<16;
        MF_Redfont.cursorScale = 32768;
        MF_Redfont.zoom = 12288;
        MF_Redfont.ypadding = 10<<16;
        MF_Bluefont.zoom = 16384;

        ME_Space2_Redfont.entry = &MEO_Space4;
        ME_Space4_Redfont.entry = &MEO_Space8;
        ME_Space6_Redfont.entry = &MEO_Space12;
        ME_Space8_Redfont.entry = &MEO_Space16;

        // hack; should swap out pointers
        MF_Minifont = MF_Bluefont;

        MMF_Top_Main.pos.x = 40<<16;
        MMF_Top_Main.pos.y = 130<<16;
        MMF_Top_Main.bottomcutoff = 190<<16;
        M_OPTIONS.format = &MMF_Top_Main;

        MEF_MainMenu.width = MEF_OptionsMenu.width = -(160<<16);
        MEF_MainMenu.marginBottom = 7<<16;

        M_OPTIONS.title = NoTitle;

        SELECTDIR_z = 16384;
    }

    // prepare shareware
    if (VOLUMEONE)
    {
        // blue out episodes beyond the first
        for (i = 1; i < g_volumeCnt; ++i)
        {
            if (MEL_EPISODE[i])
            {
                ME_EPISODE[i].entry = &MEO_EPISODE_SHAREWARE;
                ME_EPISODE[i].flags |= MEF_LookDisabled;
            }
        }
        M_EPISODE.numEntries = g_volumeCnt; // remove User Map (and spacer)
        MEOS_NETOPTIONS_EPISODE.numOptions = 1;
        MenuEntry_DisableOnCondition(&ME_NETOPTIONS_EPISODE, 1);
    }

    // prepare pre-Atomic
    if (!VOLUMEALL || !PLUTOPAK)
    {
        // prepare credits
        M_CREDITS.title = M_CREDITS2.title = M_CREDITS3.title = s_Credits;
    }

    MenuEntry_HideOnCondition(&ME_MAIN_HELP, G_GetLogoFlags() & LOGO_NOHELP);
#ifndef EDUKE32_RETAIL_MENU
    MenuEntry_HideOnCondition(&ME_MAIN_CREDITS, G_GetLogoFlags() & LOGO_NOCREDITS);
#endif
}

static void Menu_Run(Menu_t *cm, vec2_t origin);


static void Menu_BlackRectangle(int32_t x, int32_t y, int32_t width, int32_t height, int32_t orientation);

static void Menu_PopulateVideoSetup()
{
    vec2_t res = { xres, yres };
    static int displayindex;

    if (displayindex != newdisplayindex)
    {
        videoResetMode();
        videoGetModes(newdisplayindex);
        displayindex = newdisplayindex;

        //if (newresolution != -1)
        //    res = { resolution[0].xdim, resolution[0].ydim };

        if (displayindex != r_displayindex)
            newresolution = 0;
        else
            newresolution = -1;
    }

    Bmemset(resolution, 0, sizeof(resolution));
    MEOS_VIDEOSETUP_RESOLUTION.numOptions = 0;

    // prepare video setup
    for (int i = 0; i < validmodecnt; ++i)
    {
        int j;

        for (j = 0; j < MEOS_VIDEOSETUP_RESOLUTION.numOptions; ++j)
        {
            if (validmode[i].xdim == resolution[j].xdim && validmode[i].ydim == resolution[j].ydim)
            {
                resolution[j].flags |= validmode[i].fs ? RES_FS : RES_WIN;
                Bsnprintf(resolution[j].name, MAXRESOLUTIONSTRINGLENGTH, "%d x %d%s", resolution[j].xdim, resolution[j].ydim, (resolution[j].flags & RES_FS) ? "" : "Win");
                MEOSN_VIDEOSETUP_RESOLUTION[j] = resolution[j].name;
                if (validmode[i].bpp > resolution[j].bppmax)
                    resolution[j].bppmax = validmode[i].bpp;
                break;
            }
        }

        if (j == MEOS_VIDEOSETUP_RESOLUTION.numOptions) // no match found
        {
            resolution[j].xdim = validmode[i].xdim;
            resolution[j].ydim = validmode[i].ydim;
            resolution[j].bppmax = validmode[i].bpp;
            resolution[j].flags = validmode[i].fs ? RES_FS : RES_WIN;
            Bsnprintf(resolution[j].name, MAXRESOLUTIONSTRINGLENGTH, "%d x %d%s", resolution[j].xdim, resolution[j].ydim, (resolution[j].flags & RES_FS) ? "" : "Win");
            MEOSN_VIDEOSETUP_RESOLUTION[j] = resolution[j].name;
            ++MEOS_VIDEOSETUP_RESOLUTION.numOptions;
        }
    }

    if (newresolution == -1)
    {
        newresolution = 0;

        for (int i = 0; i < MAXVALIDMODES; ++i)
        {
            if (resolution[i].xdim == res.x && resolution[i].ydim == res.y)
            {
                newresolution = i;
                break;
            }
        }
    }

    const int32_t nr = newresolution;

    if (newfullscreen && !(resolution[nr].flags & RES_FS))
        newfullscreen = 0;

    // don't allow setting fullscreen mode if it's not supported by the resolution
    MenuEntry_DisableOnCondition(&ME_VIDEOSETUP_FULLSCREEN, !(resolution[nr].flags & RES_FS));

    MEOS_VIDEOSETUP_DISPLAY.numOptions = 0;

    // prepare video setup

    static char* displayNames[ARRAY_SIZE(MEOSN_VIDEOSETUP_DISPLAY)] = {};
    for (int i = 0; i < g_numdisplays; ++i)
    {
        if (displayNames[i] == nullptr)
            displayNames[i] = (char *)Xmalloc(32);
        Bsnprintf(displayNames[i], 32, "%d:%s", i, videoGetDisplayName(i));
        MEOSN_VIDEOSETUP_DISPLAY[i] = displayNames[i];
        ++MEOS_VIDEOSETUP_DISPLAY.numOptions;
    }

    int const rendermode = videoGetRenderMode();

    MenuEntry_DisableOnCondition(&ME_VIDEOSETUP_APPLY,
        (xres == resolution[nr].xdim && yres == resolution[nr].ydim &&
            rendermode == newrendermode && fullscreen == newfullscreen
            && vsync == newvsync && r_borderless == newborderless && r_maxfps == newmaxfps && r_displayindex == newdisplayindex
            )
        || (newrendermode != REND_CLASSIC && resolution[nr].bppmax <= 8));
    MenuEntry_DisableOnCondition(&ME_VIDEOSETUP_BORDERLESS, newfullscreen);

#ifdef USE_OPENGL
    auto const forbidClassic = (g_gameType & GAMEFLAG_NOCLASSIC) && rendermode != REND_CLASSIC;
#ifdef POLYMER
    auto const forbidPolymer = (g_gameType & GAMEFLAG_NOPOLYMER) && rendermode != REND_POLYMER;
    auto const forbidNeither = !(g_gameType & (GAMEFLAG_NOCLASSIC|GAMEFLAG_NOPOLYMER));
    auto const forbidBoth = forbidClassic && forbidPolymer;
    MenuEntry_HideOnCondition(&ME_VIDEOSETUP_RENDERER_ALL, forbidClassic || forbidPolymer);
    MenuEntry_HideOnCondition(&ME_VIDEOSETUP_RENDERER_NOCLASSIC, !forbidClassic || forbidNeither || forbidBoth);
    MenuEntry_HideOnCondition(&ME_VIDEOSETUP_RENDERER_NOPOLYMER, !forbidPolymer || forbidNeither || forbidBoth);
#else
    MenuEntry_HideOnCondition(&ME_VIDEOSETUP_RENDERER_ALL, forbidClassic);
#endif
#endif
}

static void Menu_PopulateLanguages()
{
    int j, localeCount = 0;
    const char ** locales = localeGetKeys(localeCount);
    for (j = 0; j < localeCount; j++)
        MEOSN_DISPLAYSETUP_LANGUAGE[j] = locales[j];
    MEOS_DISPLAYSETUP_LANGUAGE.numOptions = localeCount;

    if (newlanguage == -1)
    {
        const char * curKey = localeGetCurrent();
        for (j = 0; j < localeCount; j++)
        {
            if (curKey == locales[j])
            {
                newlanguage = j;
                break;
            }
        }
    }

    localeSetCurrent(locales[newlanguage]);
    MenuEntry_HideOnCondition(&ME_DISPLAYSETUP_LANGUAGE, localeCount <= 1);

    Xfree(locales);
}

/*
At present, no true difference is planned between Menu_Pre() and Menu_PreDraw().
They are separate for purposes of organization.
*/

static void Menu_Pre(MenuID_t cm)
{
    int32_t i;
    auto ps = g_player[myconnectindex].ps;

    switch (cm)
    {
    case MENU_MAIN_INGAME:
        MEF_MainMenu.marginBottom = 2<<16;
        MenuEntry_DisableOnCondition(&ME_MAIN_SAVEGAME, ud.recstat == 2 || g_dukeMatchMode || g_survivalMode);
        MenuEntry_DisableOnCondition(&ME_MAIN_QUITTOTITLE, g_netServer || numplayers > 1);
        MenuEntry_HideOnCondition(&ME_MAIN_LEVELS, !Menu_CanUseReplayLevels() || g_survivalMode);
        MEO_MAIN_QUITTOTITLE.linkID = g_survivalMode ? MENU_QUITTOTITLE : MENU_NULL;  // Survival asks first
        fallthrough__;
    case MENU_MAIN:
        if (cm == MENU_MAIN)
            MEF_MainMenu.marginBottom = 4<<16;

    {
        bool const splitScreenMultiplayer = G_HaveSplitScreen() || G_GetConfiguredSplitScreenPlayerCount() > 1;
        bool const realMultiplayer = g_netServer || g_netClient || (ud.multimode > 1 && !g_fakeMultiMode && !splitScreenMultiplayer && !g_dukeMatchMode);

        if (realMultiplayer && ud.recstat != 2)
        {
            ME_MAIN_NEWGAME.entry = &MEO_MAIN_NEWGAME_NETWORK;
            ME_MAIN_NEWGAME_INGAME.entry = &MEO_MAIN_NEWGAME_NETWORK;
        }
        else
        {
            ME_MAIN_NEWGAME.entry = &MEO_MAIN_NEWGAME;
            ME_MAIN_NEWGAME_INGAME.entry = &MEO_MAIN_NEWGAME_INGAME;
        }
        break;
    }

    case MENU_GAMESETUP:
#ifdef SPLITSCREEN_DESKTOP_WIN32
        Menu_UpdateSplitScreenUpdateCheck();
        ME_GAMESETUP_INSTALLUPDATE.name = g_updateDownloadThread != nullptr
            ? "Downloading..."
            : (g_updateInstallAvailable == UPDATE_INSTALL_REINSTALL_LATEST ? "Reinstall Latest" : "Install Update");
        MenuEntry_HideOnCondition(&ME_GAMESETUP_INSTALLUPDATE, g_updateInstallAvailable == UPDATE_INSTALL_NONE);
        MenuEntry_DisableOnCondition(&ME_GAMESETUP_INSTALLUPDATE, g_updateDownloadThread != nullptr);
#endif
        MEO_GAMESETUP_DEMOREC.options = (ps->gm&MODE_GAME) ? &MEOS_DemoRec : &MEOS_OffOn;
        MenuEntry_DisableOnCondition(&ME_GAMESETUP_DEMOREC, (ps->gm&MODE_GAME) && ud.m_recstat != 1);
        break;

    case MENU_DISPLAYSETUP:
        Menu_PopulateLanguages();
        MenuEntry_HideOnCondition(&ME_DISPLAYSETUP_VOXELS, !g_haveVoxels);
#ifdef USE_OPENGL
        MenuEntry_HideOnCondition(&ME_DISPLAYSETUP_UPSCALING, videoGetRenderMode() > REND_CLASSIC);
#ifndef EDUKE32_STANDALONE
        MenuEntry_HideOnCondition(&ME_DISPLAYSETUP_RENDERER, videoGetRenderMode() < REND_POLYMOST);
#endif
#ifdef TEXFILTER_MENU_OPTIONS
        MEO_DISPLAYSETUP_TEXFILTER.options->optionNames = MEOSN_DISPLAYSETUP_TEXFILTER[0];
#endif
#endif

        MEO_SCREENSETUP_SCREENSIZE.steps = !(ud.statusbarflags & STATUSBAR_NONONE) +
                                           !(ud.statusbarflags & STATUSBAR_NOMODERN) +
                                           !(ud.statusbarflags & STATUSBAR_NOMINI) * (ud.statusbarrange + 1) +
                                           !(ud.statusbarflags & STATUSBAR_NOOVERLAY) +
                                           !(ud.statusbarflags & STATUSBAR_NOFULL) +
                                           !(ud.statusbarflags & STATUSBAR_NOSHRINK) * 14;
        MEO_SCREENSETUP_SCREENSIZE.max = MEO_SCREENSETUP_SCREENSIZE.steps - 1;
        if (MEO_SCREENSETUP_SCREENSIZE.steps <= 2 && !(ud.statusbarflags & STATUSBAR_NONONE))
        {
            ME_SCREENSETUP_SCREENSIZE.entry = &MEO_SCREENSETUP_SCREENSIZE_TWO;
            ME_SCREENSETUP_SCREENSIZE.type = Option;
        }
        else
        {
            ME_SCREENSETUP_SCREENSIZE.entry = &MEO_SCREENSETUP_SCREENSIZE;
            ME_SCREENSETUP_SCREENSIZE.type = RangeInt32;
        }
        MenuEntry_HideOnCondition(&ME_SCREENSETUP_SCREENSIZE, (MEO_SCREENSETUP_SCREENSIZE.steps < 2));

        vpsize = !(ud.statusbarflags & STATUSBAR_NONONE) +
                 (ud.screen_size >= 4 && !(ud.statusbarflags & STATUSBAR_NOMODERN)) +
                 (ud.screen_size >= 4 && ud.althud == 0 && !(ud.statusbarflags & STATUSBAR_NOMINI)) * (ud.statusbarcustom + 1) +
                 (ud.screen_size >= 8 && !(ud.statusbarflags & STATUSBAR_NOOVERLAY)) +
                 (ud.screen_size >= 8 && ud.statusbarmode == 0 && !(ud.statusbarflags & STATUSBAR_NOFULL)) +
                 (ud.screen_size > 8 && !(ud.statusbarflags & STATUSBAR_NOSHRINK)) * ((ud.screen_size - 8) >> 2)
                 -1;

        break;

    case MENU_RENDERER:
#ifdef USE_OPENGL
        if (videoGetRenderMode() != REND_CLASSIC)
        {
#ifdef POLYMER
            MenuEntry_HideOnCondition(&ME_RENDERERSETUP_POLYMER, videoGetRenderMode() != REND_POLYMER);
            MenuEntry_HideOnCondition(&ME_POLYMER_LIGHTPASSES, !pr_lighting);
            MenuEntry_HideOnCondition(&ME_POLYMER_SHADOWCOUNT, !pr_shadows);
            MenuEntry_HideOnCondition(&ME_POLYMER_SHADOWDETAIL, !pr_shadows);
#endif
#ifndef EDUKE32_STANDALONE
#ifdef TEXFILTER_MENU_OPTIONS
            MenuEntry_HideOnCondition(&ME_RENDERERSETUP_ANISOTROPY, !gltexfiltermode);

            for (i = (int32_t) ARRAY_SIZE(MEOSV_DISPLAYSETUP_ANISOTROPY) - 1; i >= 0; --i)
            {
                if (MEOSV_DISPLAYSETUP_ANISOTROPY[i] <= glinfo.maxanisotropy)
                {
                    MEOS_DISPLAYSETUP_ANISOTROPY.numOptions = i + 1;
                    break;
                }
            }
#endif
#endif
        }

        MenuEntry_HideOnCondition(&ME_RENDERERSETUP_TEXQUALITY, !usehightile);
        MenuEntry_HideOnCondition(&ME_RENDERERSETUP_PRECACHE, !usehightile);
# ifndef EDUKE32_GLES
        MenuEntry_HideOnCondition(&ME_RENDERERSETUP_TEXCACHE, !(glusetexcompr && usehightile));
# endif
//# ifdef USE_GLEXT
//        MenuEntry_HideOnCondition(&ME_RENDERERSETUP_DETAILTEX, !usehightile);
//        MenuEntry_HideOnCondition(&ME_RENDERERSETUP_GLOWTEX, !usehightile);
//# endif
#endif
        break;

#ifdef POLYMER
    case MENU_POLYMER:
        if (videoGetRenderMode() == REND_POLYMER)
        {
            MenuEntry_HideOnCondition(&ME_POLYMER_LIGHTPASSES, !pr_lighting);
            MenuEntry_HideOnCondition(&ME_POLYMER_SHADOWCOUNT, !pr_shadows);
            MenuEntry_HideOnCondition(&ME_POLYMER_SHADOWDETAIL, !pr_shadows);

            for (i = (int32_t) ARRAY_SIZE(MEOSN_POLYMER_SHADOWDETAIL) - 1; i >= 0; --i)
            {
                if ((128 << i) <= glinfo.maxTextureSize)
                {
                    MEOS_POLYMER_SHADOWDETAIL.numOptions = i + 1;
                    break;
                }
            }
        }

        break;
#endif

    case MENU_VIDEOSETUP:
    {
        Menu_PopulateVideoSetup();
        break;
    }

    case MENU_SOUND:
    case MENU_SOUND_INGAME:
    case MENU_SOUND_DEVSETUP:
        MenuEntry_DisableOnCondition(&ME_SOUND_VOLUME_MASTER, !ud.config.SoundToggle);
        MenuEntry_DisableOnCondition(&ME_SOUND_VOLUME_FX, !ud.config.SoundToggle);
        MenuEntry_DisableOnCondition(&ME_SOUND_VOLUME_MUSIC, !ud.config.MusicToggle);
        MenuEntry_DisableOnCondition(&ME_SOUND_DUKETALK, !ud.config.SoundToggle);
        MenuEntry_DisableOnCondition(&ME_SOUND_VOLUME_VOICE, !ud.config.SoundToggle);
        MenuEntry_DisableOnCondition(&ME_SOUND_SAMPLINGRATE, !ud.config.SoundToggle && !ud.config.MusicToggle);
#ifndef EDUKE32_RETAIL_MENU
        MenuEntry_DisableOnCondition(&ME_SOUND_MIDIDRIVER, !ud.config.MusicToggle);
        MenuEntry_DisableOnCondition(&ME_SOUND_NUMVOICES, !ud.config.SoundToggle);
#ifdef __linux__
        MenuEntry_DisableOnCondition(&ME_SOUND_ALSADEVICE, !ud.config.MusicToggle);
        MenuEntry_HideOnCondition(&ME_SOUND_ALSADEVICE, musicdevice != ASS_ALSA);
#endif
        MenuEntry_DisableOnCondition(&ME_SOUND_OPL3STEREO, !ud.config.MusicToggle);
        MenuEntry_DisableOnCondition(&ME_SOUND_OPL3AMP, !ud.config.MusicToggle);
        MenuEntry_DisableOnCondition(&ME_SOUND_SF2, !ud.config.MusicToggle);
#ifdef FORMAT_UPGRADE_ELIGIBLE
        MenuEntry_DisableOnCondition(&ME_SOUND_EXTMUSIC, !ud.config.MusicToggle);
#endif
        MenuEntry_HideOnCondition(&ME_SOUND_OPL3STEREO, musicdevice != ASS_OPL3);
        MenuEntry_HideOnCondition(&ME_SOUND_OPL3AMP, musicdevice != ASS_OPL3);
        MenuEntry_HideOnCondition(&ME_SOUND_SF2, musicdevice != ASS_SF2);
#endif
        MenuEntry_DisableOnCondition(&ME_SOUND_RESTART, soundrate == ud.config.MixRate &&
                                                        soundvoices == ud.config.NumVoices &&
                                                        musicdevice == ud.config.MusicDevice &&
                                                        opl3stereo == AL_Stereo &&
#ifdef FORMAT_UPGRADE_ELIGIBLE
                                                        extmusic == g_maybeUpgradeMusic &&
#endif
                                                        !Bstrcmp(sf2bankfile, SF2_BankFile)
#ifdef __linux__
                                                        && alsadevices.size() > 0
                                                        && alsadevices[alsadevice].clntid == ALSA_ClientID
                                                        && alsadevices[alsadevice].portid == ALSA_PortID
#endif
);
        break;

    case MENU_SAVESETUP:
        MenuEntry_DisableOnCondition(&ME_SAVESETUP_MAXAUTOSAVES, !ud.autosavedeletion);
#ifdef EDUKE32_STANDALONE
        MenuEntry_DisableOnCondition(&ME_SAVESETUP_RESETSTATS, !communityapiEnabled());
#endif
        break;

    case MENU_JOYSTICKSETUP:
        MenuEntry_DisableOnCondition(&ME_JOYSTICK_HORIZONTALAIMSENSITIVITY, !CONTROL_JoyPresent);
        MenuEntry_DisableOnCondition(&ME_JOYSTICK_VERTICALAIMSENSITIVITY, !CONTROL_JoyPresent);
        MenuEntry_DisableOnCondition(&ME_JOYSTICK_RUMBLE, !CONTROL_JoyPresent);
        MenuEntry_DisableOnCondition(&ME_JOYSTICK_LOOKINVERT, !CONTROL_JoyPresent);
        MenuEntry_DisableOnCondition(&ME_JOYSTICK_ADV, !CONTROL_JoyPresent);
        MenuEntry_DisableOnCondition(&ME_JOYSTICK_DEFAULTS, !joystick.isGameController);
        break;

    case MENU_CONTROLS:
        Menu_UpdateControlSetupEntries();
        break;

    case MENU_PLAYER:
        Menu_UpdatePlayerSetupEntries();
        break;

    case MENU_JOYSTICKADV:
        Menu_UpdateJoystickAdvancedEntries();
        MenuEntry_DisableOnCondition(&ME_JOYSTICK_EDITBUTTONS, !CONTROL_JoyPresent || (joystick.numButtons == 0 && joystick.numHats == 0));
        MenuEntry_DisableOnCondition(&ME_JOYSTICK_EDITAXES, !CONTROL_JoyPresent || joystick.numAxes == 0);
        MenuEntry_DisableOnCondition(&ME_JOYSTICK_AIM_ASSIST, !CONFIG_NormalizeControllerViewCentering(*Menu_GetSelectedJoystickViewCentering()));
        break;
    case MENU_JOYSTICKAXES:
        MenuEntry_HideOnCondition(&ME_JOYSTICKAXIS_TRIGGERFUNCTION, !joystick.isGameController || M_JOYSTICKAXES.currentEntry < 4);
        MenuEntry_HideOnCondition(&ME_JOYSTICKAXIS_ANALOG, joystick.isGameController && M_JOYSTICKAXES.currentEntry >= 4);
        MenuEntry_HideOnCondition(&ME_JOYSTICKAXIS_INVERT, joystick.isGameController && M_JOYSTICKAXES.currentEntry >= 4);
        MenuEntry_HideOnCondition(&ME_JOYSTICKAXIS_SATU, joystick.isGameController && M_JOYSTICKAXES.currentEntry >= 4);
        MenuEntry_HideOnCondition(&ME_JOYSTICKAXIS_DIGITALPOSITIVE, joystick.isGameController && M_JOYSTICKAXES.currentEntry >= 4);
        MenuEntry_HideOnCondition(&ME_JOYSTICKAXIS_DIGITALNEGATIVE, joystick.isGameController && M_JOYSTICKAXES.currentEntry >= 4);
        break;

#ifndef EDUKE32_RETAIL_MENU
    case MENU_MOUSESETUP:
        MenuEntry_DisableOnCondition(&ME_MOUSESETUP_MOUSEAIMING, ud.mouseaiming);
        break;
#endif
    case MENU_NETOPTIONS:
        if (MEOSV_NetEpisodes[MEO_NETOPTIONS_EPISODE.currentOption] == MAXVOLUMES)
            MEL_NETOPTIONS[2] = &ME_NETOPTIONS_USERMAP;
        else
        {
            MEL_NETOPTIONS[2] = &ME_NETOPTIONS_LEVEL;
            MEO_NETOPTIONS_LEVEL.options = &MEOS_NETOPTIONS_LEVEL[MEOSV_NetEpisodes[MEO_NETOPTIONS_EPISODE.currentOption]];
        }
        if (!(g_gametypeFlags[ud.m_coop] & GAMETYPE_MARKEROPTION))
        {
            ME_NETOPTIONS_MARKERS.type = Dummy;
            ME_NETOPTIONS_MARKERS.flags |= MEF_Disabled;
        }
        else
        {
            ME_NETOPTIONS_MARKERS.type = Option;
            ME_NETOPTIONS_MARKERS.flags &= ~MEF_Disabled;
        }
        MEL_NETOPTIONS[5] = (g_gametypeFlags[ud.m_coop] & (GAMETYPE_PLAYERSFRIENDLY|GAMETYPE_TDM)) ? &ME_NETOPTIONS_FRFIRE : &ME_NETOPTIONS_MAPEXITS;
        break;

    case MENU_OPTIONS:
        MenuEntry_DisableOnCondition(&ME_OPTIONS_PLAYERSETUP, ud.recstat == 1);
        break;

    case MENU_COLCORR:
    case MENU_COLCORR_INGAME:
        MenuEntry_HideOnCondition(&ME_COLCORR_CONTRAST, !gammabrightness || nogl);
        MenuEntry_HideOnCondition(&ME_COLCORR_SATURATION, !gammabrightness || nogl);
        break;

    case MENU_CHEATS:
    case MENU_CHEATENTRY:
    case MENU_CHEAT_WARP:
    case MENU_CHEAT_SKILL:
    {
        const int32_t menucheatsdisabled = numplayers != 1 || !(g_player[myconnectindex].ps->gm & MODE_GAME);

        // refresh display names of quote cheats
        if (!DUKEBETA)
        {
            ME_CheatCodes[CHEATFUNC_QUOTEBETA].name = apStrings[QUOTE_CHEAT_BETA];
            if (!NAM)
                ME_CheatCodes[CHEATFUNC_QUOTETODD].name = apStrings[QUOTE_CHEAT_TODD];
            ME_CheatCodes[CHEATFUNC_QUOTEALLEN].name = apStrings[QUOTE_CHEAT_ALLEN];
        }

        for (i = 0; i < NUMCHEATFUNCS; i++)
        {
            uint32_t cheatmask = cl_cheatmask & (1<<i);

            // KEEPINSYNC: NAM_WW2GI_CHEATS
            if (NAM_WW2GI)
            {
                switch (i)
                {
                case CHEATFUNC_CASHMAN:
                case CHEATFUNC_GIVEALLITEMS:
                case CHEATFUNC_QUOTEBETA:
                case CHEATFUNC_MONSTERS:
                case CHEATFUNC_QUOTEALLEN:
                case CHEATFUNC_GIVEKEYS:
                    cheatmask = 0;
                    break;
                }
            }
            if (WW2GI)
            {
                switch (i)
                {
                case CHEATFUNC_HYPER:
                    cheatmask = 0;
                    break;
                }
            }

            MenuEntry_t & entry = ME_CheatCodes[i];

            // only show cheats that have been typed in before and are not undefined
            MenuEntry_HideOnCondition(&entry, !cheatmask || CheatStrings[CheatFunctionIDs[i]][0] == '\0');

            // disable outside of a single-player game
            MenuEntry_DisableOnCondition(&entry, menucheatsdisabled);
        }

        MenuEntry_DisableOnCondition(&ME_ENTERCHEAT, (cl_cheatmask == UINT32_MAX));

        break;
    }

    case MENU_EPISODE:
    {
        bool const showUserMap = Menu_GetPendingSimpleGameMode() != 2;
        Menu_UpdateEpisodeMenu(showUserMap);
        break;
    }

    case MENU_LEVELSELECT:
        break;

    case MENU_DUKEMATCHSETUP:
        MenuEntry_HideOnCondition(&ME_DUKEMATCHSETUP_TIME, ud.config.DukeMatchType != DM_TYPE_TIMELIMIT);
        MenuEntry_HideOnCondition(&ME_DUKEMATCHSETUP_FRAGS, ud.config.DukeMatchType != DM_TYPE_FRAGLIMIT);
        MenuEntry_HideOnCondition(&ME_DUKEMATCHSETUP_LIVES, ud.config.DukeMatchType != DM_TYPE_SURVIVOR);
        Menu_PlaceLevelSetupRows(&M_DUKEMATCHSETUP, &ME_DUKEMATCHSETUP_MAP, &ME_DUKEMATCHSETUP_START);
        break;

    case MENU_SURVIVALSETUP:
        Menu_PlaceLevelSetupRows(&M_SURVIVALSETUP, &ME_SURVIVALSETUP_MAP, &ME_SURVIVALSETUP_START);
        break;

    case MENU_SKILL:
        break;

    case MENU_NEWGAMECUSTOM:
        ud.m_newgamecustom = M_NEWGAMECUSTOM.currentEntry;
        break;

    case MENU_NEWGAMECUSTOMSUB:
        ud.m_newgamecustomsub = M_NEWGAMECUSTOMSUB.currentEntry;
        break;

    case MENU_NEWGAMECUSTOML3:
        ud.m_newgamecustoml3 = M_NEWGAMECUSTOML3.currentEntry;
        break;

    default:
        break;
    }
}


static void Menu_PreDrawBackground(MenuID_t cm, const vec2_t origin)
{
    switch (cm)
    {
    case MENU_MAIN:
        if ((g_player[myconnectindex].ps->gm & MODE_GAME) == 0)
            Menu_DrawBackground(origin);
        break;

    case MENU_CREDITS:
    case MENU_CREDITS2:
    case MENU_CREDITS3:
        if (!VOLUMEALL || !PLUTOPAK)
            Menu_DrawBackground(origin);
        else
            rotatesprite_fs(origin.x + (MENU_MARGIN_CENTER<<16), origin.y + (100<<16), 65536L,0,2504+cm-MENU_CREDITS,0,0,10+64);
        break;

    case MENU_LOAD:
    case MENU_SAVE:
    case MENU_LEVELREPLAY:
    case MENU_DUKEMATCHSETUP:
    case MENU_SURVIVALSETUP:
        if (FURY)
            break;
        fallthrough__;
    case MENU_CREDITS4:
    case MENU_CREDITS5:
        Menu_DrawBackground(origin);
        break;

    case MENU_STORY:
        rotatesprite_fs(origin.x + (MENU_MARGIN_CENTER<<16), origin.y + (100<<16), 65536L,0,TEXTSTORY,0,0,10+64);
        break;

    case MENU_F1HELP:
#ifdef SPLITSCREEN_MOD_HACKS
        Menu_DrawBackground(origin);
#else
        rotatesprite_fs(origin.x + (MENU_MARGIN_CENTER<<16), origin.y + (100<<16), 65536L,0,F1HELP,0,0,10+64);
#endif
        break;
    }
}


static void Menu_DrawVerifyPrompt(int32_t x, int32_t y, const char * text, int numlines = 1)
{
    mgametextcenter(x, y + (90<<16), text);
#ifndef EDUKE32_ANDROID_MENU
    char const * inputs = CONTROL_LastSeenInput == LastSeenInput::Joystick
        ? "Press (A) to accept, (B) to return."
        : "(Y/N)";
    mgametextcenter(x, y + (90<<16) + MF_Bluefont.get_yline() * numlines, inputs);
#endif
}

static char const *Menu_GetSkillNameForAddon(int32_t addonNum, int32_t skillIndex);

static void msaveloadtext(const vec2_t& origin, int level, int volume, int skill, const char *boardfn, int16_t /*health*/, int32_t levelsCompleted,
                          int32_t secrets, int32_t maxSecrets, int32_t addonNum)
{
    int const xoffset  = 22;
    int const xoffset2 = FURY ? 56 : 72;
    int yoffset = 150 + SAVELOAD_LAYOUT_YSHIFT + ((!!FURY)<<1);
    int const boxHeight = 42 - ((!!FURY)<<1);

    char const *name = g_mapInfo[(volume * MAXLEVELS) + level].name;
    char const *vname = g_volumeNames[volume];

    // The names of another add-on's levels are not loaded.
    if (addonNum != g_addonNum)
    {
        name = nullptr;
        vname = ME_EPISODE_BASEGAME.name;
        for (auto const &addon : Menu_AddonEpisodes)
            if (addon.addonNum == addonNum)
                vname = addon.name;
    }

    Menu_BlackRectangle(origin.x + ((xoffset-2)<<16), origin.y + ((yoffset-2)<<16), 178<<16, boxHeight<<16, 1);

    if (vname)
    {
        mminitext(origin.x + (xoffset << 16), origin.y + (yoffset << 16), "Episode:", MF_Minifont.pal_deselected_right);
        mminitext(origin.x + (xoffset2 << 16), origin.y + (yoffset << 16), localeLookup(vname), MF_Minifont.pal_selected_right);
        yoffset += 8;
    }

    if (volume == 0 && level == 7)
    {
        mminitext(origin.x + (xoffset << 16), origin.y + (yoffset << 16), "User map:", MF_Minifont.pal_deselected_right);
        // I'm sorry
        if (boardfn[0] == '/') boardfn++;
        mminitext(origin.x + (xoffset2 << 16), origin.y + (yoffset << 16), boardfn, MF_Minifont.pal_selected_right);
        yoffset += 8;
    }
    else if (name)
    {
        mminitext(origin.x + (xoffset << 16), origin.y + (yoffset << 16), "Level:", MF_Minifont.pal_deselected_right);
        mminitext(origin.x + (xoffset2 << 16), origin.y + (yoffset << 16), localeLookup(name), MF_Minifont.pal_selected_right);
        yoffset += 8;
    }

    if (skill > 0)
    {
        mminitext(origin.x + (xoffset << 16), origin.y + (yoffset << 16), "Difficulty:", MF_Minifont.pal_deselected_right);
        mminitext(origin.x + (xoffset2 << 16), origin.y + (yoffset << 16), localeLookup(addonNum == g_addonNum ? g_skillNames[skill-1] : Menu_GetSkillNameForAddon(addonNum, skill-1)),
                  MF_Minifont.pal_selected_right);
        yoffset += 8;
    }

    mminitext(origin.x + (xoffset << 16), origin.y + (yoffset << 16), "Levels completed:", MF_Minifont.pal_deselected_right);
    if (levelsCompleted >= 0)
        Bsprintf(tempbuf, "%d", levelsCompleted);
    else
        Bsprintf(tempbuf, "--");
    mminitext(origin.x + ((FURY ? 88 : 96) << 16), origin.y + (yoffset << 16), tempbuf, MF_Minifont.pal_selected_right);
    yoffset += 8;

    if (secrets >= 0)
    {
        mminitext(origin.x + (xoffset << 16), origin.y + (yoffset << 16), "Secrets:", MF_Minifont.pal_deselected_right);
        if (maxSecrets >= 0)
            Bsprintf(tempbuf, "%d/%d", secrets, maxSecrets);
        else
            Bsprintf(tempbuf, "%d", secrets);
        mminitext(origin.x + (xoffset2 << 16), origin.y + (yoffset << 16), tempbuf, MF_Minifont.pal_selected_right);
    }
}

#ifdef SPLITSCREEN_MOD_HACKS
static void Menu_DrawSplitScreenHelp(const vec2_t origin)
{
    Menu_BlackRectangle(origin.x + (12<<16), origin.y + (24<<16), 296<<16, 156<<16, 1|32);

    mgametextcenter(origin.x, origin.y + (30<<16), "SPLIT-SCREEN CONTROLS");

    creditsminitext(origin.x + (84<<16), origin.y + (48<<16), "CONTROLLER", 12);
    creditsminitext(origin.x + (236<<16), origin.y + (48<<16), "KEYBOARD / MOUSE", 12);

    static char const * controller[] =
    {
        "LS        MOVE / STRAFE",
        "RS        LOOK / AIM",
        "LT        SLOW AIM / RUN",
        "RT        FIRE",
        "A / B     JUMP / CROUCH",
        "X / Y     OPEN / QUICK KICK",
        "LB / RB   PREV / NEXT WEAPON",
        "DPAD      INVENTORY / ITEMS",
        "BACK      MAP",
        "START     PAUSE MENU",
        "RS CLICK  CENTER VIEW",
    };

    static char const * keyboard[] =
    {
        "WASD      MOVE / STRAFE",
        "MOUSE     LOOK / AIM",
        "SHIFT     RUN",
        "LMB       FIRE",
        "SPACE     JUMP",
        "CTRL / C  CROUCH / TOGGLE",
        "E / Q     OPEN / QUICK KICK",
        "1-0       WEAPONS",
        "[ ] ENTER INVENTORY",
        "TAB       MAP",
        "F6 / F9   SAVE / LOAD",
    };

    for (int i = 0; i < ARRAY_SSIZE(controller); ++i)
    {
        int const y = 60 + i * 7;
        mminitext(origin.x + (22<<16), origin.y + (y<<16), controller[i], 8);
        mminitext(origin.x + (172<<16), origin.y + (y<<16), keyboard[i], 8);
    }

    creditsminitext(origin.x + (160<<16), origin.y + (156<<16), "IN-GAME: PRESS START ON AN EXTRA CONTROLLER TO JOIN", 12);
    creditsminitext(origin.x + (160<<16), origin.y + (166<<16), "UPDATES: GAME SETUP > CHECK UPDATES", 12);
}
#endif

// What is being played, in one or two short lines, for the pause menus.
void Menu_GetPauseModeLabel(char * const line1, char * const line2, int32_t const size)
{
    line1[0] = line2[0] = '\0';

    if (g_survivalMode)
    {
        Bsnprintf(line1, size, "%s - %s", localeLookup("Survival"), localeLookup(Survival_ResultDifficulty()));
        return;
    }

    if (g_dukeMatchMode)
    {
        Bsnprintf(line1, size, "%s - %s", localeLookup("Duke Match"), localeLookup(MEOSN_DUKEMATCHSETUP_TYPE[clamp(g_dukeMatchOptions.type, 0, 3)]));
        if (DukeMatch_BotCount() > 0)
            Bsnprintf(line2, size, "%s - %s", localeLookup("Bot Skill"), localeLookup(MEOSN_LEVELSETUP_SKILL[clamp(g_dukeMatchOptions.botSkill, 0, 3)]));
        return;
    }

    // A campaign never respawns items. One started from the command line has coop 0 too.
    if (ud.coop != 1 && ud.respawn_items)
    {
        Bsnprintf(line1, size, "%s", localeLookup("Duke Match"));
        return;
    }

    char const * const mode = localeLookup(ud.multimode > 1 || G_HaveSplitScreen() ? "Cooperative" : "Single Player");
    int32_t const skill = ud.player_skill - 1;

    if ((unsigned)skill < MAXSKILLS && g_skillNames[skill][0])
        Bsnprintf(line1, size, "%s - %s", mode, localeLookup(g_skillNames[skill]));
    else
        Bsnprintf(line1, size, "%s", mode);
}

// At the screen's top left, above the logo.
static void Menu_DrawPauseModeLabel(void)
{
    char lines[2][64];
    Menu_GetPauseModeLabel(lines[0], lines[1], sizeof(lines[0]));

    int32_t const zoom = 26214;
    for (int32_t i = 0; i < 2 && lines[i][0]; ++i)
        G_ScreenText(MF_Redfont.tilenum, 5<<16, (4<<16) + i * (15<<15), zoom, 0, 0, lines[i], 0, MF_Redfont.pal, 2|8|16|RS_ALIGN_L|ROTATESPRITE_FULL16, 0,
                     MF_Redfont.emptychar.x, MF_Redfont.emptychar.y, MF_Redfont.between.x, MF_Redfont.between.y,
                     MF_Redfont.textflags, 0, 0, xdim-1, ydim-1);
}

static void Menu_PreDraw(MenuID_t cm, MenuEntry_t* entry, const vec2_t origin)
{
    int32_t i, j, l = 0;

    switch (cm)
    {
    case MENU_MAIN_INGAME:
        if (!FURY)
            Menu_DrawPauseModeLabel();
        l += 4;
        fallthrough__;
    case MENU_MAIN:
        if ((G_GetLogoFlags() & LOGO_NOGAMETITLE) == 0)
        {
            rotatesprite_fs(origin.x + (MENU_MARGIN_CENTER<<16), origin.y + ((28+l)<<16), 65536L,0,INGAMEDUKETHREEDEE,0,0,10);
            if (PLUTOPAK)   // JBF 20030804
            {
                int32_t const logoTile = PLUTOPAKSPRITE + 2;
                int32_t const logoZoom = tilesiz[logoTile].x > 0 ? divscale16(95, tilesiz[logoTile].x) : 65536L;
                rotatesprite_fs(origin.x + ((MENU_MARGIN_CENTER+100)<<16), origin.y + (36<<16), logoZoom,0,logoTile,(sintable[(timer120()<<4)&2047]>>11),0,2+8);
            }
        }
        break;

    case MENU_PLAYER:
    {
        int const color = *Menu_GetSelectedPlayerColor();
        int const team = *Menu_GetSelectedPlayerTeam();
        rotatesprite_fs(origin.x + (260<<16), origin.y + ((24+(tilesiz[APLAYER].y>>1))<<16), 49152L,0,1441-((((4-(timer120()>>4)))&3)*5),0,entry == &ME_PLAYER_TEAM ? G_GetTeamPalette(team) : color,10);
        break;
    }

    case MENU_MACROS:
        mgametextcenter(origin.x, origin.y + (144<<16), "Activate in-game with Shift-F#");
        break;

#ifdef SPLITSCREEN_DESKTOP_WIN32
    case MENU_GAMESETUP:
        Menu_UpdateSplitScreenUpdateCheck();
        if (g_updateStatus[0] != '\0')
            creditsminitext(origin.x + (160<<16), origin.y + (136<<16), g_updateStatus, MF_Minifont.pal_selected);
        else
        {
            char const * const version = (SPLITSCREEN_MOD_VERSION[0] == 'v' || SPLITSCREEN_MOD_VERSION[0] == 'V')
                ? SPLITSCREEN_MOD_VERSION + 1
                : SPLITSCREEN_MOD_VERSION;
            Bsprintf(tempbuf, "Version %s build %d", version, SPLITSCREEN_MOD_BUILD);
            creditsminitext(origin.x + (160<<16), origin.y + (136<<16), tempbuf, MF_Minifont.pal_selected);
        }
        break;
#endif

    case MENU_LEVELREPLAY:
    {
        vec2_t detailOrigin = origin;
        detailOrigin.y -= 5<<16;
        Menu_DrawReplayLevelDetails(detailOrigin);
        break;
    }

    case MENU_DUKEMATCHSETUP:
        Menu_DrawLevelSetup(origin, ud.config.DukeMatchMap);
        break;

    case MENU_SURVIVALSETUP:
        Menu_DrawLevelSetup(origin, ud.config.SurvivalMap);
        break;

#ifndef EDUKE32_STANDALONE
    case MENU_COLCORR:
    case MENU_COLCORR_INGAME:
    {
        if (FURY)
            break;

        // center panel
        rotatesprite_fs(origin.x + (120<<16), origin.y + (32<<16), 16384, 0, 3290, 0, 0, 2|8|16);
        int32_t const statusTile = sbartile();
        rotatesprite_fs(origin.x + (160<<16) - (tilesiz[statusTile].x<<13), origin.y + (82<<16) - (tilesiz[statusTile].y<<14), 16384, 0, statusTile, 0, 0, 2|8|16);

        // left panel
        rotatesprite_fs(origin.x + (40<<16), origin.y + (32<<16), 16384, 0, BONUSSCREEN, 0, 0, 2|8|16);

        // right panel
        rotatesprite_fs(origin.x + (200<<16), origin.y + (32<<16), 16384, 0, LOADSCREEN, 0, 0, 2|8|16);
        break;
    }
#endif

    case MENU_NETSETUP:
    case MENU_NETHOST:
        mminitext(origin.x + (90<<16), origin.y + (90<<16), "Game Type", MF_Minifont.pal_deselected);
        mminitext(origin.x + (90<<16), origin.y + ((90+8)<<16), "Episode", MF_Minifont.pal_deselected);
        mminitext(origin.x + (90<<16), origin.y + ((90+8+8)<<16), "Level", MF_Minifont.pal_deselected);
        mminitext(origin.x + (90<<16), origin.y + ((90+8+8+8)<<16), ME_NETOPTIONS_MONSTERS.name, MF_Minifont.pal_deselected);
        if (ud.m_coop == 0)
            mminitext(origin.x + (90<<16), origin.y + ((90+8+8+8+8)<<16), "Markers", MF_Minifont.pal_deselected);
        else if (ud.m_coop == 1)
            mminitext(origin.x + (90<<16), origin.y + ((90+8+8+8+8)<<16), "Friendly Fire", MF_Minifont.pal_deselected);
        mminitext(origin.x + (90<<16), origin.y + ((90+8+8+8+8+8)<<16), "User Map", MF_Minifont.pal_deselected);

        mminitext(origin.x + ((90+60)<<16), origin.y + (90<<16), g_gametypeNames[ud.m_coop], MF_Minifont.pal_deselected_right);

        mminitext(origin.x + ((90+60)<<16), origin.y + ((90+8)<<16), g_volumeNames[ud.m_volume_number], MF_Minifont.pal_deselected_right);
        mminitext(origin.x + ((90+60)<<16), origin.y + ((90+8+8)<<16), g_mapInfo[MAXLEVELS*ud.m_volume_number+ud.m_level_number].name, MF_Minifont.pal_deselected_right);
        if (ud.m_monsters_off == 0 || ud.m_player_skill > 0)
            mminitext(origin.x + ((90+60)<<16), origin.y + ((90+8+8+8)<<16), g_skillNames[ud.m_player_skill], MF_Minifont.pal_deselected_right);
        else mminitext(origin.x + ((90+60)<<16), origin.y + ((90+8+8+8)<<16), "None", MF_Minifont.pal_deselected_right);
        if (ud.m_coop == 0)
        {
            if (ud.m_marker) mminitext(origin.x + ((90+60)<<16), origin.y + ((90+8+8+8+8)<<16), "On", MF_Minifont.pal_deselected_right);
            else mminitext(origin.x + ((90+60)<<16), origin.y + ((90+8+8+8+8)<<16), "Off", MF_Minifont.pal_deselected_right);
        }
        else if (ud.m_coop == 1)
        {
            if (ud.m_ffire) mminitext(origin.x + ((90+60)<<16), origin.y + ((90+8+8+8+8)<<16), "On", MF_Minifont.pal_deselected_right);
            else mminitext(origin.x + ((90+60)<<16), origin.y + ((90+8+8+8+8)<<16), "Off", MF_Minifont.pal_deselected_right);
        }
        break;

#if 0
    case MENU_VIDEOSETUP:
        if (entry == &ME_VIDEOSETUP_VSYNC && *MEO_VIDEOSETUP_VSYNC.data)
            mgametextcenter(origin.x, origin.y + (175<<16), "Try VSync in your graphics driver's\n"
                                                            "control panel before this option.");
        break;
#endif

    case MENU_RESETPLAYER:
        videoFadeToBlack(1);
        Bsprintf(tempbuf, "Load last game:\n\"%s\"", g_quickload->name);
        Menu_DrawVerifyPrompt(origin.x, origin.y, tempbuf, 2);
        break;

    case MENU_LOAD:
    {
#if 0
        for (i = 0; i <= 108; i += 12)
            rotatesprite_fs(origin.x + ((160+64+91-64)<<16), origin.y + ((i+56)<<16), 65536L,0,TEXTBOX,24,0,10);
#endif
        Menu_BlackRectangle(origin.x + (198<<16), origin.y + ((47+SAVELOAD_LAYOUT_YSHIFT)<<16),
                            102<<16, (135-SAVELOAD_LAYOUT_YSHIFT)<<16, 1);
        Menu_BlackRectangle(origin.x + (180<<16), origin.y + ((47+SAVELOAD_LAYOUT_YSHIFT)<<16),
                            18<<16, (135-SAVELOAD_LAYOUT_YSHIFT)<<16, 1);

        rotatesprite_fs(origin.x + (22<<16), origin.y + ((97+SAVELOAD_LAYOUT_YSHIFT)<<16), 65536L,0,WINDOWBORDER2,24,0,10);
        rotatesprite_fs(origin.x + (180<<16), origin.y + ((97+SAVELOAD_LAYOUT_YSHIFT)<<16), 65536L,1024,WINDOWBORDER2,24,0,10);
        rotatesprite_fs(origin.x + (99<<16), origin.y + ((50+SAVELOAD_LAYOUT_YSHIFT)<<16), 65536L,512,WINDOWBORDER1,24,0,10);
        rotatesprite_fs(origin.x + (103<<16), origin.y + ((144+SAVELOAD_LAYOUT_YSHIFT)<<16), 65536L,1024+512,WINDOWBORDER1,24,0,10);

        if (M_LOAD.currentEntry >= (int32_t)g_nummenusaves)
        {
            menutext_centeralign(origin.x + (101<<16), origin.y + ((97+SAVELOAD_LAYOUT_YSHIFT)<<16), "Empty");
            break;
        }

        menusave_t & msv = g_menusaves[M_LOAD.currentEntry];

        if (msv.brief.isValid())
        {
            if (waloff[TILE_LOADSHOT])
                rotatesprite_fs(origin.x + (101<<16), origin.y + ((97+SAVELOAD_LAYOUT_YSHIFT)<<16),
                                65536>>1,512,TILE_LOADSHOT, msv.isOldVer?16:-32, 0,4+10+64);

            if (msv.isOldVer)
            {
                mgametextcenterat(origin.x + (101<<16), origin.y + ((64+SAVELOAD_LAYOUT_YSHIFT)<<16),
                    msv.brief.isExt ? "Previous Version,\nCheckpoint Available" : "Incompatible Save\n");

#ifndef EDUKE32_RETAIL_MENU
                Bsprintf(tempbuf,"Need: %d.%d.%d.%u %d-bit, %s", savehead.majorver, savehead.minorver,
                         savehead.bytever, savehead.userbytever, 8*savehead.getPtrSize(), savehead.scriptname);
                mminitext(origin.x + (23<<16), origin.y + ((124+SAVELOAD_LAYOUT_YSHIFT)<<16), tempbuf, MF_Minifont.pal_selected);
                Bsprintf(tempbuf,"Have: %d.%d.%d.%u %d-bit, %s", SV_MAJOR_VER, SV_MINOR_VER, BYTEVERSION,
                         ud.userbytever, (int32_t)(8*sizeof(intptr_t)), g_scriptFileName);
                mminitext(origin.x + (23<<16), origin.y + ((132+SAVELOAD_LAYOUT_YSHIFT)<<16), tempbuf, MF_Minifont.pal_selected);
#endif

                if (msv.isUnreadable)
                    break;
            }

            if (msv.isOldVer && !msv.brief.isExt)
                break;

            int32_t secrets = -1;
            int32_t maxSecrets = -1;
            int32_t levelsCompleted = -1;
            G_ReadSaveDetailsMetadata(msv.brief.path, &secrets, &maxSecrets, &levelsCompleted);

            msaveloadtext(origin, savehead.levnum, savehead.volnum, savehead.skill,
                          savehead.boardfn, savehead.health, levelsCompleted, secrets, maxSecrets, saveheadAddon);
        }
        break;
    }

    case MENU_SAVE:
    {
#if 0
        for (i = 0; i <= 108; i += 12)
            rotatesprite_fs(origin.x + ((160+64+91-64)<<16), origin.y + ((i+56)<<16), 65536L,0,TEXTBOX,24,0,10);
#endif
        Menu_BlackRectangle(origin.x + (198<<16), origin.y + ((47+SAVELOAD_LAYOUT_YSHIFT)<<16),
                            102<<16, (135-SAVELOAD_LAYOUT_YSHIFT)<<16, 1);
        Menu_BlackRectangle(origin.x + (180<<16), origin.y + ((47+SAVELOAD_LAYOUT_YSHIFT)<<16),
                            18<<16, (135-SAVELOAD_LAYOUT_YSHIFT)<<16, 1);

        rotatesprite_fs(origin.x + (22<<16), origin.y + ((97+SAVELOAD_LAYOUT_YSHIFT)<<16), 65536L,0,WINDOWBORDER2,24,0,10);
        rotatesprite_fs(origin.x + (180<<16), origin.y + ((97+SAVELOAD_LAYOUT_YSHIFT)<<16), 65536L,1024,WINDOWBORDER2,24,0,10);
        rotatesprite_fs(origin.x + (99<<16), origin.y + ((50+SAVELOAD_LAYOUT_YSHIFT)<<16), 65536L,512,WINDOWBORDER1,24,0,10);
        rotatesprite_fs(origin.x + (103<<16), origin.y + ((144+SAVELOAD_LAYOUT_YSHIFT)<<16), 65536L,1024+512,WINDOWBORDER1,24,0,10);

        j = 0;
        for (int k = 0; k < g_nummenusaves+1; ++k)
            if (((MenuString_t*)M_SAVE.entrylist[k]->entry)->editfield)
                j |= 1;

        if (j)
            rotatesprite_fs(origin.x + (101<<16), origin.y + ((97+SAVELOAD_LAYOUT_YSHIFT)<<16),
                            65536L>>1,512,TILE_SAVESHOT,-32,0,4+10+64);
        else if (0 < M_SAVE.currentEntry && M_SAVE.currentEntry <= (int32_t)g_nummenusaves)
        {
            menusave_t & msv = g_menusaves[M_SAVE.currentEntry-1];

            if (msv.brief.isValid())
            {
                if (waloff[TILE_LOADSHOT])
                    rotatesprite_fs(origin.x + (101<<16), origin.y + ((97+SAVELOAD_LAYOUT_YSHIFT)<<16),
                                    65536>>1,512,TILE_LOADSHOT, msv.isOldVer?16:-32, 0,4+10+64);

                if (msv.isOldVer)
                {
                    mgametextcenterat(origin.x + (101<<16), origin.y + ((50+SAVELOAD_LAYOUT_YSHIFT)<<16),
                        msv.brief.isExt ? "Previous Version,\nSequence Point Available" : "Previous Version,\nUnable to Load");

#ifndef EDUKE32_RETAIL_MENU
                    Bsprintf(tempbuf,"Saved: %d.%d.%d.%u %d-bit", savehead.majorver, savehead.minorver,
                             savehead.bytever, savehead.userbytever, 8*savehead.getPtrSize());
                    mgametext(origin.x + (25<<16), origin.y + ((124+SAVELOAD_LAYOUT_YSHIFT)<<16), tempbuf);
                    Bsprintf(tempbuf,"Our: %d.%d.%d.%u %d-bit", SV_MAJOR_VER, SV_MINOR_VER, BYTEVERSION,
                             ud.userbytever, (int32_t)(8*sizeof(intptr_t)));
                    mgametext(origin.x + ((25+16)<<16), origin.y + ((134+SAVELOAD_LAYOUT_YSHIFT)<<16), tempbuf);
#endif
                }
            }
        }
        else
            menutext_centeralign(origin.x + (101<<16), origin.y + ((97+SAVELOAD_LAYOUT_YSHIFT)<<16), "New");

        int32_t const secrets = M_GetReplayCampaignTotalSecrets();
        int32_t const levelsCompleted = M_GetReplayCampaignLevelsCompleted();

        msaveloadtext(origin, ud.level_number, ud.volume_number, ud.player_skill,
                              currentboardfilename, sprite[g_player[myconnectindex].ps->i].extra, levelsCompleted, secrets, -1, g_addonNum);
        break;
    }

#ifdef EDUKE32_ANDROID_MENU
    case MENU_SKILL:
    {
        static const char *s[] = { "EASY - Few enemies, and lots of stuff.", "MEDIUM - Normal difficulty.", "HARD - For experienced players.", "EXPERTS - Lots of enemies, plus they respawn!" };
        if (M_SKILL.currentEntry < ARRAY_SSIZE(s))
            mgametextcenter(origin.x, origin.y + (168<<16), s[M_SKILL.currentEntry]);
    }
        break;
#endif

    case MENU_SAVECLEANVERIFY:
        videoFadeToBlack(1);

        if (g_oldSaveCnt)
        {
            Bsprintf(tempbuf, "Delete %d obsolete saves?\nThis action cannot be undone.", g_oldSaveCnt);
            Menu_DrawVerifyPrompt(origin.x, origin.y, tempbuf, 2);
        }
        else
            mgametextcenter(origin.x, origin.y + (90<<16), "No obsolete saves found!");

        break;

    case MENU_RESETSTATSVERIFY:
        videoFadeToBlack(1);

        if (communityapiEnabled())
        {
            Bsprintf(tempbuf, "Delete %s stats and achievement data?\nThis action cannot be undone!", communityApiGetPlatformName());
            Menu_DrawVerifyPrompt(origin.x, origin.y, tempbuf, 2);
        }
        else
            mgametextcenter(origin.x, origin.y + (90<<16), "No data found!");

        break;

    case MENU_LOADVERIFY:
    {
        videoFadeToBlack(1);
        menusave_t & msv = g_menusaves[M_LOAD.currentEntry];
        if (msv.isOldVer && msv.brief.isExt)
        {
            Bsprintf(tempbuf, "Resume game from sequence point:\n\"%s\"", msv.brief.name);
            Menu_DrawVerifyPrompt(origin.x, origin.y, tempbuf, 2);
        }
        else if (msv.isOldVer)
        {
#if 1
            mgametextcenter(origin.x, origin.y + (90<<16), "You're not supposed to be here.");
#else
            Bsprintf(tempbuf, "Start new game:\n%s / %s"
            , g_mapInfo[(ud.volume_number*MAXLEVELS) + ud.level_number].name, g_skillNames[ud.player_skill-1]);
            Menu_DrawVerifyPrompt(origin.x, origin.y, tempbuf, 2);
#endif
        }
        else if (msv.isOldScriptVer)
        {
            Bsprintf(tempbuf, "This save was created with a different version of " APPNAME "\n"
                              "and may not be fully compatible with this version of the game.\n\n"
                              "Load game:\n\"%s\"", msv.brief.name);
            Menu_DrawVerifyPrompt(origin.x, origin.y, tempbuf, 6);
        }
        else
        {
            Bsprintf(tempbuf, "Load game:\n\"%s\"", msv.brief.name);
            Menu_DrawVerifyPrompt(origin.x, origin.y, tempbuf, 2);
        }
        break;
    }

    case MENU_SAVEVERIFY:
        videoFadeToBlack(1);
        Menu_DrawVerifyPrompt(origin.x, origin.y, M_SAVE.currentEntry == 0 ? "Save current game as new file?" : "Overwrite previous saved game?");
        break;

    case MENU_LOADDELVERIFY:
    case MENU_SAVEDELVERIFY:
    {
        videoFadeToBlack(1);
        menusave_t & msv = cm == MENU_LOADDELVERIFY ? g_menusaves[M_LOAD.currentEntry] : g_menusaves[M_SAVE.currentEntry-1];
        Bsprintf(tempbuf, "Delete saved game:\n\"%s\"?", msv.brief.name);
        Menu_DrawVerifyPrompt(origin.x, origin.y, tempbuf, 2);
        break;
    }

    case MENU_NEWVERIFY:
        videoFadeToBlack(1);
        Menu_DrawVerifyPrompt(origin.x, origin.y, "Abort this game?");
        break;

    case MENU_LEVELREPLAYVERIFY:
        videoFadeToBlack(1);
        Menu_DrawVerifyPrompt(origin.x, origin.y, "Go to this level?\nCurrent progress will be lost.", 2);
        break;

    case MENU_COLCORRRESETVERIFY:
        videoFadeToBlack(1);
        Menu_DrawVerifyPrompt(origin.x, origin.y, "Reset color correction to defaults?");
        break;
    case MENU_KEYSRESETVERIFY:
        videoFadeToBlack(1);
        Menu_DrawVerifyPrompt(origin.x, origin.y, "Reset keys to defaults?");
        break;
    case MENU_KEYSCLASSICVERIFY:
        videoFadeToBlack(1);
        Menu_DrawVerifyPrompt(origin.x, origin.y, "Reset keys to classic defaults?");
        break;
    case MENU_JOYDEFAULTVERIFY:
        videoFadeToBlack(1);
        Menu_DrawVerifyPrompt(origin.x, origin.y, "Reset controller settings to default?");
        break;
    case MENU_KEYOVERRIDEVERIFY:
        videoFadeToBlack(1);
        if (s_overrideGamefuncMessage[0])
        {
            Bsnprintf(tempbuf, ARRAY_SIZE(tempbuf), "Key already assigned to:\n\n%s\nClear existing binds?", s_overrideGamefuncMessage);
            Menu_DrawVerifyPrompt(origin.x, origin.y - (4<<16) - (numConflictingGamefuncs * (3<<16)), tempbuf, numConflictingGamefuncs + 4);
        }
        break;

    case MENU_QUIT:
    case MENU_QUIT_INGAME:
        videoFadeToBlack(1);
        Menu_DrawVerifyPrompt(origin.x, origin.y, "Are you sure you want to quit?");
        break;

    case MENU_QUITTOTITLE:
        videoFadeToBlack(1);
        Menu_DrawVerifyPrompt(origin.x, origin.y, g_survivalMode ? "End game and return to Survival options?" : "End game and return to title screen?");
        break;

    case MENU_NETWAITMASTER:
        G_DrawFrags();
        mgametextcenter(origin.x, origin.y + (50<<16), "Waiting for master\n"
                                                       "to select level");
        break;

    case MENU_NETWAITVOTES:
        G_DrawFrags();
        mgametextcenter(origin.x, origin.y + (90<<16), "Waiting for votes");
        break;

#ifndef EDUKE32_STANDALONE
    case MENU_BUYDUKE:
        mgametextcenter(origin.x, origin.y + (33<<16), "You are playing the shareware\n"
                                                       "version of Duke Nukem 3D.  While\n"
                                                       "this version is really cool, you\n"
                                                       "are missing over 75% of the total\n"
                                                       "game, along with other great extras\n"
                                                       "which you'll get when you order\n"
                                                       "the complete version and get\n"
                                                       "the final three episodes.");

        mgametextcenter(origin.x, origin.y + ((148+16)<<16), "Press any key or button...");
        break;
#endif
    case MENU_ADDONMESSAGE:
        mgametextcenter(origin.x, origin.y + (72<<16), g_addonEpisodeMessage);
        mgametextcenter(origin.x, origin.y + ((148+16)<<16), "Press any key or button...");
        break;

    case MENU_F1HELP:
#ifdef SPLITSCREEN_MOD_HACKS
        Menu_DrawSplitScreenHelp(origin);
#endif
        break;

    case MENU_CREDITS:
    case MENU_CREDITS2:
    case MENU_CREDITS3:
#ifndef EDUKE32_STANDALONE
        if (!VOLUMEALL || !PLUTOPAK)
        {
            int32_t m;
            switch (cm)
            {
            case MENU_CREDITS:
                m = origin.x + (20<<16);
                l = origin.y + (33<<16);

                shadowminitext(m, l, "Original Concept", 12); l += 7<<16;
                shadowminitext(m, l, "Todd Replogle and Allen H. Blum III", 12); l += 7<<16;
                l += 3<<16;
                shadowminitext(m, l, "Produced & Directed By", 12); l += 7<<16;
                shadowminitext(m, l, "Greg Malone", 12); l += 7<<16;
                l += 3<<16;
                shadowminitext(m, l, "Executive Producer", 12); l += 7<<16;
                shadowminitext(m, l, "George Broussard", 12); l += 7<<16;
                l += 3<<16;
                shadowminitext(m, l, "BUILD Engine", 12); l += 7<<16;
                shadowminitext(m, l, "Ken Silverman", 12); l += 7<<16;
                l += 3<<16;
                shadowminitext(m, l, "Game Programming", 12); l += 7<<16;
                shadowminitext(m, l, "Todd Replogle", 12); l += 7<<16;
                l += 3<<16;
                shadowminitext(m, l, "3D Engine/Tools/Net", 12); l += 7<<16;
                shadowminitext(m, l, "Ken Silverman", 12); l += 7<<16;
                l += 3<<16;
                shadowminitext(m, l, "Network Layer/Setup Program", 12); l += 7<<16;
                shadowminitext(m, l, "Mark Dochtermann", 12); l += 7<<16;
                l += 3<<16;
                shadowminitext(m, l, "Map Design", 12); l += 7<<16;
                shadowminitext(m, l, "Allen H. Blum III", 12); l += 7<<16;
                shadowminitext(m, l, "Richard Gray", 12); l += 7<<16;

                m = origin.x + (180<<16);
                l = origin.y + (33<<16);

                shadowminitext(m, l, "3D Modeling", 12); l += 7<<16;
                shadowminitext(m, l, "Chuck Jones", 12); l += 7<<16;
                shadowminitext(m, l, "Sapphire Corporation", 12); l += 7<<16;
                l += 3<<16;
                shadowminitext(m, l, "Artwork", 12); l += 7<<16;
                shadowminitext(m, l, "Dirk Jones, Stephen Hornback", 12); l += 7<<16;
                shadowminitext(m, l, "James Storey, David Demaret", 12); l += 7<<16;
                shadowminitext(m, l, "Douglas R. Wood", 12); l += 7<<16;
                l += 3<<16;
                shadowminitext(m, l, "Sound Engine", 12); l += 7<<16;
                shadowminitext(m, l, "Jim Dose", 12); l += 7<<16;
                l += 3<<16;
                shadowminitext(m, l, "Sound & Music Development", 12); l += 7<<16;
                shadowminitext(m, l, "Robert Prince", 12); l += 7<<16;
                shadowminitext(m, l, "Lee Jackson", 12); l += 7<<16;
                l += 3<<16;
                shadowminitext(m, l, "Voice Talent", 12); l += 7<<16;
                shadowminitext(m, l, "Lani Minella - Voice Producer", 12); l += 7<<16;
                shadowminitext(m, l, "Jon St. John as \"Duke Nukem\"", 12); l += 7<<16;
                l += 3<<16;
                shadowminitext(m, l, "Graphic Design", 12); l += 7<<16;
                shadowminitext(m, l, "Packaging, Manual, Ads", 12); l += 7<<16;
                shadowminitext(m, l, "Robert M. Atkins", 12); l += 7<<16;
                shadowminitext(m, l, "Michael Hadwin", 12); l += 7<<16;
                break;

            case MENU_CREDITS2:
                m = origin.x + (20<<16);
                l = origin.y + (33<<16);

                shadowminitext(m, l, "Special Thanks To", 12); l += 7<<16;
                shadowminitext(m, l, "Steven Blackburn, Tom Hall", 12); l += 7<<16;
                shadowminitext(m, l, "Scott Miller, Joe Siegler", 12); l += 7<<16;
                shadowminitext(m, l, "Terry Nagy, Colleen Compton", 12); l += 7<<16;
                shadowminitext(m, l, "HASH, Inc., FormGen, Inc.", 12); l += 7<<16;
                l += 3<<16;
                shadowminitext(m, l, "The 3D Realms Beta Testers", 12); l += 7<<16;
                l += 3<<16;
                shadowminitext(m, l, "Nathan Anderson, Wayne Benner", 12); l += 7<<16;
                shadowminitext(m, l, "Glenn Brensinger, Rob Brown", 12); l += 7<<16;
                shadowminitext(m, l, "Erik Harris, Ken Heckbert", 12); l += 7<<16;
                shadowminitext(m, l, "Terry Herrin, Greg Hively", 12); l += 7<<16;
                shadowminitext(m, l, "Hank Leukart, Eric Baker", 12); l += 7<<16;
                shadowminitext(m, l, "Jeff Rausch, Kelly Rogers", 12); l += 7<<16;
                shadowminitext(m, l, "Mike Duncan, Doug Howell", 12); l += 7<<16;
                shadowminitext(m, l, "Bill Blair", 12); l += 7<<16;

                m = origin.x + (160<<16);
                l = origin.y + (33<<16);

                shadowminitext(m, l, "Company Product Support", 12); l += 7<<16;
                l += 3<<16;
                shadowminitext(m, l, "The following companies were cool", 12); l += 7<<16;
                shadowminitext(m, l, "enough to give us lots of stuff", 12); l += 7<<16;
                shadowminitext(m, l, "during the making of Duke Nukem 3D.", 12); l += 7<<16;
                l += 3<<16;
                shadowminitext(m, l, "Altec Lansing Multimedia", 12); l += 7<<16;
                shadowminitext(m, l, "for tons of speakers and the", 12); l += 7<<16;
                shadowminitext(m, l, "THX-licensed sound system.", 12); l += 7<<16;
                shadowminitext(m, l, "For info call 1-800-548-0620", 12); l += 7<<16;
                l += 3<<16;
                shadowminitext(m, l, "Creative Labs, Inc.", 12); l += 7<<16;
                l += 3<<16;
                shadowminitext(m, l, "Thanks for the hardware, guys.", 12); l += 7<<16;
                break;

            case MENU_CREDITS3:
                mgametextcenter(origin.x, origin.y + (50<<16), "Duke Nukem 3D is a trademark of\n"
                                                               "3D Realms Entertainment"
                                                               "\n"
                                                               "Duke Nukem 3D\n"
                                                               "(C) 1996 3D Realms Entertainment");

#if !defined(EDUKE32_ANDROID_MENU) && !defined(EDUKE32_STANDALONE)
                if (VOLUMEONE)
                {
                    mgametextcenter(origin.x, origin.y + (106<<16), "Please read LICENSE.DOC for shareware\n"
                                                                    "distribution grants and restrictions.");
                }
#endif
                mgametextcenter(origin.x, origin.y + ((VOLUMEONE?134:115)<<16), "Made in Dallas, Texas USA");
                break;
            }
        }
        break;
#endif
    case MENU_CREDITS4:   // JBF 20031220
    {
#define MENU_YOFFSET 34
#define MENU_INCREMENT(x) (oy += ((x) << 16))  // maybe this should have been MENU_EXCREMENT instead

        int32_t oy = origin.y;

        mgametextcenter(origin.x, MENU_INCREMENT(MENU_YOFFSET), "SPLIT-SCREEN Mod");
        creditsminitext(origin.x + (160 << 16), MENU_INCREMENT(11), "Ranitado - Dev", 8);

        mgametextcenter(origin.x, MENU_INCREMENT(11), "EDuke32 Developers");
        creditsminitext(origin.x + (160 << 16), MENU_INCREMENT(11), "Richard \"TerminX\" Gobeille", 8);
        creditsminitext(origin.x + (160 << 16), MENU_INCREMENT(7), "Evan \"Hendricks266\" Ramos", 8);
        creditsminitext(origin.x + (160 << 16), MENU_INCREMENT(7), "Alexey \"Nuke.YKT\" Skrybykin", 8);
        creditsminitext(origin.x + (160 << 16), MENU_INCREMENT(7), "Dino \"Doom64hunter\" Bollinger", 8);

        mgametextcenter(origin.x, MENU_INCREMENT(11), "Retired developers");
        creditsminitext(origin.x + (160 << 16), MENU_INCREMENT(11), "Pierre-Loup \"Plagman\" Griffais", 8);
        creditsminitext(origin.x + (160 << 16), MENU_INCREMENT(7), "Philipp \"Helixhorned\" Kutin", 8);
        creditsminitext(origin.x + (160 << 16), MENU_INCREMENT(7), "Alex \"pogokeen\" Dawson", 8);

        mgametextcenter(origin.x, MENU_INCREMENT(11), "Special thanks to");
        creditsminitext(origin.x + (160 << 16), MENU_INCREMENT(11), "Jonathon \"JonoF\" Fowler", 8);

        mgametextcenter(origin.x, MENU_INCREMENT(11), "Uses BUILD Engine technology by");
        creditsminitext(origin.x + (160 << 16), MENU_INCREMENT(11), "Ken \"Awesoken\" Silverman", 8);

#undef MENU_INCREMENT
#undef MENU_YOFFSET
    }
        break;

    case MENU_CREDITS5:
        l = 7;

        mgametextcenter(origin.x, origin.y + ((38-l)<<16), "License and Other Contributors");
        {
            static const char *header[] =
            {
                "This program is distributed under the terms of the",
                "GNU General Public License version 2 as published by the",
                "Free Software Foundation. See gpl-2.0.txt for details.",
                "BUILD engine technology available under license. See buildlic.txt.",
                nullptr,
                "The EDuke32 team thanks the following people for their contributions:",
                nullptr,
            };
            static const char *body[] =
            {
                "Alexey Lysiuk",     // "_mental_" - bugfixes, shader build step in Xcode project
                "Barry Duncan",      // "sirlemonhead" - engine version compatibility
                "Bioman",            // GTK work, APT repository and package upkeep
                "Brandon Bergren",   // "Bdragon" - tiles.cfg
                "Charlie Honig",     // "CONAN" - showview command
                "CL102",             // "CommonLoon102" - mdposoff
                "Dan Gaskill",       // "Danukem" - testing
                "David Koenig",      // "Bargle" - Merged a couple of things from duke3d_w32
                "Ed Coolidge",       // Mapster32 improvements
                "Emile Belanger",    // "Beloko" - original Android work
                "Fox Martins",       // "Fox666" - various patches, Polymost shading and aspect fixes
                "Hunter_rus",        // tons of stuff
                "James Bentler",     // Mapster32 improvements
                "Jasper Foreman",    // netcode contributions
                "Javier Martinez",   // "Malone3D" - EDuke 2.1.1 components
                "Jeff Hart",         // website graphics
                "Jonathan Strander", // "Mblackwell" - testing and feature speccing
                "Jordon Moss",       // "Striker" - various patches, NetDuke32 work
                "Jose del Castillo", // "Renegado" - EDuke 2.1.1 components
                "Lachlan McDonald",  // official EDuke32 icon
                "LeoD",              // bugfixes
                "LSDNinja",          // OS X help and testing
                "Marcus Herbert",    // "rhoenie" - OS X compatibility work
                "Martijn van Antwerpen", // "LittleTijn" - patches, NetDuke32 fixes
                "Matthew Palmer",    // "Usurper" - testing and eduke32.com domain
                "Matt Saettler",     // "Matteus" - NAM, WWII GI, DOS EDuke 2.0 enhancements
                "Mitchell Richters", // "mjr4077au" - audiolib ALSA improvements
                "Ozkan Sezer",       // SDL/GTK version checking improvements
                "Peter Green",       // "Plugwash" - dynamic remapping, custom gametypes
                "Peter Veenstra",    // "Qbix" - port to 64-bit
                "Robin Green",       // CON array support
                "Ryan Gordon",       // "icculus" - icculus.org Duke3D port sound code
                "Stephen Anthony",   // early 64-bit porting work
                "tmyqlfpir",         // patches
                "tueidj",            // Wii port
                "Yoav N.",           // "NY00123" - Linux / SDL patches, engine version compatibility
            };
            EDUKE32_STATIC_ASSERT(ARRAY_SIZE(body) % 3 == 0);
            static const char *footer[] =
            {
                nullptr,
                "Visit eduke32.com for news and updates",
            };

            static constexpr int header_numlines = ARRAY_SIZE(header);
            static constexpr int body_numlines   = ARRAY_SIZE(body);
            static constexpr int footer_numlines = ARRAY_SIZE(footer);

            static constexpr int CCOLUMNS = 3;
            static constexpr int CCOLXBUF = 20;

            int c;
            i = 0;
            for (c = 0; c < header_numlines; c++)
                if (header[c])
                    creditsminitext(origin.x + (160<<16), origin.y + ((17+10+10+8+4+(c*7)-l)<<16), header[c], 8);
            i += c;
            for (c = 0; c < body_numlines; c++)
                if (body[c])
                    creditsminitext(origin.x + ((CCOLXBUF+((320-CCOLXBUF*2)/(CCOLUMNS*2)) +((320-CCOLXBUF*2)/CCOLUMNS)*(c/(body_numlines/CCOLUMNS)))<<16), origin.y + ((17+10+10+8+4+((c%(body_numlines/CCOLUMNS))*7)+(i*7)-l)<<16), body[c], 8);
            i += c/CCOLUMNS;
            for (c = 0; c < footer_numlines; c++)
                if (footer[c])
                    creditsminitext(origin.x + (160<<16), origin.y + ((17+10+10+8+4+(c*7)+(i*7)-l)<<16), footer[c], 8);
        }

        break;

    default:
        break;
    }
}


static void Menu_ReadSaveGameHeaders();

static void Menu_LoadReadHeaders()
{
    Menu_ReadSaveGameHeaders();

    for (int i = 0; i < g_nummenusaves; ++i)
    {
        menusave_t const & msv = g_menusaves[i];
        // MenuEntry_LookDisabledOnCondition(&ME_LOAD[i], msv.isOldVer && msv.brief.isExt);
        MenuEntry_DisableOnCondition(&ME_LOAD[i], msv.isOldVer && !msv.brief.isExt);
    }
}

static void Menu_SaveReadHeaders()
{
    Menu_ReadSaveGameHeaders();

    for (int i = 0; i < g_nummenusaves; ++i)
    {
        menusave_t const & msv = g_menusaves[i];
        MenuEntry_LookDisabledOnCondition(&ME_SAVE[i], msv.isOldVer && !msv.brief.isExt);
    }
}

static void Menu_PreInput(MenuEntry_t *entry)
{
    switch (g_currentMenu)
    {

    case MENU_KEYBOARDKEYS:
        if (KB_KeyPressed(sc_Delete))
        {
            auto column = (MenuCustom2Col_t*)entry->entry;
            char key[2];

            Bassert(column->linkIndex >= 0);

            key[0] = ud.config.KeyboardKeys[column->linkIndex][0];
            key[1] = ud.config.KeyboardKeys[column->linkIndex][1];
            *column->column[M_KEYBOARDKEYS.currentColumn] = 0xff;
            CONFIG_MapKey(column->linkIndex, ud.config.KeyboardKeys[column->linkIndex][0], key[0], ud.config.KeyboardKeys[column->linkIndex][1], key[1]);
            Menu_SettingsChanged();
            S_PlaySound(KICK_HIT);
            KB_ClearKeyDown(sc_Delete);
        }
        break;

    case MENU_LOAD:
        if (KB_KeyPressed(sc_Delete))
        {
            KB_ClearKeyDown(sc_Delete);
            if (M_LOAD.currentEntry < g_nummenusaves)
                Menu_Change(MENU_LOADDELVERIFY);
        }
        break;
    case MENU_SAVE:
        if (KB_KeyPressed(sc_Delete))
        {
            KB_ClearKeyDown(sc_Delete);
            if (0 < M_SAVE.currentEntry && M_SAVE.currentEntry <= (int32_t)g_nummenusaves)
                Menu_Change(MENU_SAVEDELVERIFY);
        }
        break;

    case MENU_ASSIGNINPUT:
        Menu_PopulateAssignInputOptions();
        break;

    case MENU_LEVELREPLAY:
        if (I_MenuLeft())
        {
            I_MenuLeftClear();
            if (Menu_MoveReplayLevelSelection(-1))
                S_PlaySound(KICK_HIT);
        }
        else if (I_MenuRight())
        {
            I_MenuRightClear();
            if (Menu_MoveReplayLevelSelection(1))
                S_PlaySound(KICK_HIT);
        }
        break;

    case MENU_DUKEMATCHSETUP:
        Menu_LevelSetupInput(&ME_DUKEMATCHSETUP_MAP);
        break;

    case MENU_SURVIVALSETUP:
        Menu_LevelSetupInput(&ME_SURVIVALSETUP_MAP);
        break;

    default:
        break;
    }
}

static void Menu_PreOptionListDraw(MenuEntry_t *entry, const vec2_t origin)
{
    switch (g_currentMenu)
    {
    case MENU_MOUSEBTNS:
    case MENU_JOYSTICKBTNS:
    case MENU_JOYSTICKAXIS:
        mgametextcenter(origin.x, origin.y + (31<<16), "Select a function to assign");

        Bsprintf(tempbuf, "to %s", g_currentMenu == MENU_JOYSTICKAXIS ? M_JOYSTICKAXIS.title : entry->name);

        mgametextcenter(origin.x, origin.y + ((31+9)<<16), tempbuf);

        mgametextcenter(origin.x, origin.y + (161<<16), "Press \"Escape\" To Cancel");
        break;
    }
}


static int32_t Menu_PreCustom2ColScreen(MenuEntry_t *entry)
{
    if (g_currentMenu == MENU_KEYBOARDKEYS)
    {
        auto column = (MenuCustom2Col_t*)entry->entry;

        Bassert(column->linkIndex >= 0);

        int32_t sc = KB_GetLastScanCode();
        if (sc != sc_None)
        {
            if (*column->column[M_KEYBOARDKEYS.currentColumn] != sc)
            {
                if (*column->column[M_KEYBOARDKEYS.currentColumn ^ 1] == sc)
                {
                    Menu_SetKeyboardScanCode(column, M_KEYBOARDKEYS.currentColumn ^ 1, 0xFF, false);
                    Menu_SetKeyboardScanCode(column, M_KEYBOARDKEYS.currentColumn, sc, false);
                }
                else
                {
                    bool alreadyAssigned = false;
                    for (int i = 0; i < M_KEYBOARDKEYS.numEntries; i++)
                    {
                        if (i == M_KEYBOARDKEYS.currentEntry)
                            continue;

                        MenuEntry_t* entryPtr = M_KEYBOARDKEYS.entrylist[i];
                        if (entryPtr == nullptr)
                            continue;

                        auto iterCol = (MenuCustom2Col_t*) entryPtr->entry;
                        if ((*iterCol->column[0] == sc) || (*iterCol->column[1] == sc))
                        {
                            alreadyAssigned = true;
                            break;
                        }
                    }

                    if (cvar_kbconfirm && alreadyAssigned)
                    {
                        s_savedScanCode = sc;
                        s_savedKeyColumn = column;
                        Menu_RefreshBoundGamefuncNames(sc);

                        KB_ClearKeyDown(sc_N);
                        KB_ClearKeyDown(sc_Y);
                        Menu_Change(MENU_KEYOVERRIDEVERIFY);
                    }
                    else Menu_SetKeyboardScanCode(column, M_KEYBOARDKEYS.currentColumn, sc, false);
                }
            }
            S_PlaySound(PISTOL_BODYHIT);
            KB_ClearKeyDown(sc);
            return -1;
        }
    }

    return 0;
}

static void Menu_PreCustom2ColScreenDraw(MenuEntry_t *entry, const vec2_t origin)
{
    if (g_currentMenu == MENU_KEYBOARDKEYS)
    {
        Bsprintf(tempbuf, "Press the key to assign as\n"
                          "%s for \"%s\"\n"
                          "\n"
                          "Press \"Escape\" To Cancel"
                          , M_KEYBOARDKEYS.currentColumn?"secondary":"primary", entry->name);
        mgametextcenter(origin.x, origin.y + (90<<16), tempbuf);
    }
}

static void Menu_EntryFocus(/*MenuEntry_t *entry*/)
{
    switch (g_currentMenu)
    {
    case MENU_LOAD:
        if (M_LOAD.currentEntry < (int32_t)g_nummenusaves)
        {
            savebrief_t & sv = g_menusaves[M_LOAD.currentEntry].brief;
            if (sv.isValid())
            {
                saveheadAddon = Menu_GetAddonForSave(sv);
                G_LoadSaveHeaderNew(sv.path, &savehead);
            }
        }
        break;

    case MENU_SAVE:
        if (0 < M_SAVE.currentEntry && M_SAVE.currentEntry <= (int32_t)g_nummenusaves)
        {
            savebrief_t & sv = g_menusaves[M_SAVE.currentEntry-1].brief;
            if (sv.isValid())
                G_LoadSaveHeaderNew(sv.path, &savehead);
        }
        break;

    default:
        break;
    }
}

enum MenuSimpleGameMode_t
{
    MENU_SIMPLE_GAMEMODE_SINGLE = 0,
    MENU_SIMPLE_GAMEMODE_COOPERATIVE,
    MENU_SIMPLE_GAMEMODE_DUKEMATCH,
    MENU_SIMPLE_GAMEMODE_SURVIVAL,
};

static void Menu_ApplySimpleGameMode(int32_t mode);

static bool g_forceSimpleGameModeDefault = true;
static bool g_forceCommitPendingSimpleGameState = false;
static int32_t g_simplePendingGameMode = MENU_SIMPLE_GAMEMODE_SINGLE;
static int32_t g_simplePendingAddon = ADDON_NONE;
static int32_t g_simplePendingVolume = 0;
static int32_t g_simplePendingLevel = 0;

static int32_t Menu_ClampLocalPlayerCount(int32_t const playerCount)
{
    return clamp(playerCount, 2, 4);
}

static int32_t Menu_GetCurrentLocalPlayerCount(void)
{
    return max<int32_t>(G_GetSplitScreenPlayerCount(), 1);
}

static int32_t Menu_GetDefaultLocalPlayerCount(void)
{
    return Menu_ClampLocalPlayerCount(G_GetConfiguredSplitScreenPlayerCount());
}

static int32_t Menu_GetSelectedSimpleGameMode(void)
{
    if (Menu_GetCurrentLocalPlayerCount() <= 1)
        return MENU_SIMPLE_GAMEMODE_SINGLE;

    return ud.m_coop == 1 ? MENU_SIMPLE_GAMEMODE_COOPERATIVE : MENU_SIMPLE_GAMEMODE_DUKEMATCH;
}

static int32_t Menu_GetPendingSimpleGameMode(void)
{
    return clamp(g_simplePendingGameMode, 0, M_GAMEMODE.numEntries - 1);
}

static int32_t Menu_GetPendingAddon(void)
{
    return clamp(g_simplePendingAddon, ADDON_NONE, NUMADDONS - 1);
}

static int32_t Menu_GetPendingLocalPlayerCount(void)
{
    return Menu_ClampLocalPlayerCount(g_simplePendingLocalPlayerCount);
}

static char const *Menu_GetSkillNameForAddon(int32_t const addonNum, int32_t const skillIndex)
{
    if (skillIndex < 0)
        return s_Undefined;

    if (skillIndex >= MAXSKILLS)
        return s_Undefined;

    if ((unsigned)skillIndex >= ARRAY_SIZE(Menu_BaseSkillNames))
        return g_skillNames[skillIndex][0] ? g_skillNames[skillIndex] : s_Undefined;

    if (addonNum == g_addonNum && g_skillNames[skillIndex][0])
        return g_skillNames[skillIndex];

    switch (addonNum)
    {
    case ADDON_CARIBBEAN:
        return Menu_CaribbeanSkillNames[skillIndex];

    case ADDON_NONE:
    case ADDON_DUKEDC:
    case ADDON_NWINTER:
        return Menu_BaseSkillNames[skillIndex];

    default:
        return g_skillNames[skillIndex][0] ? g_skillNames[skillIndex] : s_Undefined;
    }
}

static void Menu_RefreshSkillMenuNames(void)
{
    int32_t const pendingAddon = Menu_GetPendingAddon();
    for (int32_t i = 0; i < M_SKILL.numEntries && i < MAXSKILLS; ++i)
    {
        ME_SKILL[i].name = Menu_GetSkillNameForAddon(pendingAddon, i);
        MEOSN_NetSkills[i] = ME_SKILL[i].name;
    }
}

static MenuID_t Menu_GetPostEpisodeSimpleNewGameMenu(void)
{
    return g_developerMode ? MENU_LEVELSELECT : (g_maxDefinedSkill == 0 ? MENU_NULL : MENU_SKILL);
}

static MenuID_t Menu_GetPostContentSimpleNewGameMenu(int32_t const addonNum)
{
    if (g_developerMode && addonNum == g_addonNum)
        return MENU_LEVELSELECT;

    return g_maxDefinedSkill == 0 ? MENU_NULL : MENU_SKILL;
}

static int32_t Menu_HaveSimpleNewGameFlow(int32_t const menuID)
{
    switch (menuID)
    {
    case MENU_GAMEMODE:
    case MENU_EPISODE:
    case MENU_EXTRACONTENT:
    case MENU_LEVELSELECT:
    case MENU_PLAYERCOUNT:
    case MENU_SKILL:
    case MENU_DUKEMATCHSETUP:
    case MENU_SURVIVALSETUP:
        return 1;

    default:
        return 0;
    }
}

static void Menu_ResetPendingSimpleGameState(int32_t const forceDefaultMode)
{
    g_forceCommitPendingSimpleGameState = false;
    g_simplePendingGameMode = forceDefaultMode ? MENU_SIMPLE_GAMEMODE_SINGLE : Menu_GetSelectedSimpleGameMode();
    g_simplePendingAddon = g_addonNum;
    g_simplePendingVolume = 0;
    g_simplePendingLevel = 0;
    g_simplePendingLocalPlayerCount = Menu_GetCurrentLocalPlayerCount() > 1
        ? Menu_GetCurrentLocalPlayerCount()
        : Menu_GetDefaultLocalPlayerCount();
}

static void Menu_CommitPendingSimpleGameState(void)
{
    Menu_ApplySimpleGameMode(Menu_GetPendingSimpleGameMode());
    ud.m_volume_number = g_simplePendingVolume;
    ud.m_level_number = g_simplePendingLevel;
    g_forceCommitPendingSimpleGameState = false;
}

static void Menu_SetEpisodeStyleOffset(int32_t const entryCount)
{
    MMF_Top_Episode.pos.y = (58 + (4 - clamp(entryCount, 0, MAXLEVELS)) * 6) << 16;
}

static void Menu_PopulateSimpleLevelMenu(int32_t const volumeIndex)
{
    int levelCount = 0;

    if ((unsigned) volumeIndex < MAXVOLUMES)
    {
        for (int levelIndex = 0; levelIndex < MAXLEVELS; ++levelIndex)
        {
            auto const &mapInfo = g_mapInfo[volumeIndex * MAXLEVELS + levelIndex];

            if (mapInfo.filename == nullptr || mapInfo.name == nullptr || mapInfo.name[0] == '\0')
                continue;

            MEL_LEVEL[levelCount] = &ME_LEVEL[levelCount];
            ME_LEVEL[levelCount] = ME_LEVEL_TEMPLATE;
            ME_LEVEL[levelCount].name = mapInfo.name;
            g_simpleLevelIndices[levelCount] = levelIndex;
            ++levelCount;
        }
    }

    if (levelCount <= 0)
    {
        MEL_LEVEL[0] = &ME_LEVEL[0];
        ME_LEVEL[0] = ME_LEVEL_TEMPLATE;
        ME_LEVEL[0].name = s_Undefined;
        g_simpleLevelIndices[0] = 0;
        levelCount = 1;
    }

    M_LEVELSELECT.numEntries = levelCount;
    M_LEVELSELECT.currentEntry = 0;

    for (int entryIndex = 0; entryIndex < levelCount; ++entryIndex)
    {
            if (g_simpleLevelIndices[entryIndex] == g_simplePendingLevel)
            {
                M_LEVELSELECT.currentEntry = entryIndex;
                break;
            }
    }

    Menu_SetEpisodeStyleOffset(levelCount);
    Menu_AdjustForCurrentEntryAssignmentBlind(&M_LEVELSELECT);
}

static void Menu_GetCurrentCampaignSecrets(int32_t * const secrets, int32_t * const maxSecrets)
{
    int32_t found = 0;
    int32_t maxFound = 0;

    if (G_HaveSplitScreen())
    {
        for (int32_t viewIndex = 0, playerCount = G_GetSplitScreenPlayerCount(); viewIndex < playerCount; ++viewIndex)
        {
            int32_t const playerNum = G_GetSplitScreenPlayer(viewIndex);
            DukePlayer_t const * const pPlayer = ((unsigned)playerNum < MAXPLAYERS) ? g_player[playerNum].ps : nullptr;

            if (pPlayer == nullptr)
                continue;

            found += pPlayer->secret_rooms;
            maxFound = max<int32_t>(maxFound, pPlayer->max_secret_rooms);
        }
    }
    else
    {
        DukePlayer_t const * const pPlayer = g_player[myconnectindex].ps;
        if (pPlayer != nullptr)
        {
            found = pPlayer->secret_rooms;
            maxFound = pPlayer->max_secret_rooms;
        }
    }

    if (maxFound > 0)
        found = min<int32_t>(found, maxFound);

    if (secrets != nullptr)
        *secrets = found;
    if (maxSecrets != nullptr)
        *maxSecrets = maxFound;
}

int32_t M_GetReplayCampaignTotalSecrets(void)
{
    int32_t currentLevelSecrets = 0;
    int32_t currentLevelMaxSecrets = 0;
    Menu_GetCurrentCampaignSecrets(&currentLevelSecrets, &currentLevelMaxSecrets);

    int32_t found = 0;
    int32_t const currentIndex = ud.volume_number * MAXLEVELS + ud.level_number;

    if (g_replayCampaignProgressAddon != g_addonNum)
        M_ResetReplayCampaignProgress();

    for (int32_t volumeIndex = 0; volumeIndex < g_volumeCnt; ++volumeIndex)
    {
        for (int32_t levelIndex = 0; levelIndex < MAXLEVELS; ++levelIndex)
        {
            if (g_mapInfo[volumeIndex * MAXLEVELS + levelIndex].filename == nullptr)
                continue;

            int32_t const progressIndex = volumeIndex * MAXLEVELS + levelIndex;
            int32_t played = g_replayLevelPlayed[progressIndex];
            int32_t levelSecrets = g_replayLevelCampaignSecrets[progressIndex];
            int32_t levelMaxSecrets = g_replayLevelCampaignMaxSecrets[progressIndex];

            if (progressIndex == currentIndex)
            {
                played = 1;
                levelSecrets = max<int32_t>(levelSecrets, currentLevelSecrets);
                levelMaxSecrets = max<int32_t>(levelMaxSecrets, currentLevelMaxSecrets);
            }

            if (levelMaxSecrets > 0)
                levelSecrets = min<int32_t>(levelSecrets, levelMaxSecrets);

            if (played)
                found += max<int32_t>(levelSecrets, 0);
        }
    }

    return found;
}

int32_t M_GetReplayCampaignLevelsCompleted(void)
{
    if (g_replayCampaignProgressAddon != g_addonNum)
        M_ResetReplayCampaignProgress();

    int32_t completed = 0;
    int32_t counted[MAXVOLUMES * MAXLEVELS] = {};

    for (int32_t volumeIndex = 0; volumeIndex < g_volumeCnt; ++volumeIndex)
    {
        for (int32_t levelIndex = 0; levelIndex < MAXLEVELS; ++levelIndex)
        {
            if (g_mapInfo[volumeIndex * MAXLEVELS + levelIndex].filename == nullptr)
                continue;

            int32_t const progressIndex = volumeIndex * MAXLEVELS + levelIndex;
            if (g_replayLevelCompleted[progressIndex])
            {
                counted[progressIndex] = 1;
                ++completed;
            }
        }
    }

    for (int32_t volumeIndex = 0; volumeIndex < g_volumeCnt; ++volumeIndex)
    {
        int32_t const reachedLevel = Menu_GetReplayLevelReached(volumeIndex);
        if (reachedLevel <= 0)
            continue;

        for (int32_t levelIndex = 0; levelIndex < reachedLevel; ++levelIndex)
        {
            int32_t const progressIndex = volumeIndex * MAXLEVELS + levelIndex;

            if (counted[progressIndex] || g_mapInfo[progressIndex].filename == nullptr)
                continue;

            counted[progressIndex] = 1;
            ++completed;
        }
    }

    return completed;
}

static int32_t Menu_ReadReplayProgressMetadataPath(char const * const fn)
{
    if (fn == nullptr || fn[0] == '\0')
        return -1;

    char progressMeta[BMAX_PATH + 16];
    Bsnprintf(progressMeta, sizeof(progressMeta), "%s.progress", fn);

    BFILE * const fp = Bfopen(progressMeta, "rb");
    if (fp == nullptr)
        return -1;

    int32_t fileAddon = INT32_MIN;
    char line[128] = {};

    while (Bfgets(line, sizeof(line), fp) != nullptr)
    {
        int32_t addon = 0;
        if (Bsscanf(line, "addon %d", &addon) == 1)
        {
            fileAddon = addon;
            continue;
        }

        int32_t volumeIndex = 0, levelIndex = 0, played = 0, completed = 0, secrets = 0, maxSecrets = 0;
        int32_t fieldCount = Bsscanf(line, "level %d %d %d %d %d %d", &volumeIndex, &levelIndex, &played, &completed, &secrets, &maxSecrets);
        if (fieldCount == 5)
        {
            completed = 0;
            fieldCount = Bsscanf(line, "level %d %d %d %d %d", &volumeIndex, &levelIndex, &played, &secrets, &maxSecrets);
        }

        if ((fieldCount == 6 || fieldCount == 5) && played && (unsigned)volumeIndex < MAXVOLUMES && (unsigned)levelIndex < MAXLEVELS)
        {
            int32_t const progressIndex = volumeIndex * MAXLEVELS + levelIndex;
            int32_t const clampedMaxSecrets = max<int32_t>(maxSecrets, 0);
            int32_t clampedSecrets = max<int32_t>(secrets, 0);
            if (clampedMaxSecrets > 0)
                clampedSecrets = min<int32_t>(clampedSecrets, clampedMaxSecrets);

            g_replayLevelPlayed[progressIndex] = 1;
            g_replayLevelCompleted[progressIndex] = completed != 0;
            g_replayLevelCampaignSecrets[progressIndex] = clampedSecrets;
            g_replayLevelCampaignMaxSecrets[progressIndex] = clampedMaxSecrets;
            Menu_RecordReplayLevelReached(volumeIndex, levelIndex);
        }
    }

    Bfclose(fp);

    if (fileAddon != INT32_MIN && fileAddon != g_addonNum)
    {
        M_ResetReplayCampaignProgress();
        return -1;
    }

    return 0;
}

void M_LoadReplayProgressMetadata(char const * const fn)
{
    M_ResetReplayCampaignProgress();

    if (Menu_ReadReplayProgressMetadataPath(fn) == 0)
        return;

    char modPath[BMAX_PATH];
    if (G_ModDirSnprintf(modPath, sizeof(modPath), "%s", fn) == 0)
        Menu_ReadReplayProgressMetadataPath(modPath);
}

void M_WriteReplayProgressMetadata(char const * const fn)
{
    if (fn == nullptr || fn[0] == '\0')
        return;

    M_RecordReplayCurrentLevelProgress();

    char progressMeta[BMAX_PATH + 16];
    Bsnprintf(progressMeta, sizeof(progressMeta), "%s.progress", fn);

    BFILE * const fp = Bfopen(progressMeta, "wb");
    if (fp == nullptr)
        return;

    Bfprintf(fp, "addon %d\n", g_addonNum);

    for (int32_t volumeIndex = 0; volumeIndex < MAXVOLUMES; ++volumeIndex)
    {
        for (int32_t levelIndex = 0; levelIndex < MAXLEVELS; ++levelIndex)
        {
            int32_t const progressIndex = volumeIndex * MAXLEVELS + levelIndex;
            if (!g_replayLevelPlayed[progressIndex])
                continue;

            int32_t writeMaxSecrets = max<int32_t>(g_replayLevelCampaignMaxSecrets[progressIndex], 0);
            int32_t writeSecrets = max<int32_t>(g_replayLevelCampaignSecrets[progressIndex], 0);
            if (writeMaxSecrets > 0)
                writeSecrets = min<int32_t>(writeSecrets, writeMaxSecrets);

            Bfprintf(fp, "level %d %d %d %d %d %d\n",
                     volumeIndex, levelIndex, 1, g_replayLevelCompleted[progressIndex] != 0,
                     writeSecrets, writeMaxSecrets);
        }
    }

    Bfclose(fp);
}

static void Menu_ResetReplayLevelSecretTotalCacheIfNeeded(void)
{
    if (g_replayLevelSecretTotalCacheAddon == g_addonNum)
        return;

    g_replayLevelSecretTotalCacheAddon = g_addonNum;
    for (auto &total : g_replayLevelSecretTotalCache)
        total = -2;
}

static void Menu_ResetReplayLevelReached(void)
{
    g_replayLevelReachedAddon = g_addonNum;
    for (auto &level : g_replayLevelReached)
        level = -1;
}

static void Menu_ResetReplayLevelReachedIfNeeded(void)
{
    if (g_replayLevelReachedAddon != g_addonNum)
        Menu_ResetReplayLevelReached();
}

static void Menu_RecordReplayLevelReached(int32_t const volumeIndex, int32_t const levelIndex)
{
    if ((unsigned)volumeIndex >= MAXVOLUMES || (unsigned)levelIndex >= MAXLEVELS)
        return;

    Menu_ResetReplayLevelReachedIfNeeded();
    g_replayLevelReached[volumeIndex] = max<int32_t>(g_replayLevelReached[volumeIndex], levelIndex);
}

static int32_t Menu_GetReplayLevelReached(int32_t const volumeIndex)
{
    if ((unsigned)volumeIndex >= MAXVOLUMES)
        return -1;

    Menu_ResetReplayLevelReachedIfNeeded();
    return g_replayLevelReached[volumeIndex];
}

void M_ResetReplayCampaignProgress(void)
{
    g_replayCampaignProgressAddon = g_addonNum;

    for (auto &played : g_replayLevelPlayed)
        played = 0;
    for (auto &completed : g_replayLevelCompleted)
        completed = 0;
    for (auto &secrets : g_replayLevelCampaignSecrets)
        secrets = 0;
    for (auto &maxSecrets : g_replayLevelCampaignMaxSecrets)
        maxSecrets = 0;

    Menu_ResetReplayLevelReached();
}

static void Menu_ResetReplayCampaignProgressIfNeeded(void)
{
    if (g_replayCampaignProgressAddon != g_addonNum)
        M_ResetReplayCampaignProgress();
}

static void Menu_RecordReplayLevelProgress(int32_t const volumeIndex, int32_t const levelIndex,
                                           int32_t const secrets, int32_t const maxSecrets)
{
    if ((unsigned)volumeIndex >= MAXVOLUMES || (unsigned)levelIndex >= MAXLEVELS)
        return;

    Menu_ResetReplayCampaignProgressIfNeeded();

    int32_t const progressIndex = volumeIndex * MAXLEVELS + levelIndex;
    int32_t clampedMaxSecrets = max<int32_t>(maxSecrets, 0);
    int32_t clampedSecrets = max<int32_t>(secrets, 0);
    if (clampedMaxSecrets > 0)
        clampedSecrets = min<int32_t>(clampedSecrets, clampedMaxSecrets);

    g_replayLevelPlayed[progressIndex] = 1;
    g_replayLevelCampaignSecrets[progressIndex] = max<int32_t>(g_replayLevelCampaignSecrets[progressIndex], clampedSecrets);
    g_replayLevelCampaignMaxSecrets[progressIndex] = max<int32_t>(g_replayLevelCampaignMaxSecrets[progressIndex], clampedMaxSecrets);

    Menu_RecordReplayLevelReached(volumeIndex, levelIndex);
}

static void Menu_RecordReplayLevelCompleted(int32_t const volumeIndex, int32_t const levelIndex)
{
    if ((unsigned)volumeIndex >= MAXVOLUMES || (unsigned)levelIndex >= MAXLEVELS)
        return;

    int32_t secrets = 0, maxSecrets = 0;
    Menu_GetCurrentCampaignSecrets(&secrets, &maxSecrets);
    Menu_RecordReplayLevelProgress(volumeIndex, levelIndex, secrets, maxSecrets);

    int32_t const progressIndex = volumeIndex * MAXLEVELS + levelIndex;
    g_replayLevelCompleted[progressIndex] = 1;
}

static int32_t Menu_GetReplayLevelProgress(int32_t const volumeIndex, int32_t const levelIndex,
                                           int32_t * const secrets, int32_t * const maxSecrets)
{
    if (secrets != nullptr)
        *secrets = 0;
    if (maxSecrets != nullptr)
        *maxSecrets = 0;

    if ((unsigned)volumeIndex >= MAXVOLUMES || (unsigned)levelIndex >= MAXLEVELS)
        return 0;

    Menu_ResetReplayCampaignProgressIfNeeded();

    int32_t const progressIndex = volumeIndex * MAXLEVELS + levelIndex;
    int32_t storedSecrets = g_replayLevelCampaignSecrets[progressIndex];
    int32_t storedMaxSecrets = g_replayLevelCampaignMaxSecrets[progressIndex];
    if (storedMaxSecrets > 0)
        storedSecrets = min<int32_t>(storedSecrets, storedMaxSecrets);

    if (secrets != nullptr)
        *secrets = storedSecrets;
    if (maxSecrets != nullptr)
        *maxSecrets = storedMaxSecrets;

    return g_replayLevelPlayed[progressIndex];
}

static int32_t Menu_CountMapSecretSectors(char const * const filename)
{
    if (filename == nullptr || filename[0] == '\0')
        return -1;

    buildvfs_kfd fil = kopen4loadfrommod(filename, 0);
    if (fil == buildvfs_kfd_invalid)
        return -1;

    int32_t secretCount = -1;
    int32_t mapVersion = 0;

    do
    {
        if (kread_and_test(fil, &mapVersion, 4))
            break;

        mapVersion = B_LITTLE32(mapVersion);
        if (mapVersion != 7)
            break;

        if (klseek_and_test(fil, 4 + 4 + 4 + 2 + 2, SEEK_CUR))
            break;

        int16_t numMapSectors = 0;
        if (kread_and_test(fil, &numMapSectors, sizeof(numMapSectors)))
            break;

        numMapSectors = B_LITTLE16(numMapSectors);
        if ((unsigned)numMapSectors >= MAXSECTORS + 1)
            break;

        secretCount = 0;
        for (int32_t sectorIndex = 0; sectorIndex < numMapSectors; ++sectorIndex)
        {
            sectortypev7 mapSector;
            if (kread_and_test(fil, &mapSector, sizeof(mapSector)))
            {
                secretCount = -1;
                break;
            }

            if (B_LITTLE16(mapSector.lotag) == 32767)
                ++secretCount;
        }
    } while (0);

    kclose(fil);
    return secretCount;
}

static int32_t Menu_GetReplayLevelMapSecretTotal(int32_t const volumeIndex, int32_t const levelIndex)
{
    if ((unsigned)volumeIndex >= MAXVOLUMES || (unsigned)levelIndex >= MAXLEVELS)
        return -1;

    Menu_ResetReplayLevelSecretTotalCacheIfNeeded();

    int32_t const cacheIndex = volumeIndex * MAXLEVELS + levelIndex;
    if (g_replayLevelSecretTotalCache[cacheIndex] != -2)
        return g_replayLevelSecretTotalCache[cacheIndex];

    auto const &mapInfo = g_mapInfo[cacheIndex];
    g_replayLevelSecretTotalCache[cacheIndex] = Menu_CountMapSecretSectors(mapInfo.filename);
    return g_replayLevelSecretTotalCache[cacheIndex];
}

static int32_t Menu_CanUseReplayLevels(void)
{
    auto const ps = g_player[myconnectindex].ps;
    return ps != nullptr && (ps->gm & MODE_GAME) && !G_HaveUserMap() && !g_netServer && !g_netClient && ud.coop == 1;
}

static void Menu_UpdateCurrentReplayLevelProgress(void)
{
    if (!Menu_CanUseReplayLevels() || g_survivalMode)
        return;

    int32_t secrets = 0, maxSecrets = 0;
    Menu_GetCurrentCampaignSecrets(&secrets, &maxSecrets);
    Menu_RecordReplayLevelProgress(ud.volume_number, ud.level_number, secrets, maxSecrets);
}

void M_RecordReplayCurrentLevelProgress(void)
{
    Menu_UpdateCurrentReplayLevelProgress();
}

void M_RecordReplayCurrentLevelCompleted(void)
{
    if (!Menu_CanUseReplayLevels())
        return;

    int32_t const completedLevel = ud.last_level > 0 ? ud.last_level - 1 : ud.level_number;
    Menu_RecordReplayLevelCompleted(ud.volume_number, completedLevel);
}

static int32_t Menu_IsReplayLevelCurrent(int32_t const entryIndex)
{
    return (unsigned)entryIndex < (unsigned)g_replayLevelCount
        && g_replayLevelVolumes[entryIndex] == ud.volume_number
        && g_replayLevelIndices[entryIndex] == ud.level_number;
}

static void Menu_UpdateReplayLevelActionEntry(void)
{
    if (g_replayLevelCount <= 0)
    {
        ME_REPLAY_LEVEL_GOTO.name = "Go To Level";
        ME_REPLAY_LEVEL_GOTO.font = &MF_Redfont;
        ME_REPLAY_LEVEL_GOTO.flags &= ~(MEF_Disabled | MEF_LookDisabled);
        return;
    }

    int32_t const entryIndex = clamp<int32_t>(g_replayLevelSelectedIndex, 0, g_replayLevelCount - 1);
    int32_t const isCurrentLevel = Menu_IsReplayLevelCurrent(entryIndex);

    ME_REPLAY_LEVEL_GOTO.name = isCurrentLevel ? "Current Level" : "Go To Level";
    ME_REPLAY_LEVEL_GOTO.font = isCurrentLevel ? &MF_RedfontBlue : &MF_Redfont;
    ME_REPLAY_LEVEL_GOTO.flags &= ~(MEF_Disabled | MEF_LookDisabled);
}

static void Menu_PopulateReplayLevelMenu(void)
{
    Menu_UpdateCurrentReplayLevelProgress();

    int32_t entryCount = 0;
    int32_t selectedEntry = 0;

    for (int32_t volumeIndex = 0; volumeIndex < g_volumeCnt && entryCount < ARRAY_SSIZE(g_replayLevelNames); ++volumeIndex)
    {
        int32_t maxReachedLevel = Menu_GetReplayLevelReached(volumeIndex);
        if (volumeIndex == ud.volume_number)
            maxReachedLevel = max<int32_t>(maxReachedLevel, ud.level_number);

        for (int32_t levelIndex = 0; levelIndex < MAXLEVELS && entryCount < ARRAY_SSIZE(g_replayLevelNames); ++levelIndex)
        {
            auto const &mapInfo = g_mapInfo[volumeIndex * MAXLEVELS + levelIndex];
            if (mapInfo.filename == nullptr || mapInfo.name == nullptr || mapInfo.name[0] == '\0')
                continue;

            int32_t secrets = 0, maxSecrets = 0, bestTime = 0;
            Menu_GetReplayLevelProgress(volumeIndex, levelIndex, &secrets, &maxSecrets);
            CONFIG_GetSplitScreenLevelProgress(g_addonNum, volumeIndex, levelIndex, nullptr, nullptr, nullptr, &bestTime);
            int32_t const reachedInEpisode = levelIndex <= maxReachedLevel;
            if (!reachedInEpisode)
                continue;

            if (volumeIndex > ud.volume_number && maxReachedLevel < 0)
                continue;

            if (maxSecrets <= 0)
            {
                int32_t const mapSecretTotal = Menu_GetReplayLevelMapSecretTotal(volumeIndex, levelIndex);
                if (mapSecretTotal >= 0)
                    maxSecrets = mapSecretTotal;
            }

            if (volumeIndex == ud.volume_number && levelIndex == ud.level_number)
            {
                int32_t currentSecrets = 0, currentMaxSecrets = 0;
                Menu_GetCurrentCampaignSecrets(&currentSecrets, &currentMaxSecrets);

                secrets = max<int32_t>(secrets, currentSecrets);
                maxSecrets = max<int32_t>(maxSecrets, currentMaxSecrets);
                if (maxSecrets > 0)
                    secrets = min<int32_t>(secrets, maxSecrets);
            }

            Bsnprintf(g_replayLevelNames[entryCount], sizeof(g_replayLevelNames[entryCount]), "%s", localeLookup(mapInfo.name));

            g_replayLevelVolumes[entryCount] = volumeIndex;
            g_replayLevelIndices[entryCount] = levelIndex;
            g_replayLevelSecrets[entryCount] = secrets;
            g_replayLevelMaxSecrets[entryCount] = maxSecrets;
            g_replayLevelBestTimes[entryCount] = bestTime;

            if (volumeIndex == ud.volume_number && levelIndex == ud.level_number)
                selectedEntry = entryCount;

            ++entryCount;
        }
    }

    if (entryCount <= 0)
    {
        int32_t const currentVolume = clamp<int32_t>(ud.volume_number, 0, max<int32_t>(g_volumeCnt - 1, 0));
        int32_t const currentLevel = clamp<int32_t>(ud.level_number, 0, MAXLEVELS - 1);
        auto const &mapInfo = g_mapInfo[currentVolume * MAXLEVELS + currentLevel];
        int32_t secrets = 0, maxSecrets = 0;

        Menu_GetCurrentCampaignSecrets(&secrets, &maxSecrets);

        if (mapInfo.name != nullptr && mapInfo.name[0] != '\0')
            Bsnprintf(g_replayLevelNames[0], sizeof(g_replayLevelNames[0]), "%s", localeLookup(mapInfo.name));
        else
            Bsnprintf(g_replayLevelNames[0], sizeof(g_replayLevelNames[0]), "Current Level");

        g_replayLevelVolumes[0] = currentVolume;
        g_replayLevelIndices[0] = currentLevel;
        g_replayLevelSecrets[0] = secrets;
        g_replayLevelMaxSecrets[0] = maxSecrets;
        g_replayLevelBestTimes[0] = 0;
        entryCount = 1;
        selectedEntry = 0;
    }

    g_replayLevelCount = entryCount;
    g_replayLevelSelectedIndex = clamp<int32_t>(selectedEntry, 0, entryCount - 1);
    Menu_UpdateReplayLevelActionEntry();
    M_LEVELREPLAY.numEntries = ARRAY_SSIZE(MEL_REPLAY_LEVEL);
    M_LEVELREPLAY.currentEntry = 0;
    Menu_AdjustForCurrentEntryAssignmentBlind(&M_LEVELREPLAY);
}

static int32_t Menu_MoveReplayLevelSelection(int32_t const direction)
{
    if (g_replayLevelCount <= 1 || direction == 0)
        return 0;

    int32_t const previousIndex = g_replayLevelSelectedIndex;
    g_replayLevelSelectedIndex = clamp<int32_t>(g_replayLevelSelectedIndex + direction, 0, g_replayLevelCount - 1);

    if (g_replayLevelSelectedIndex == previousIndex)
        return 0;

    Menu_UpdateReplayLevelActionEntry();
    return 1;
}

// The tiles of splitscreen_levelthumbs.def; -1 if there is no picture of the map.
static int32_t Menu_GetLevelThumbnailTile(int32_t const volumeNum, int32_t const levelNum)
{
    int32_t tile = volumeNum < 4 ? 20000 + volumeNum * 16 + levelNum : -1;

    switch (g_addonNum)
    {
    case ADDON_DUKEDC:
        if (volumeNum == 2)
            tile = 20080 + levelNum;
        break;
    case ADDON_NWINTER:
        if (volumeNum == 1)
            tile = 20100 + levelNum;
        break;
    case ADDON_CARIBBEAN:
        if (volumeNum == 2 && levelNum < 8) // the main game's after these
            tile = 20120 + levelNum;
        else if (volumeNum == 1 && levelNum < 4) // its Duke Match maps
            tile = 20140 + levelNum;
        break;
    }

    return (unsigned)tile < MAXTILES && tilesiz[tile].x > 0 && tilesiz[tile].y > 0 ? tile : -1;
}

static void Menu_DrawLevelThumbnail(int32_t const x, int32_t const y, int32_t const width, int32_t const volumeNum, int32_t const levelNum)
{
    int32_t const tile = Menu_GetLevelThumbnailTile(volumeNum, levelNum);

    if (tile >= 0)
        rotatesprite_fs(x, y, divscale16(width, tilesiz[tile].x), 0, tile, 0, 0, 2|8);
    else
    {
        creditsminitext(x, y - (9<<16), "LEVEL", 8);
        creditsminitext(x, y + (2<<16), "THUMBNAIL", 8);
    }
}

static void Menu_FormatReplayBestTime(char * const buffer, size_t const bufferSize, int32_t const bestTime)
{
    if (bestTime <= 0)
    {
        Bsnprintf(buffer, bufferSize, "Best time: --:--");
        return;
    }

    Bsnprintf(buffer, bufferSize, "Best time: %d:%02d.%02d",
              bestTime / (REALGAMETICSPERSEC * 60),
              (bestTime / REALGAMETICSPERSEC) % 60,
              ((bestTime % REALGAMETICSPERSEC) * 33) / 10);
}

static void Menu_DrawReplayLevelPanelBackground(vec2_t const origin)
{
    Menu_BlackRectangle(origin.x + (20<<16), origin.y + (74<<16), 280<<16, 80<<16, 1|32);
}

static int32_t xdim_from_320_16(int32_t x);
static int32_t ydim_from_200_16(int32_t y);

static void Menu_DrawReplayLevelArrow(int32_t const x, int32_t const y, int32_t const direction)
{
    int32_t const z = 49152;
    int32_t const posx = tilesiz[SELECTDIR].y * z;
    int32_t const clipWidth = max<int32_t>((posx>>17)<<16, 14<<16);
    int32_t const clipLeft = x - (clipWidth>>1);
    int32_t const x1 = xdim_from_320_16(clipLeft);
    int32_t const y1 = ydim_from_200_16(y - (14<<16));
    int32_t const x2 = xdim_from_320_16(clipLeft + clipWidth);
    int32_t const y2 = ydim_from_200_16(y + (14<<16));
    int32_t const angle = direction < 0 ? 512 : 1536;
    int32_t const spriteX = direction < 0 ? clipLeft + posx : clipLeft + clipWidth - posx;

    rotatesprite_(spriteX, y, z, angle, SELECTDIR, Menu_CursorShade(), 0, 2|8|16, 0, 0, x1, y1, x2, y2);
}

static void Menu_DrawReplayLevelDetails(vec2_t const origin)
{
    if (g_replayLevelCount <= 0)
        return;

    int32_t const entryIndex = clamp<int32_t>(g_replayLevelSelectedIndex, 0, g_replayLevelCount - 1);
    int32_t const thumbX = 24;
    int32_t const thumbY = 78;
    int32_t const thumbW = 128;
    int32_t const thumbH = 72;
    int32_t const infoX = 166;
    int32_t const infoY = 82;

    Menu_DrawReplayLevelPanelBackground(origin);

    G_ScreenText(MF_Redfont.tilenum, origin.x + (160<<16), origin.y + (50<<16), MF_Redfont.zoom, 0, 0,
                 g_replayLevelNames[entryIndex], 0, MF_Redfont.pal_selected, g_textstat, 0,
                 MF_Redfont.emptychar.x, MF_Redfont.emptychar.y, MF_Redfont.between.x, MF_Redfont.between.y,
                 MF_Redfont.textflags | TEXT_XCENTER, 0, 0, xdim-1, ydim-1);

    if (g_replayLevelCount > 1)
    {
        int32_t const leftX = origin.x + (34<<16);
        int32_t const rightX = origin.x + (286<<16);
        int32_t const arrowY = origin.y + (50<<16);
        int32_t const rightArrowY = arrowY + (14<<16);
        int32_t const canMoveLeft = entryIndex > 0;
        int32_t const canMoveRight = entryIndex < g_replayLevelCount - 1;

        if (canMoveLeft)
            Menu_DrawReplayLevelArrow(leftX, arrowY, -1);
        if (canMoveRight)
            Menu_DrawReplayLevelArrow(rightX, rightArrowY, 1);

#if !defined EDUKE32_TOUCH_DEVICES
        if (MOUSEACTIVECONDITIONAL(!m_mousecaught && g_mouseClickState == MOUSE_RELEASED))
        {
            if (canMoveLeft && !Menu_MouseOutsideBounds(&m_mousepos, leftX - (14<<16), arrowY - (14<<16), 28<<16, 28<<16))
            {
                if (Menu_MoveReplayLevelSelection(-1))
                    S_PlaySound(KICK_HIT);
                m_mousecaught = 1;
            }
            else if (canMoveRight && !Menu_MouseOutsideBounds(&m_mousepos, rightX - (14<<16), rightArrowY - (14<<16), 28<<16, 28<<16))
            {
                if (Menu_MoveReplayLevelSelection(1))
                    S_PlaySound(KICK_HIT);
                m_mousecaught = 1;
            }
        }
#endif
    }

    Menu_DrawLevelThumbnail(origin.x + ((thumbX + (thumbW>>1))<<16), origin.y + ((thumbY + (thumbH>>1))<<16), thumbW,
                            g_replayLevelVolumes[entryIndex], g_replayLevelIndices[entryIndex]);

    char tempbuf[128];
    char const * const volumeName = g_volumeNames[g_replayLevelVolumes[entryIndex]];
    Bsnprintf(tempbuf, sizeof(tempbuf), "Episode: %s",
              volumeName != nullptr && volumeName[0] != '\0' ? localeLookup(volumeName) : "Unknown");
    mminitext(origin.x + (infoX<<16), origin.y + (infoY<<16), tempbuf, 0);

    Bsnprintf(tempbuf, sizeof(tempbuf), "Level %d", g_replayLevelIndices[entryIndex] + 1);
    mminitext(origin.x + (infoX<<16), origin.y + ((infoY + 12)<<16), tempbuf, 0);

    Bsnprintf(tempbuf, sizeof(tempbuf), "Secrets: %d/%d", g_replayLevelSecrets[entryIndex], g_replayLevelMaxSecrets[entryIndex]);
    mminitext(origin.x + (infoX<<16), origin.y + ((infoY + 24)<<16), tempbuf, 0);

    Menu_FormatReplayBestTime(tempbuf, sizeof(tempbuf), g_replayLevelBestTimes[entryIndex]);
    mminitext(origin.x + (infoX<<16), origin.y + ((infoY + 36)<<16), tempbuf, 0);

    if (!Menu_IsReplayLevelCurrent(entryIndex))
    {
        mminitext(origin.x + (infoX<<16), origin.y + ((infoY + 52)<<16), "Starting this level", 8);
        mminitext(origin.x + (infoX<<16), origin.y + ((infoY + 62)<<16), "loses current progress", 8);
    }
}

// A setup screen, in the 320x200 menu space: the map row (the first) at the top with the Levels arrows, a dark
// band with the map's picture on the left and the other rows on its right, and Start (the last) below the band.
enum
{
    LEVELSETUP_MAP_Y    = 48,  // centre of the map row
    LEVELSETUP_BAND_X   = 16,
    LEVELSETUP_BAND_Y   = 60,
    LEVELSETUP_BAND_H   = 104,
    LEVELSETUP_PIC_X    = 20,  // the picture, 16:9, centred in the band
    LEVELSETUP_PIC_W    = 144,
    LEVELSETUP_ROWS_X   = 186, // left edge of the other rows; their cursor goes between them and the picture
    LEVELSETUP_ROW_STEP = 17,  // from one row to the next; the rows are centred in the band
    LEVELSETUP_START_Y  = 176, // centre of Start
    LEVELSETUP_LEFT_X   = 29,  // the arrows
    LEVELSETUP_RIGHT_X  = 291,
};

// Puts the rows that are not hidden where the layout above wants them. Runs before each frame.
static void Menu_PlaceLevelSetupRows(MenuMenu_t * const menu, MenuEntry_t * const mapEntry, MenuEntry_t * const startEntry)
{
    MenuEntry_t *lastRow = nullptr;
    int32_t rowCount = 0, rowHeight = 0;

    for (int32_t i = 0; i < menu->numEntries; ++i)
    {
        MenuEntry_t * const entry = menu->entrylist[i];
        if (entry == nullptr || entry == mapEntry || entry == startEntry || (entry->flags & MEF_Hidden))
            continue;

        entry->format = &MEF_LevelSetupRow;
        rowHeight = entry->getHeight();
        lastRow = entry;
        ++rowCount;
    }

    int32_t const step = LEVELSETUP_ROW_STEP<<16;
    int32_t const rowsHeight = rowCount > 0 ? (rowCount - 1) * step + rowHeight : 0;
    int32_t const rowsTop = ((LEVELSETUP_BAND_Y + (LEVELSETUP_BAND_H>>1))<<16) - (rowsHeight>>1);
    int32_t const mapTop = (LEVELSETUP_MAP_Y<<16) - (mapEntry->getHeight()>>1);
    int32_t const mapBottom = mapTop + mapEntry->getHeight();
    int32_t const startTop = (LEVELSETUP_START_Y<<16) - (startEntry->getHeight()>>1);

    // An entry's indent and margin are scaled by its font's zoom; the value's place (the width) is not.
    int32_t const rowZoom = MF_LevelSetupRow.zoom;

    MMF_LevelSetup.pos.y = mapTop;
    MEF_LevelSetupRow.marginBottom = divscale16(step - rowHeight, rowZoom);
    MEF_LevelSetupRow.indent = MEF_LevelSetupLastRow.indent = divscale16((LEVELSETUP_ROWS_X - MENU_MARGIN_CENTER)<<16, rowZoom);
    MEF_LevelSetupRow.width = MEF_LevelSetupLastRow.width = (LEVELSETUP_ROWS_X - MENU_MARGIN_CENTER)<<16;

    if (lastRow == nullptr)
    {
        MEF_LevelSetupMap.marginBottom = divscale16(startTop - mapBottom, mapEntry->font->zoom);
        return;
    }

    lastRow->format = &MEF_LevelSetupLastRow;
    MEF_LevelSetupMap.marginBottom = divscale16(rowsTop - mapBottom, mapEntry->font->zoom);
    MEF_LevelSetupLastRow.marginBottom = divscale16(startTop - (rowsTop + rowsHeight), rowZoom);
}

// mapNum: volume * MAXLEVELS + level
static void Menu_DrawLevelSetup(vec2_t const origin, int32_t const mapNum)
{
    Menu_BlackRectangle(origin.x + (LEVELSETUP_BAND_X<<16), origin.y + (LEVELSETUP_BAND_Y<<16),
                        (320 - 2 * LEVELSETUP_BAND_X)<<16, LEVELSETUP_BAND_H<<16, 1|32);

    Menu_DrawLevelThumbnail(origin.x + ((LEVELSETUP_PIC_X + (LEVELSETUP_PIC_W>>1))<<16), origin.y + ((LEVELSETUP_BAND_Y + (LEVELSETUP_BAND_H>>1))<<16),
                            LEVELSETUP_PIC_W, mapNum / MAXLEVELS, mapNum % MAXLEVELS);

    Menu_DrawReplayLevelArrow(origin.x + (LEVELSETUP_LEFT_X<<16), origin.y + ((LEVELSETUP_MAP_Y - 7)<<16), -1);
    Menu_DrawReplayLevelArrow(origin.x + (LEVELSETUP_RIGHT_X<<16), origin.y + ((LEVELSETUP_MAP_Y + 7)<<16), 1);
}

// The Duke Match map row: the maps of the match rotation (the main game's, then the loaded add-on's), the best
// ones first, then the others of the loaded game or add-on. Only maps that are there to play.
static int32_t Menu_ListDukeMatchMaps(char const ** const names, int32_t * const values)
{
    int16_t rotation[MAXLEVELS];
    int32_t count = DukeMatch_Rotation(rotation, ARRAY_SIZE(rotation));

    for (int32_t i = 0; i < count; ++i)
    {
        names[i] = g_mapInfo[rotation[i]].name;
        values[i] = rotation[i];
    }

    int32_t const rotationCount = count;

    for (int32_t mapNum = 0; mapNum < g_volumeCnt * MAXLEVELS; ++mapNum)
    {
        auto const &mapInfo = g_mapInfo[mapNum];
        if (mapInfo.filename == nullptr || mapInfo.name == nullptr || mapInfo.name[0] == '\0')
            continue;

        int32_t listed = 0;
        for (int32_t i = 0; i < rotationCount; ++i)
            listed |= values[i] == mapNum;
        if (listed)
            continue;

        // An add-on also defines the main game's maps.
        int32_t const volumeNum = mapNum / MAXLEVELS;
        if ((g_addonNum == ADDON_DUKEDC && Bstrstr(mapInfo.filename, "DUKEDC") == nullptr)
            || (g_addonNum == ADDON_NWINTER && (volumeNum != 1 || mapNum % MAXLEVELS > 7))
            || (g_addonNum == ADDON_CARIBBEAN && Bstrstr(mapInfo.filename, "VACA") == nullptr))
            continue;

        buildvfs_kfd const file = kopen4loadfrommod(mapInfo.filename, 0);
        if (file == buildvfs_kfd_invalid)
            continue;
        kclose(file);

        names[count] = mapInfo.name;
        values[count++] = mapNum;
    }

    if (count == 0)
    {
        names[0] = s_Undefined;
        values[count++] = 0;
    }

    return count;
}

static int32_t Menu_ListSurvivalMaps(char const ** const names, int32_t * const values)
{
    int32_t count = 0;

    for (; count < (int32_t)ARRAY_SIZE(MEOSV_SURVIVALSETUP_MAP) && Survival_Level(count) >= 0; ++count)
    {
        values[count] = Survival_Level(count);
        names[count] = g_mapInfo[values[count]].name;
    }

    return count;
}

// A setup screen opens: a row whose choice is not in its list (a map of another game, say) gets the first one,
// and from the pause menu of a game for more players it is for as many.
static void Menu_CheckLevelSetupRows(MenuMenu_t const * const menu, int32_t * const players)
{
    if ((g_player[myconnectindex].ps->gm & MODE_GAME) && Menu_GetCurrentLocalPlayerCount() > 1)
        *players = Menu_GetCurrentLocalPlayerCount();

    for (int32_t i = 0; i < menu->numEntries; ++i)
    {
        if (menu->entrylist[i]->type != Option)
            continue;

        auto const object = (MenuOption_t *)menu->entrylist[i]->entry;
        int32_t const * const values = object->options->optionValues;
        int32_t option = 0;

        while (option < object->options->numOptions && *object->data != (values ? values[option] : option))
            ++option;

        if (option == object->options->numOptions)
            *object->data = values ? values[0] : 0;
    }
}

static MenuID_t g_setupAfterGame = MENU_NULL;

// A Duke Match or Survival game ends for good: instead of the title comes its setup screen, with the map
// played last and the players who are in the game now.
void Menu_SetupAfterGame(MenuID_t const menuID)
{
    if (menuID == MENU_DUKEMATCHSETUP)
    {
        ud.config.DukeMatchMap = g_dukeMatchOptions.level;
        ud.config.DukeMatchPlayers = Menu_GetCurrentLocalPlayerCount();
    }
    else
    {
        ud.config.SurvivalMap = g_survivalOptions.level;
        ud.config.SurvivalPlayers = Menu_GetCurrentLocalPlayerCount();
    }

    g_setupAfterGame = menuID;
    g_noLogo = 1;
}

// The game is back in its menus. The cursor is on Start, but a button pressed to leave the results must not
// start another game.
void Menu_OpenSetupAfterGame(void)
{
    MenuID_t const menuID = g_setupAfterGame;
    if (menuID == MENU_NULL)
        return;

    g_setupAfterGame = MENU_NULL;
    Menu_ResetPendingSimpleGameState(true);
    g_forceSimpleGameModeDefault = false;
    g_simplePendingGameMode = menuID == MENU_DUKEMATCHSETUP ? MENU_SIMPLE_GAMEMODE_DUKEMATCH : MENU_SIMPLE_GAMEMODE_SURVIVAL;

    S_PlaySpecialMusicOrNothing(MUS_INTRO);
    Menu_Open(myconnectindex);
    Menu_Change(menuID);
    if (g_currentMenu != menuID)
        return;

    auto const menu = (MenuMenu_t *)m_currentMenu->object;
    menu->currentEntry = menu->numEntries - 1;
    g_levelSetupStartClock = (int32_t)timerGetTicks() + 1000;
    Menu_SettingsChanged();
}

static int32_t Menu_FindFirstLevelWithFilename(char const * const needle, int32_t * const volume, int32_t * const level)
{
    if (needle == nullptr || volume == nullptr || level == nullptr)
        return 0;

    for (int volumeIndex = 0; volumeIndex < g_volumeCnt; ++volumeIndex)
    {
        for (int levelIndex = 0; levelIndex < MAXLEVELS; ++levelIndex)
        {
            auto const &mapInfo = g_mapInfo[volumeIndex * MAXLEVELS + levelIndex];
            if (mapInfo.filename != nullptr && Bstrstr(mapInfo.filename, needle) != nullptr)
            {
                *volume = volumeIndex;
                *level = levelIndex;
                return 1;
            }
        }
    }

    return 0;
}

static void Menu_SelectFirstEpisodeOfCurrentContent(void)
{
    int32_t volume = 0;
    int32_t level = 0;

    switch (g_addonNum)
    {
    case ADDON_DUKEDC:
        if (!Menu_FindFirstLevelWithFilename("DUKEDC1", &volume, &level))
            volume = min<int32_t>(2, max<int32_t>(g_volumeCnt - 1, 0));
        break;

    case ADDON_NWINTER:
        volume = min<int32_t>(1, max<int32_t>(g_volumeCnt - 1, 0));
        level = 0;
        break;

    case ADDON_CARIBBEAN:
        Menu_FindFirstLevelWithFilename("VACA1", &volume, &level);
        break;

    default:
        break;
    }

    g_simplePendingVolume = volume;
    g_simplePendingLevel = level;
    Menu_PopulateSimpleLevelMenu(g_simplePendingVolume);

    if (!g_developerMode && g_maxDefinedSkill == 0)
    {
        Menu_CommitPendingSimpleGameState();
        Menu_StartGameWithoutSkill();
    }
}

static void Menu_PlayFirstAvailableRelaunchMusic(void)
{
    for (int32_t i = 0; i < MUS_FIRST_SPECIAL; ++i)
    {
        if (g_mapInfo[i].musicfn == nullptr)
            continue;

        S_PlayLevelMusicOrNothing(i);
        if (g_musicSize > 0)
            return;
    }
}

static void Menu_RestartMusicAfterAddonRelaunch(void)
{
    if (!ud.config.MusicToggle)
        return;

    if (g_player[myconnectindex].ps->gm & MODE_GAME)
    {
        if (g_musicSize == 0)
            S_RestartMusic();
    }
    else if (g_mapInfo[MUS_INTRO].musicfn != nullptr)
        S_PlaySpecialMusicOrNothing(MUS_INTRO);

    if (g_musicSize == 0)
        Menu_PlayFirstAvailableRelaunchMusic();

    S_PauseMusic(false);
}

void Menu_ResumeNewGameAfterAddonRelaunch(int32_t const gameMode, int32_t const playerCount, int32_t const volumeNum,
                                          int32_t const levelNum, int32_t const skillNum)
{
    int32_t const directStart = skillNum >= 0;
    g_noLogo = directStart ? 1 : 0;
    g_noLogoAnim = directStart ? 1 : 0;
    g_forceSimpleGameModeDefault = false;
    g_simplePendingGameMode = clamp(gameMode, MENU_SIMPLE_GAMEMODE_SINGLE, MENU_SIMPLE_GAMEMODE_DUKEMATCH);
    g_simplePendingAddon = g_addonNum;
    g_simplePendingLocalPlayerCount = Menu_ClampLocalPlayerCount(playerCount);
    g_simplePendingVolume = volumeNum;
    g_simplePendingLevel = levelNum;
    g_forceCommitPendingSimpleGameState = true;

    bool const showUserMap = Menu_GetPendingSimpleGameMode() != MENU_SIMPLE_GAMEMODE_DUKEMATCH;
    Menu_UpdateEpisodeMenu(showUserMap);
    M_EPISODE.currentEntry = Menu_GetActiveContentEntryIndex();

    if (g_simplePendingVolume < 0 || g_simplePendingLevel < 0)
        Menu_SelectFirstEpisodeOfCurrentContent();
    else
        Menu_PopulateSimpleLevelMenu(g_simplePendingVolume);

    if (directStart)
    {
        g_player[myconnectindex].ps->gm &= ~MODE_MENU;
        Menu_CommitPendingSimpleGameState();
        Menu_StartConfiguredGame(clamp(skillNum, 0, max<int32_t>(g_maxDefinedSkill - 1, 0)), Menu_GetSkillSound(skillNum));
        for (int playerNum = 0; playerNum < MAXPLAYERS; ++playerNum)
            if (g_player[playerNum].ps != nullptr)
                g_player[playerNum].ps->gm &= ~(MODE_MENU | MODE_TYPE);
        ud.pause_on = 0;
        ud.warp_on = 2;
        I_ClearAllInput();
        Menu_RestartMusicAfterAddonRelaunch();
        return;
    }

    if (g_player[myconnectindex].ps->gm & MODE_GAME)
    {
        Menu_RestartMusicAfterAddonRelaunch();
        return;
    }

    MenuID_t const nextMenu = Menu_GetPostEpisodeSimpleNewGameMenu();
    if (nextMenu != MENU_NULL)
    {
        Menu_Open(myconnectindex);
        Menu_Change(nextMenu);
        Menu_RestartMusicAfterAddonRelaunch();
    }
}

// The add-on asked for in the command line is not there: tell the player which file is missing.
void Menu_ShowMissingAddon(int32_t const addonNum)
{
    for (int32_t i = 0; i < MENU_ADDON_EPISODE_COUNT; ++i)
        if (Menu_AddonEpisodes[i].addonNum == addonNum)
        {
            g_addonEpisodeAvailable[i] = 0;
            Menu_SetAddonEpisodeMessage(i);
            Menu_Open(myconnectindex);
            Menu_Change(MENU_ADDONMESSAGE);
        }
}

void M_UpdateDeveloperModeToggle(void)
{
    uint32_t const developerModeButtons = (1u << CONTROLLER_BUTTON_LEFTSTICK) | (1u << CONTROLLER_BUTTON_RIGHTSTICK);
    int32_t comboHeld = KB_KeyPressed(sc_A) && KB_KeyPressed(sc_L);

    int32_t const gamepadCount = joyGetConnectedGamepadCount();
    for (int32_t gamepadIndex = 0; gamepadIndex < gamepadCount; ++gamepadIndex)
    {
        gamepadstate_t state {};
        if (joyGetGamepadState(gamepadIndex, &state) == 0 && (state.buttons & developerModeButtons) == developerModeButtons)
        {
            comboHeld = 1;
            break;
        }
    }

    if (comboHeld && !g_developerModeToggleHeld)
    {
        g_developerMode = !g_developerMode;
        MEO_EPISODE.linkID = Menu_GetPostEpisodeSimpleNewGameMenu();
        S_PlaySound(g_developerMode ? PISTOL_BODYHIT : EXITMENUSOUND);
        KB_ClearKeyDown(sc_A);
        KB_ClearKeyDown(sc_L);
    }

    g_developerModeToggleHeld = comboHeld;
}

static int32_t Menu_GetSelectedSimpleLevel(void)
{
    if (M_LEVELSELECT.currentEntry < 0 || M_LEVELSELECT.currentEntry >= M_LEVELSELECT.numEntries)
        return 0;

    return g_simpleLevelIndices[M_LEVELSELECT.currentEntry];
}

static void Menu_ApplySimpleGameMode(int32_t const mode)
{
    DukeMatch_EndForMenu("a new game");
    Survival_EndForMenu("a new game");

    int const localPlayerCount = mode == MENU_SIMPLE_GAMEMODE_SINGLE ? 1 : Menu_GetPendingLocalPlayerCount();

    if (mode == MENU_SIMPLE_GAMEMODE_SINGLE)
        G_SetActiveSplitScreenPlayerCount(1);
    else
    {
        G_SetConfiguredSplitScreenPlayerCount(localPlayerCount);
        G_SetActiveSplitScreenPlayerCount(localPlayerCount);
    }

    g_mostConcurrentPlayers = localPlayerCount;
    ud.multimode = localPlayerCount;
    ud.m_volume_number = 0;
    ud.m_level_number = 0;
    ud.m_monsters_off = ud.monsters_off = 0;
    ud.m_respawn_monsters = 0;
    ud.m_respawn_items = 0;
    ud.m_respawn_inventory = 0;
    ud.m_marker = 0;
    boardfilename[0] = 0;
    currentboardfilename[0] = 0;

    switch (mode)
    {
    case MENU_SIMPLE_GAMEMODE_COOPERATIVE:
        ud.m_coop = 1;
        break;

    case MENU_SIMPLE_GAMEMODE_DUKEMATCH:
        ud.m_coop = 0;
        ud.m_marker = 1;
        ud.m_respawn_items = 1;
        ud.m_respawn_inventory = 1;
        break;

    default:
        ud.m_coop = 1;
        break;
    }

    ud.ffire = ud.m_ffire;
    ud.weaponsharing = ud.m_weaponsharing;
}

static int32_t Menu_GetSkillSound(int32_t const skillIndex)
{
    switch (skillIndex)
    {
    case 0:
        return JIBBED_ACTOR6;
    case 1:
        return BONUS_SPEECH1;
    case 2:
        return DUKE_GETWEAPON2;
    case 3:
        return JIBBED_ACTOR5;
    default:
        return PISTOL_BODYHIT;
    }
}

// The device that starts or loads a game is player 1's. playerMask: the players of that game.
static void Menu_AssignStartingInputToPlayer(uint32_t const playerMask)
{
    int32_t const startingInput = I_TakeStartingInput();
    int32_t const oldInput = G_GetSplitScreenPlayerInput(myconnectindex);
    int32_t const gamepadIndex = G_GetSplitScreenInputGamepadIndex(startingInput);
    bool const onePlayer = (playerMask & (playerMask - 1)) == 0;

    // In the pause menu of a game for more players it may be anybody.
    if (startingInput == SPLITSCREEN_INPUT_NONE || (!onePlayer && (g_player[myconnectindex].ps->gm & MODE_GAME)))
        return;

    // Several players started with the keyboard: player 1 keeps a pad that works.
    if (gamepadIndex < 0 && !onePlayer && !G_SplitScreenPlayerNeedsInput(myconnectindex))
        return;

    if (startingInput != oldInput)
    {
        // Whoever had this pad gets player 1's old one. The keyboard is left for those who find no pad.
        int32_t const owner = G_GetSavedSplitScreenInputOwner(startingInput);
        if (owner > 0 && (playerMask & (1u << owner)) && G_GetSplitScreenInputGamepadIndex(oldInput) >= 0)
            ud.config.SplitScreenPlayerInput[owner] = oldInput;

        G_ChooseSplitScreenInput(myconnectindex, startingInput, "started the game");
        G_RebuildActiveInputs();
    }

    if (gamepadIndex >= 0)
        joySetPrimaryGamepadIndex(gamepadIndex);
}

static uint32_t Menu_GetPlayerMask(int32_t const playerCount)
{
    return (1u << clamp<int32_t>(playerCount, 1, MAXSPLITSCREENCONTROLLERS)) - 1;
}

static uint32_t Menu_GetSavePlayerMask(savebrief_t const &sv)
{
    savehead_t header {};
    if (sv.isValid() && G_LoadSaveHeaderNew(sv.path, &header) == 0 && header.numplayers > 0)
        return header.getPlayerMask();

    return G_GetActiveSplitScreenPlayerMask();
}

static int32_t Menu_RelaunchPendingAddonNewGame(int32_t const skillIndex)
{
    int32_t const pendingAddon = Menu_GetPendingAddon();
    if (pendingAddon == g_addonNum)
        return 0;

    Menu_AssignStartingInputToPlayer(Menu_GetPlayerMask(Menu_GetPendingSimpleGameMode() == MENU_SIMPLE_GAMEMODE_SINGLE ? 1 : Menu_GetPendingLocalPlayerCount()));

    char extraArgs[160];
    Bsnprintf(extraArgs, sizeof(extraArgs), "-splitscreennewgame %d %d %d %d %d %d",
              Menu_GetPendingSimpleGameMode(),
              Menu_GetPendingLocalPlayerCount(),
              ud.config.SplitScreenSeparateKeyboardMouse != 0,
              max<int32_t>(g_simplePendingVolume, 0),
              max<int32_t>(g_simplePendingLevel, 0),
              skillIndex);

    G_WriteSplitScreenRelaunchNewGameState(pendingAddon,
                                           Menu_GetPendingSimpleGameMode(),
                                           Menu_GetPendingLocalPlayerCount(),
                                           ud.config.SplitScreenSeparateKeyboardMouse,
                                           g_simplePendingVolume,
                                           g_simplePendingLevel,
                                           skillIndex);

    if (Menu_RelaunchWithAddon(pendingAddon, extraArgs))
        return 1;

    Bstrcpy(apStrings[QUOTE_RESERVED4], "Could not restart DukeSplitScreen");
    P_DoQuote(QUOTE_RESERVED4, g_player[myconnectindex].ps);
    return 1;
}

static void Menu_StartConfiguredGame(int32_t const skillIndex, int32_t const skillSound)
{
    ud.m_player_skill = skillIndex + 1;
    ud.skill_voice = S_PlaySound(skillSound);
    ud.m_respawn_monsters = (skillIndex == 3);
    ud.m_monsters_off = ud.monsters_off = 0;
    ud.multimode = Menu_GetCurrentLocalPlayerCount();
    Menu_AssignStartingInputToPlayer(G_GetActiveSplitScreenPlayerMask());
    M_ResetReplayCampaignProgress();
    G_NewGame_EnterLevel();
}

static void Menu_StartDukeMatchGame(void)
{
    auto const &config = ud.config;
    dukematch_options_t options = { config.DukeMatchPlayers, config.DukeMatchBots, config.DukeMatchBotSkill, config.DukeMatchType, -1, config.DukeMatchMap };

    if (options.type == DM_TYPE_TIMELIMIT)
        options.limit = config.DukeMatchTimeLimit;
    else if (options.type == DM_TYPE_FRAGLIMIT)
        options.limit = config.DukeMatchFragLimit;
    else if (options.type == DM_TYPE_SURVIVOR)
        options.limit = config.DukeMatchLives;

    Menu_SettingsChanged();
    Menu_AssignStartingInputToPlayer(Menu_GetPlayerMask(options.humans));
    DukeMatch_StartMatch(options);
}

static void Menu_StartSurvivalGame(void)
{
    g_survivalOptions = { ud.config.SurvivalPlayers, ud.config.SurvivalMap, ud.config.SurvivalDifficulty, ud.config.SurvivalFriendlyFire, 1 };

    Menu_SettingsChanged();
    Menu_AssignStartingInputToPlayer(Menu_GetPlayerMask(g_survivalOptions.players));
    Survival_StartGame();
}

static void Menu_StartGameWithoutSkill(void)
{
    if (Menu_RelaunchPendingAddonNewGame(M_SKILL.currentEntry))
        return;

    Menu_StartConfiguredGame(M_SKILL.currentEntry, PISTOL_BODYHIT);
}

static void Menu_StartReplayLevel(void)
{
    if (g_replayLevelCount <= 0)
        return;

    int32_t const entryIndex = clamp<int32_t>(g_replayLevelSelectedIndex, 0, g_replayLevelCount - 1);
    if (Menu_IsReplayLevelCurrent(entryIndex))
        return;

    ud.m_volume_number = ud.volume_number = g_replayLevelVolumes[entryIndex];
    ud.m_level_number = ud.level_number = g_replayLevelIndices[entryIndex];
    ud.m_player_skill = max<int32_t>(ud.player_skill, 1);
    ud.m_coop = ud.coop;
    ud.m_ffire = ud.ffire;
    ud.m_weaponsharing = ud.weaponsharing;

    Menu_AssignStartingInputToPlayer(G_GetActiveSplitScreenPlayerMask());
    Menu_Change(MENU_CLOSE);
    G_NewGame_EnterLevel();
}

static void Menu_DoCheat(int32_t cheatID)
{
    if (numplayers != 1 || !(g_player[myconnectindex].ps->gm & MODE_GAME))
        return;

    osdcmd_cheatsinfo_stat.cheatnum = cheatID;
}

static int32_t Menu_Cheat_Warp(char const * const numbers)
{
    if (numplayers != 1 || !(g_player[myconnectindex].ps->gm & MODE_GAME))
        return 0;

    if (numbers == NULL || !numbers[0] || !numbers[1] || (VOLUMEALL && !numbers[2]))
        return 1;

    if (VOLUMEALL)
    {
        osdcmd_cheatsinfo_stat.volume = numbers[0] - '0';
        osdcmd_cheatsinfo_stat.level = (numbers[1] - '0')*10+(numbers[2]-'0');
    }
    else
    {
        osdcmd_cheatsinfo_stat.volume =  numbers[0] - '0';
        osdcmd_cheatsinfo_stat.level =  numbers[1] - '0';
    }

    osdcmd_cheatsinfo_stat.volume--;
    osdcmd_cheatsinfo_stat.level--;

    if ((VOLUMEONE && osdcmd_cheatsinfo_stat.volume > 0) || osdcmd_cheatsinfo_stat.volume > g_volumeCnt-1 ||
            osdcmd_cheatsinfo_stat.level >= MAXLEVELS || g_mapInfo[osdcmd_cheatsinfo_stat.volume *MAXLEVELS+osdcmd_cheatsinfo_stat.level].filename == NULL)
        return 1;

    osdcmd_cheatsinfo_stat.cheatnum = CHEAT_SCOTTY;

    return 0;
}

static int32_t Menu_Cheat_Skill(char const * const number)
{
    if (numplayers != 1 || !(g_player[myconnectindex].ps->gm & MODE_GAME))
        return 0;

    if (number == NULL || !number[0])
        return 1;

    osdcmd_cheatsinfo_stat.volume = number[0] - '1';

    osdcmd_cheatsinfo_stat.cheatnum = CHEAT_SKILL;

    return 0;
}

static void Menu_RefreshSoundProperties()
{
    ud.config.MixRate     = FX_MixRate;
    ud.config.MusicDevice = MIDI_GetDevice();

#if !defined(EDUKE32_RETAIL_MENU) && defined (__linux__)
    MEOS_SOUND_ALSADEVICE.numOptions = 0;
    alsadevices = ALSADrv_MIDI_ListPorts();
    if (alsadevices.size() == 0)
        alsadevices = { alsa_mididevinfo_t("No Devices Found", 0, 0) };
    for (alsa_mididevinfo_t &device : alsadevices)
    {
        MEOSN_SOUND_ALSADEVICE[MEOS_SOUND_ALSADEVICE.numOptions] = device.name;

        if (device.clntid == ALSA_ClientID && device.portid == ALSA_PortID)
            alsadevice = MEOS_SOUND_ALSADEVICE.numOptions;

        MEOS_SOUND_ALSADEVICE.numOptions += 1;
    }
#endif
    soundrate    = ud.config.MixRate;
    soundvoices  = ud.config.NumVoices;
    musicdevice  = ud.config.MusicDevice;
    opl3stereo   = AL_Stereo;
#ifdef FORMAT_UPGRADE_ELIGIBLE
    extmusic     = g_maybeUpgradeMusic;
#endif
}

// Ends the game, for the title screen or the setup screen of its mode.
static void Menu_QuitToTitle(void)
{
    g_noLogo = 0;
    g_noLogoAnim = 0;

    if (g_dukeMatchMode)
        Menu_SetupAfterGame(MENU_DUKEMATCHSETUP);
    else if (g_survivalMode)
        Menu_SetupAfterGame(MENU_SURVIVALSETUP);

    Survival_EndForMenu("back to the title");
    g_player[myconnectindex].ps->gm = MODE_DEMO;
    if (ud.recstat == 1)
        G_CloseDemoWrite();
    Menu_ResetTitleScreenTiles();
    M_MAIN_INGAME.currentEntry = 0;  // the next game's pause menu: not on Main Menu, which ends it at once
}

/*
Functions where a "newValue" or similar is passed are run *before* the linked variable is actually changed.
That way you can compare the new and old values and potentially block the change.
*/
static void Menu_EntryLinkActivate(MenuEntry_t *entry)
{
    if (entry->type == Link)
    {
        auto const * const link = (MenuLink_t const *)entry->entry;
        if (link->linkID == MENU_SAVE && g_player[myconnectindex].ps != nullptr
            && (g_player[myconnectindex].ps->gm & MODE_GAME)
            && sprite[g_player[myconnectindex].ps->i].extra > 0)
            G_CaptureSaveShot(65536);
    }

    // Quit on the title screen goes on to MENU_QUIT, which asks first. So does a Survival game.
    if (entry == &ME_MAIN_QUITGAME && !g_survivalMode)
        G_GameExit();

    if (entry == &ME_MAIN_QUITTOTITLE && !g_survivalMode)
        Menu_QuitToTitle();

    if (entry == &ME_MAIN_NEWGAME || entry == &ME_MAIN_NEWGAME_INGAME)
    {
        g_forceSimpleGameModeDefault = true;
        Menu_ResetPendingSimpleGameState(true);
    }

    switch (g_currentMenu)
    {
    case MENU_GAMEMODE:
        g_simplePendingGameMode = M_GAMEMODE.currentEntry;
        g_simplePendingVolume = 0;
        g_simplePendingLevel = 0;
        break;

    case MENU_PLAYERCOUNT:
        g_simplePendingLocalPlayerCount = M_PLAYERCOUNT.currentEntry + 2;
        break;

    case MENU_DUKEMATCHSETUP:
        if (entry == &ME_DUKEMATCHSETUP_START && (int32_t)timerGetTicks() >= g_levelSetupStartClock)
            Menu_StartDukeMatchGame();
        break;

    case MENU_SURVIVALSETUP:
        if (entry == &ME_SURVIVALSETUP_START && (int32_t)timerGetTicks() >= g_levelSetupStartClock)
            Menu_StartSurvivalGame();
        break;

    case MENU_EPISODE:
    {
        if (entry == &ME_EPISODE_BASEGAME)
        {
            g_simplePendingAddon = ADDON_NONE;

            if (g_addonNum == ADDON_NONE)
            {
                Menu_SelectFirstEpisodeOfCurrentContent();
            }
            else
            {
                g_simplePendingVolume = -1;
                g_simplePendingLevel = -1;
            }
            break;
        }

        if (entry != &ME_EPISODE_USERMAP)
        {
            g_simplePendingVolume = M_EPISODE.currentEntry;
            g_simplePendingLevel = 0;
            Menu_PopulateSimpleLevelMenu(g_simplePendingVolume);

            if (!g_developerMode && g_maxDefinedSkill == 0)
            {
                Menu_CommitPendingSimpleGameState();
                Menu_StartGameWithoutSkill();
            }
        }
        break;
    }

    case MENU_EXTRACONTENT:
    {
        int32_t const addonIndex = Menu_GetAddonEpisodeIndex(entry);
        if (addonIndex < 0)
            break;

        if (!g_addonEpisodeAvailable[addonIndex])
        {
            Menu_SetAddonEpisodeMessage(addonIndex);
            break;
        }

        g_simplePendingAddon = Menu_AddonEpisodes[addonIndex].addonNum;

        if (g_addonNum != Menu_AddonEpisodes[addonIndex].addonNum)
        {
            g_simplePendingVolume = -1;
            g_simplePendingLevel = -1;
            break;
        }

        Menu_SelectFirstEpisodeOfCurrentContent();
        break;
    }

    case MENU_LEVELSELECT:
        g_simplePendingLevel = Menu_GetSelectedSimpleLevel();

        if (g_maxDefinedSkill == 0)
        {
            Menu_CommitPendingSimpleGameState();
            Menu_StartGameWithoutSkill();
        }
        break;

    case MENU_NEWGAMECUSTOM:
        ud.returnvar[0] = -1;
        VM_OnEventWithReturn(EVENT_NEWGAMECUSTOM, -1, myconnectindex, M_NEWGAMECUSTOM.currentEntry);
        break;

    case MENU_NEWGAMECUSTOMSUB:
        ud.returnvar[0] = M_NEWGAMECUSTOMSUB.currentEntry;
        ud.returnvar[1] = -1;
        VM_OnEventWithReturn(EVENT_NEWGAMECUSTOM, -1, myconnectindex, M_NEWGAMECUSTOM.currentEntry);
        break;

    case MENU_NEWGAMECUSTOML3:
        ud.returnvar[0] = M_NEWGAMECUSTOMSUB.currentEntry;
        ud.returnvar[1] = M_NEWGAMECUSTOML3.currentEntry;
        ud.returnvar[2] = -1;
        VM_OnEventWithReturn(EVENT_NEWGAMECUSTOM, -1, myconnectindex, M_NEWGAMECUSTOM.currentEntry);
        break;

    case MENU_SKILL:
    {
        int32_t const skillsound = Menu_GetSkillSound(M_SKILL.currentEntry);

        if (Menu_RelaunchPendingAddonNewGame(M_SKILL.currentEntry))
            break;

        if (g_forceCommitPendingSimpleGameState || Menu_HaveSimpleNewGameFlow(g_previousMenu) || g_previousMenu == MENU_USERMAP)
            Menu_CommitPendingSimpleGameState();

        Menu_StartConfiguredGame(M_SKILL.currentEntry, skillsound);
        break;
    }

    case MENU_JOYSTICKAXES:
    {
        auto analogAxes        = Menu_GetSelectedJoystickAnalogueAxes();
        auto analogInvert      = Menu_GetSelectedJoystickAnalogueInvert();
        auto analogDead        = Menu_GetSelectedJoystickAnalogueDead();
        auto analogSaturate    = Menu_GetSelectedJoystickAnalogueSaturate();
        auto analogSensitivity = Menu_GetSelectedJoystickAnalogueSensitivity();
        auto digitalFunctions  = Menu_GetSelectedJoystickDigitalFunctions();

        M_JOYSTICKAXIS.title = joyGetName(0, M_JOYSTICKAXES.currentEntry);
        MEO_JOYSTICKAXIS_ANALOG.data = &analogAxes[M_JOYSTICKAXES.currentEntry];
        MEO_JOYSTICKAXIS_INVERT.data = &analogInvert[M_JOYSTICKAXES.currentEntry];
        MEO_JOYSTICKAXIS_DEAD.variable = &analogDead[M_JOYSTICKAXES.currentEntry];
        MEO_JOYSTICKAXIS_SATU.variable = &analogSaturate[M_JOYSTICKAXES.currentEntry];
        MEO_JOYSTICKAXIS_SENSITIVITY.variable = &analogSensitivity[M_JOYSTICKAXES.currentEntry];
        MEO_JOYSTICKAXIS_DIGITALNEGATIVE.data = &digitalFunctions[M_JOYSTICKAXES.currentEntry][0];
        MEO_JOYSTICKAXIS_DIGITALPOSITIVE.data = &digitalFunctions[M_JOYSTICKAXES.currentEntry][1];
        MEO_JOYSTICKAXIS_TRIGGERFUNCTION.data = MEO_JOYSTICKAXIS_DIGITALPOSITIVE.data;
        break;
    }

    case MENU_CHEATS:
    {
        const int32_t cheatFuncID = M_CHEATS.currentEntry - 1;
        switch (cheatFuncID)
        {
            case -1:
            case CHEATFUNC_WARP:
            case CHEATFUNC_SKILL:
                break;
            default:
                Menu_DoCheat(CheatFunctionIDs[cheatFuncID]);
                break;
        }
        break;
    }

    default:
        break;
    }

    if (entry == &ME_VIDEOSETUP_APPLY)
    {
        resolution_t p = { xres, yres, fullscreen, bpp, 0 };
        int32_t prend = videoGetRenderMode();
        int32_t pvsync = vsync;
        int pborderless = r_borderless;

        resolution_t n = { resolution[newresolution].xdim, resolution[newresolution].ydim,
                           (resolution[newresolution].flags & RES_FS) ? newfullscreen : 0,
                           (newrendermode == REND_CLASSIC) ? 8 : resolution[newresolution].bppmax, 0 };

        if (r_borderless != newborderless)
            videoResetMode();

        r_displayindex = newdisplayindex;
        r_borderless = newborderless;

        if (videoSetGameMode(n.flags, n.xdim, n.ydim, n.bppmax, upscalefactor) < 0)
        {
            r_borderless = pborderless;

            if (videoSetGameMode(p.flags, p.xdim, p.ydim, p.bppmax, upscalefactor) < 0)
            {
                videoSetRenderMode(prend);
                G_GameExit("Failed restoring old video mode.");
            }
            else
            {
                onvideomodechange(p.bppmax > 8);
                vsync = videoSetVsync(pvsync);
            }
        }
        else
        {
            videoSetRenderMode(newrendermode);
            vsync = videoSetVsync(newvsync);
            onvideomodechange(n.bppmax > 8);
        }

        newmaxfps = r_maxfps = newmaxfps > 0 ? clamp(newmaxfps, 30, 1000) : newmaxfps;
        g_frameDelay = calcFrameDelay(r_maxfps);
        g_restorePalette = -1;
        G_UpdateScreenArea();
        ud.setup.fullscreen = fullscreen;
        ud.setup.xdim = xres;
        ud.setup.ydim = yres;
        ud.setup.bpp = bpp;
        Menu_SettingsChanged();
    }
    else if (entry == &ME_SOUND_RESTART)
    {
        songposition pos = {};

        if (MusicIsWaveform)
            MV_GetPosition(MusicVoice, (int *)&pos.tick);
        else
            MUSIC_GetSongPosition(&pos);

        if (ud.config.MixRate != soundrate || ud.config.NumVoices != soundvoices
#ifdef __linux__
            || (musicdevice == ASS_ALSA && (size_t)alsadevice < alsadevices.size() &&
                (ALSA_ClientID != alsadevices[alsadevice].clntid || ALSA_PortID != alsadevices[alsadevice].portid))
#endif
        )
        {
            S_MusicShutdown();
            S_SoundShutdown();

#ifdef __linux__
            ALSA_ClientID = alsadevices[alsadevice].clntid;
            ALSA_PortID = alsadevices[alsadevice].portid;
#endif
            ud.config.MixRate = soundrate;
            ud.config.NumVoices = soundvoices;

            S_SoundStartup();
            S_MusicStartup();

            S_ClearSoundLocks();
        }

        if (ud.config.MusicToggle)
        {
            int const needsReInit = (ud.config.MusicDevice != musicdevice || (musicdevice == ASS_SF2 && Bstrcmp(SF2_BankFile, sf2bankfile))
#ifdef __linux__
                || (musicdevice == ASS_ALSA && (size_t)alsadevice < alsadevices.size() &&
                    (ALSA_ClientID != alsadevices[alsadevice].clntid || ALSA_PortID != alsadevices[alsadevice].portid))
#endif
            );
#ifdef FORMAT_UPGRADE_ELIGIBLE
            int const musicdirsToggleUsed = (g_maybeUpgradeMusic != extmusic);
            g_maybeUpgradeMusic = extmusic;
#endif
            AL_Stereo = opl3stereo;
            Bstrcpy(SF2_BankFile, sf2bankfile);

            if (needsReInit)
            {
                S_MusicShutdown();
                ud.config.MusicDevice = musicdevice;
                S_MusicStartup();
            }

            S_RestartMusic();

#ifdef FORMAT_UPGRADE_ELIGIBLE
            if (!musicdirsToggleUsed)
#endif
            {
                if (MusicIsWaveform)
                    MV_SetPosition(MusicVoice, (int)pos.tick);
                else
                    MUSIC_SetSongPosition(pos.measure, pos.beat, pos.tick);
            }
        }

        Menu_RefreshSoundProperties();
        Menu_SettingsChanged();
    }
    else if (entry == &ME_SAVESETUP_CLEANUP)
    {
        g_oldSaveCnt = G_CountOldSaves();
        Menu_Change(MENU_SAVECLEANVERIFY);
    }
#ifdef EDUKE32_STANDALONE
    else if (entry == &ME_SAVESETUP_RESETSTATS)
        Menu_Change(MENU_RESETSTATSVERIFY);
#endif
    else if (entry == &ME_NETHOST_LAUNCH)
    {
        // master does whatever it wants
        if (g_netServer)
        {
            Net_FillNewGame(&pendingnewgame, 1);
            Net_StartNewGame();
            Net_SendNewGame(1, NULL);
        }
        else if (G_HaveSplitScreen() && !g_netClient)
        {
            Net_FillNewGame(&pendingnewgame, 1);
            Net_StartNewGame();
        }
        else if (voting == -1)
        {
            Net_SendMapVoteInitiate();
            Menu_Change(MENU_NETWAITVOTES);
        }
    }
}

static int32_t Menu_EntryOptionModify(MenuEntry_t *entry, int32_t newOption)
{
    int32_t x;
    auto ps = g_player[myconnectindex].ps;

    if (entry == &ME_GAMESETUP_DEMOREC)
    {
        if ((ps->gm&MODE_GAME))
            G_CloseDemoWrite();
    }
#ifdef SPLITSCREEN_DESKTOP_WIN32
    else if (entry == &ME_GAMESETUP_UPDATES)
        ud.config.LastUpdateCheck = 0;
#endif
    else if (entry == &ME_GAMESETUP_WEAPSWITCH_PICKUP)
    {
        ud.weaponswitch &= ~(1|4);
        switch (newOption)
        {
        case 2:
            ud.weaponswitch |= 4;
            fallthrough__;
        case 1:
            ud.weaponswitch |= 1;
            break;
        default:
            break;
        }

        P_SetupMiscInputSettings();
    }
    else if (entry == &ME_PLAYER_EQUIP_PICKUPS || entry == &ME_CONTROLS_EQUIP_PICKUPS)
        Menu_SetSelectedPlayerEquipPickupOption(newOption);
    else if (entry == &ME_GAMESETUP_FRIENDLYFIRE)
    {
        ud.ffire = newOption;
    }
    else if (entry == &ME_GAMESETUP_WEAPONSHARING)
    {
        ud.weaponsharing = newOption;
    }
    else if (entry == &ME_SCREENSETUP_SCREENSIZE)
        G_SetViewportShrink((newOption - vpsize) * 4);
    else if (entry == &ME_SOUND)
    {
        if (newOption == 0)
        {
            FX_StopAllSounds();
            S_ClearSoundLocks();
        }
    }
    else if (entry == &ME_SOUND_MUSIC)
    {
        ud.config.MusicToggle = newOption;

        if (newOption == 0)
            S_PauseMusic(true);
        else
        {
            S_RestartMusic();
            S_PauseMusic(false);
        }
    }
    else if (entry == &ME_SOUND_DUKETALK)
        ud.config.VoiceToggle = (ud.config.VoiceToggle&~1) | newOption;
    else if (entry == &ME_JOYSTICK_ENABLE)
        CONTROL_JoystickEnabled = (newOption && CONTROL_JoyPresent);
    else if (entry == &ME_JOYSTICK_CONTROLLER)
    {
        g_menuJoystickController = newOption;
        Menu_UpdateJoystickAimEntries();
        Menu_UpdateJoystickAdvancedEntries();
        Menu_PopulateJoystick();
    }
    else if (entry == &ME_PLAYER_SETUP_PLAYER || entry == &ME_CONTROLS_PLAYER)
    {
        g_menuPlayerSetupPlayer = newOption;
        Menu_UpdatePlayerSetupEntries();
        Menu_UpdateControlSetupEntries();
    }
    else if (entry == &ME_JOYSTICKAXIS_ANALOG)
    {
        if (Menu_IsEditingPrimaryJoystick())
            CONTROL_MapAnalogAxis(M_JOYSTICKAXES.currentEntry, newOption);
    }
    else if (entry == &ME_JOYSTICKAXIS_INVERT)
    {
        if (Menu_IsEditingPrimaryJoystick())
            CONTROL_SetAnalogAxisInvert(M_JOYSTICKAXES.currentEntry, newOption);
    }
    else if (entry == &ME_JOYSTICK_LOOKINVERT)
    {
        if (Menu_IsEditingPrimaryJoystick())
            CONTROL_SetAnalogAxisInvert(g_lookAxis, newOption);
    }
    else if (entry == &ME_NETOPTIONS_EPISODE)
    {
        if (newOption < g_volumeCnt)
            ud.m_volume_number = newOption;
    }
    else if (entry == &ME_NETOPTIONS_MONSTERS)
    {
        ud.m_monsters_off = (newOption == g_maxDefinedSkill);
        if (newOption < g_maxDefinedSkill)
            ud.m_player_skill = newOption;
    }
    else if (entry == &ME_ADULTMODE)
    {
        if (newOption)
        {
            for (x=0; x<g_animWallCnt; x++)
                switch (tileGetMapping(wall[animwall[x].wallnum].picnum))
                {
                case FEMPIC1__:
                    wall[animwall[x].wallnum].picnum = BLANKSCREEN;
                    break;
                case FEMPIC2__:
                case FEMPIC3__:
                    wall[animwall[x].wallnum].picnum = SCREENBREAK6;
                    break;
                }

            ud.pwlockout[0] = 0;
            Menu_Change(MENU_ADULTPASSWORD);
//            return -1;
        }
        else
        {
            if (ud.pwlockout[0] == 0)
            {
                ud.lockout = 0;
#if 0
                for (x=0; x<g_numAnimWalls; x++)
                    if (wall[animwall[x].wallnum].picnum != W_SCREENBREAK &&
                            wall[animwall[x].wallnum].picnum != W_SCREENBREAK+1 &&
                            wall[animwall[x].wallnum].picnum != W_SCREENBREAK+2)
                        if (wall[animwall[x].wallnum].extra >= 0)
                            wall[animwall[x].wallnum].picnum = wall[animwall[x].wallnum].extra;
#endif
            }
            else
            {
                Menu_Change(MENU_ADULTPASSWORD);
                return -1;
            }
        }
    }

    switch (g_currentMenu)
    {
    case MENU_MOUSEBTNS:
    {
        auto &mb = MenuMouseData[M_MOUSEBTNS.currentEntry];
        CONTROL_MapButton(newOption, mb.buttonIndex, mb.doubleClick, controldevice_mouse);
        CONTROL_FreeMouseBind(mb.buttonIndex);
        break;
    }
    case MENU_JOYSTICKBTNS:
        if (Menu_IsEditingPrimaryJoystick())
        {
            if (M_JOYSTICKBTNS.currentEntry < joystick.numButtons + 4*joystick.numHats)
                CONTROL_MapButton(newOption, M_JOYSTICKBTNS.currentEntry, 0, controldevice_joystick);
            else if (joystick.isGameController)
                CONTROL_MapDigitalAxis(M_JOYSTICKBTNS.currentEntry - joystick.numButtons - 4*joystick.numHats + 4, newOption, 1);
        }
        break;
    case MENU_JOYSTICKAXIS:
    {
        if (Menu_IsEditingPrimaryJoystick())
            for (int i = 0; i < ARRAY_SSIZE(MEL_INTERNAL_JOYSTICKAXIS_DIGITAL); i++)
                if (entry == MEL_INTERNAL_JOYSTICKAXIS_DIGITAL[i])
                    CONTROL_MapDigitalAxis(M_JOYSTICKAXES.currentEntry, newOption, i&1);
    }
        break;
    }

    return 0;
}

static void Menu_EntryOptionDidModify(MenuEntry_t *entry)
{
#ifdef USE_OPENGL
    int domodechange = 0;
#endif

    if (Menu_GetAssignInputPlayer(entry) >= 0)
    {
        G_RebuildActiveInputs(Menu_GetAssignInputPlayer(entry));
        CONFIG_WriteSplitScreenInputs();
        return;
    }

    if (entry == &ME_GAMESETUP_AIM_AUTO ||
        entry == &ME_GAMESETUP_WEAPSWITCH_PICKUP ||
        entry == &ME_PLAYER_NAME ||
        entry == &ME_PLAYER_COLOR ||
        entry == &ME_PLAYER_TEAM ||
        entry == &ME_PLAYER_AUTOAIM ||
        entry == &ME_PLAYER_ALWAYS_RUN ||
        entry == &ME_PLAYER_EQUIP_PICKUPS ||
        entry == &ME_CONTROLS_AIM_AUTO ||
        entry == &ME_CONTROLS_EQUIP_PICKUPS)
    {
        if (entry == &ME_PLAYER_NAME)
            CommandName = nullptr;

        if (entry == &ME_GAMESETUP_AIM_AUTO || entry == &ME_GAMESETUP_WEAPSWITCH_PICKUP)
            G_UpdatePlayerFromMenu();
        else
            Menu_ApplySelectedPlayerSetup();
    }
    else if (entry == &ME_DISPLAYSETUP_UPSCALING)
    {
        if (in3dmode())
        {
            videoSetGameMode(fullscreen, xres, yres, bpp, ud.detail);
        }
    }
#ifdef USE_OPENGL
#ifndef EDUKE32_STANDALONE
#ifdef TEXFILTER_MENU_OPTIONS
    else if (entry == &ME_RENDERERSETUP_ANISOTROPY)
        gltexapplyprops();
#endif
#endif
    else if (entry == &ME_RENDERERSETUP_TEXQUALITY)
    {
        texcache_invalidate();
        r_downsizevar = r_downsize;
        domodechange = 1;
    }
#ifdef POLYMER
    else if (entry == &ME_POLYMER_LIGHTS ||
             entry == &ME_POLYMER_LIGHTPASSES ||
             entry == &ME_POLYMER_SHADOWCOUNT ||
             entry == &ME_POLYMER_SHADOWDETAIL)
        domodechange = 1;
#endif
#ifndef EDUKE32_STANDALONE
#ifdef TEXFILTER_MENU_OPTIONS
    else if (entry == &ME_RENDERERSETUP_TEXFILTER)
    {
        MEO_DISPLAYSETUP_TEXFILTER.options->optionNames = MEOSN_DISPLAYSETUP_TEXFILTER[wrand() % ARRAY_SIZE(MEOSN_DISPLAYSETUP_TEXFILTER)];
        gltexinvalidatetype(INVALIDATE_ART);
#ifdef POLYMER
        if (videoGetRenderMode() == REND_POLYMER)
            polymer_texinvalidate();
#endif
        gltexapplyprops();
    }
#endif
#endif

    if (domodechange)
    {
        videoResetMode();
        if (videoSetGameMode(fullscreen, xres, yres, bpp, upscalefactor))
            LOG_F(ERROR, "Failed to set video mode!");
        onvideomodechange(ud.setup.bpp>8);
        G_RefreshLights();
    }
#endif
}

static void Menu_Custom2ColScreen(/*MenuEntry_t *entry*/)
{
    if (g_currentMenu == MENU_KEYBOARDKEYS)
    {
        KB_FlushKeyboardQueue();
        KB_ClearLastScanCode();
    }
}

static int32_t Menu_EntryRangeInt32Modify(MenuEntry_t *entry, int32_t newValue)
{
    if (entry == &ME_SCREENSETUP_SCREENSIZE)
        G_SetViewportShrink((newValue - vpsize) * 4);
    else if (entry == &ME_SCREENSETUP_SBARSIZE)
        G_SetStatusBarScale(newValue);
    else if (entry == &ME_SOUND_VOLUME_MASTER)
        FX_SetVolume(newValue);
    else if (entry == &ME_SOUND_VOLUME_MUSIC)
        S_MusicVolume(newValue);
    else if (entry == &ME_JOYSTICKAXIS_DEAD)
        JOYSTICK_SetDeadZone(M_JOYSTICKAXES.currentEntry, newValue, *MEO_JOYSTICKAXIS_SATU.variable);
    else if (entry == &ME_JOYSTICKAXIS_SATU)
        JOYSTICK_SetDeadZone(M_JOYSTICKAXES.currentEntry, *MEO_JOYSTICKAXIS_DEAD.variable, newValue);
    return 0;
}

static int32_t Menu_EntryRangeFloatModify(MenuEntry_t *entry, float newValue)
{
#ifndef EDUKE32_RETAIL_MENU
    if (entry == &ME_COLCORR_AMBIENT)
        r_ambientlightrecip = 1.f/newValue;
    else if (entry == &ME_COLCORR_SPLITBRIGHT)
        r_splitscreen_brightnessrecip = 1.f/newValue;
    else
#else
    UNREFERENCED_PARAMETER(entry);
    UNREFERENCED_PARAMETER(newValue);
#endif
    if (entry == &ME_JOYSTICKAXIS_SENSITIVITY)
    {
        if (Menu_IsEditingPrimaryJoystick())
            CONTROL_SetAnalogAxisSensitivity(M_JOYSTICKAXES.currentEntry, newValue, controldevice_joystick);
    }
    else if (entry == &ME_JOYSTICK_HORIZONTALAIMSENSITIVITY)
    {
        if (Menu_IsEditingPrimaryJoystick())
            CONTROL_SetAnalogAxisSensitivity(g_turnAxis, newValue, controldevice_joystick);
    }
    else if (entry == &ME_JOYSTICK_VERTICALAIMSENSITIVITY)
    {
        if (Menu_IsEditingPrimaryJoystick())
            CONTROL_SetAnalogAxisSensitivity(g_lookAxis, newValue, controldevice_joystick);
    }

    return 0;
}

static int32_t Menu_EntryRangeFloatDidModify(MenuEntry_t *entry)
{
    if (entry == &ME_COLCORR_GAMMA)
    {
        ud.brightness = GAMMA_CALC<<2;
        videoSetPalette(ud.brightness>>2, g_player[myconnectindex].ps->palette, 0);
    }
    else if (entry == &ME_COLCORR_CONTRAST || entry == &ME_COLCORR_SATURATION)
    {
        videoSetPalette(ud.brightness>>2, g_player[myconnectindex].ps->palette, 0);
    }

    return 0;
}

#ifdef MENU_ENABLE_RANGEDOUBLE
static int32_t Menu_EntryRangeDoubleModify(void /*MenuEntry_t *entry, double newValue*/)
{

    return 0;
}
#endif

static XXH64_hash_t save_xxh = 0;
static bool g_saveMenuNeedsRefresh;
static bool g_saveMenuActivatedDirectly;

static MenuString_t *Menu_GetCurrentSaveStringEntry(void)
{
    if (M_SAVE.currentEntry < 0 || M_SAVE.currentEntry >= M_SAVE.numEntries)
        return nullptr;

    MenuEntry_t * const entry = M_SAVE.entrylist[M_SAVE.currentEntry];
    if (entry == nullptr || entry->type != String)
        return nullptr;

    return (MenuString_t *)entry->entry;
}

static void Menu_SelectLastUserSave(void)
{
    if (!g_lastusersave.isValid())
        return;

    for (int i = 0; i < g_nummenusaves; ++i)
    {
        if (strcmp(g_menusaves[i].brief.path, g_lastusersave.path) == 0)
        {
            M_SAVE.currentEntry = i + 1;
            Menu_AdjustForCurrentEntryAssignmentBlind(&M_SAVE);
            return;
        }
    }
}

static void Menu_RefreshSaveMenuAfterSave(void)
{
    Menu_SaveReadHeaders();
    Menu_SelectLastUserSave();

    if (0 < M_SAVE.currentEntry && M_SAVE.currentEntry <= (int32_t)g_nummenusaves)
    {
        savebrief_t & sv = g_menusaves[M_SAVE.currentEntry - 1].brief;
        if (sv.isValid())
            G_LoadSaveHeaderNew(sv.path, &savehead);
    }
}

static int32_t Menu_GetSavePlayerCount(void)
{
#ifdef SPLITSCREEN_MOD_HACKS
    return clamp(G_GetSplitScreenPlayerCount(), 1, MAXSPLITSCREENCONTROLLERS);
#else
    return clamp(ud.multimode, 1, MAXSPLITSCREENCONTROLLERS);
#endif
}

static void Menu_BuildAutoSaveName(char * const name, size_t const nameSize)
{
    if (name == nullptr || nameSize == 0)
        return;

    char suffix[8];
    Bsnprintf(suffix, sizeof(suffix), " %dP", Menu_GetSavePlayerCount());

    char const * const levelName = g_mapInfo[ud.volume_number * MAXLEVELS + ud.level_number].name;
    int32_t const levelNameMaxLen = max<int32_t>(0, MAXSAVEGAMENAME - Bstrlen(suffix));
    Bsnprintf(name, nameSize, "%.*s%s", levelNameMaxLen, levelName ? levelName : "Unknown", suffix);
}

static int32_t Menu_SaveCurrentEntry(char const *input)
{
    int32_t returnvar = 0;
    char const * const saveName = input ? input : "";
    bool const overwriteExistingSave = M_SAVE.currentEntry > 0;
    savebrief_t & sv = g_lastusersave = M_SAVE.currentEntry == 0 ? savebrief_t{ saveName } : g_menusaves[M_SAVE.currentEntry - 1].brief;

    // dirty hack... char 127 in last position indicates an auto-filled name
#ifdef __ANDROID__
    if (1)
#else
    if (overwriteExistingSave || saveName[0] == 0 || (sv.name[MAXSAVEGAMENAME] == 127 &&
        strncmp(sv.name, saveName, MAXSAVEGAMENAME) == 0 &&
        save_xxh == XXH3_64bits_withSeed((uint8_t *)sv.name, MAXSAVEGAMENAME, 0xDEADBEEF)))
#endif
    {
        Menu_BuildAutoSaveName(sv.name, MAXSAVEGAMENAMESTRUCT);
        sv.name[MAXSAVEGAMENAME] = 127;
        returnvar = -1;
    }
    else
    {
        strncpy(sv.name, saveName, MAXSAVEGAMENAME);
        sv.name[MAXSAVEGAMENAME] = 0;
    }

    G_SavePlayerMaybeMulti(sv);

    g_quickload = &g_lastusersave;
    save_xxh = 0;

    return returnvar;
}

static void Menu_EntryStringActivate(/*MenuEntry_t *entry*/)
{
    switch (g_currentMenu)
    {
    case MENU_SAVE:
        if (M_SAVE.currentEntry > 0)
        {
            savebrief_t & sv = g_menusaves[M_SAVE.currentEntry-1].brief;
            if (!save_xxh)
                save_xxh = XXH3_64bits_withSeed((uint8_t *)sv.name, MAXSAVEGAMENAME, 0xDEADBEEF);
            if (sv.isValid())
                Menu_Change(MENU_SAVEVERIFY);
        }
        else
        {
            save_xxh = 0;
            Menu_Change(MENU_SAVEVERIFY);
            g_saveMenuActivatedDirectly = true;
        }
        break;

    default:
        break;
    }
}

static int32_t Menu_EntryStringSubmit(/*MenuEntry_t *entry, */char *input)
{
    int32_t returnvar = 0;

    switch (g_currentMenu)
    {
    case MENU_SAVE:
    {
        returnvar = Menu_SaveCurrentEntry(input);
        g_saveMenuNeedsRefresh = true;
        break;
    }

    default:
        break;
    }

    return returnvar;
}

static void Menu_EntryStringCancel(/*MenuEntry_t *entry*/)
{
    switch (g_currentMenu)
    {
    case MENU_SAVE:
        save_xxh = 0;
        ME_SAVE_NEW.name = s_NewSaveGame;
        break;

    default:
        break;
    }
}

/*
This is polled when the menu code is populating the screen but for some reason doesn't have the data.
*/
static int32_t Menu_EntryOptionSource(MenuEntry_t *entry, int32_t currentValue)
{
    if (entry == &ME_GAMESETUP_WEAPSWITCH_PICKUP)
        return Menu_GetEquipPickupOption(ud.weaponswitch);
    else if (entry == &ME_PLAYER_EQUIP_PICKUPS || entry == &ME_CONTROLS_EQUIP_PICKUPS)
        return Menu_GetEquipPickupOption(*Menu_GetSelectedPlayerWeaponSwitch());
    else if (entry == &ME_SOUND_DUKETALK)
        return ud.config.VoiceToggle & 1;
    else if (entry == &ME_NETOPTIONS_MONSTERS)
        return (ud.m_monsters_off ? g_maxDefinedSkill : ud.m_player_skill);

    return currentValue;
}

static void Menu_Verify(int32_t input)
{
    switch (g_currentMenu)
    {
    case MENU_SAVECLEANVERIFY:
        if (input)
        {
            G_DeleteOldSaves();
        }
        break;

#ifdef EDUKE32_STANDALONE
    case MENU_RESETSTATSVERIFY:
        if (input)
        {
            communityapiResetStats();
            VM_OnEvent(EVENT_CAPIR);
        }
        break;
#endif

    case MENU_RESETPLAYER:
        switch (input)
        {
        default:
            KB_FlushKeyboardQueue();
            KB_ClearKeysDown();
            FX_StopAllSounds();

            if (g_quickload != nullptr && g_quickload->isValid())
            {
                int32_t const requiredAddon = Menu_GetAddonForSave(*g_quickload);
                if (requiredAddon != g_addonNum)
                {
                    char extraArgs[BMAX_PATH + 64];
                    Bsnprintf(extraArgs, sizeof(extraArgs), "-splitscreenload \"%s\"", g_quickload->path);
                    G_WriteSplitScreenRelaunchLoadState(requiredAddon, g_quickload->path, ud.config.SplitScreenSeparateKeyboardMouse);
                    if (Menu_RelaunchWithAddon(requiredAddon, extraArgs))
                        break;

                    G_ClearSplitScreenRelaunchState();
                    Bstrcpy(apStrings[QUOTE_RESERVED4], "Could not restart DukeSplitScreen");
                    P_DoQuote(QUOTE_RESERVED4, g_player[myconnectindex].ps);
                    break;
                }
            }

            if (G_LoadPlayerMaybeMulti(*g_quickload) == 0)
                break;

            // error state, consider as a no instead of yes
            g_quickload->reset();

            fallthrough__;
        case 0:
            if (sprite[g_player[myconnectindex].ps->i].extra <= 0)
            {
                if (G_EnterLevel(MODE_GAME)) G_BackToMenu();
                return;
            }

            Menu_Change(MENU_CLOSE);
            break;
        }
        break;

    case MENU_LOADVERIFY:
        if (input)
        {
            menusave_t & msv = g_menusaves[M_LOAD.currentEntry];
            savebrief_t & sv = msv.brief;

            if (strcmp(sv.path, g_lastusersave.path) != 0)
            {
                g_freshload = sv;
                g_lastusersave.reset();
                g_lastautosave.reset();
                g_quickload = &g_freshload;
            }
            else
            {
                g_quickload = &g_lastusersave;
            }

            Menu_AssignStartingInputToPlayer(Menu_GetSavePlayerMask(sv));

            KB_FlushKeyboardQueue();
            KB_ClearKeysDown();

            int32_t const requiredAddon = Menu_GetAddonForSave(sv);
            if (requiredAddon != g_addonNum)
            {
                char extraArgs[BMAX_PATH + 64];
                Bsnprintf(extraArgs, sizeof(extraArgs), "-splitscreenload \"%s\"", sv.path);
                G_WriteSplitScreenRelaunchLoadState(requiredAddon, sv.path, ud.config.SplitScreenSeparateKeyboardMouse);
                if (Menu_RelaunchWithAddon(requiredAddon, extraArgs))
                    break;

                G_ClearSplitScreenRelaunchState();
                Bstrcpy(apStrings[QUOTE_RESERVED4], "Could not restart DukeSplitScreen");
                P_DoQuote(QUOTE_RESERVED4, g_player[myconnectindex].ps);
                break;
            }

            if (G_LoadPlayerMaybeMulti(sv))
                Menu_Change(MENU_PREVIOUS);
            else
            {
                I_ClearAllInput();
                Menu_Change(MENU_CLOSE);
            }
        }
        break;

    case MENU_SAVEVERIFY:
        if (input)
        {
            MenuString_t * const object = Menu_GetCurrentSaveStringEntry();
            char saveName[MAXSAVEGAMENAMESTRUCT] = {};

            if (object != nullptr)
            {
                char const * const currentName = object->editfield ? object->editfield : (object->variable ? object->variable : "");
                Bstrncpyz(saveName, currentName, sizeof(saveName));
                object->editfield = nullptr;
            }

            Menu_StopTextInput();
            Menu_SaveCurrentEntry(saveName);
            Menu_RefreshSaveMenuAfterSave();
        }
        else
        {
            save_xxh = 0;

            if (MenuString_t * const object = Menu_GetCurrentSaveStringEntry())
                object->editfield = nullptr;

            Menu_StopTextInput();
        }
        break;

    case MENU_LOADDELVERIFY:
        if (input)
        {
            G_DeleteSave(g_menusaves[M_LOAD.currentEntry].brief);
            Menu_LoadReadHeaders();
            M_LOAD.currentEntry = clamp(M_LOAD.currentEntry, 0, (int32_t)g_nummenusaves-1);
        }
        break;
    case MENU_SAVEDELVERIFY:
        if (input)
        {
            G_DeleteSave(g_menusaves[M_SAVE.currentEntry-1].brief);
            Menu_SaveReadHeaders();
            M_SAVE.currentEntry = clamp(M_SAVE.currentEntry, 0, (int32_t)g_nummenusaves);
        }
        break;

    case MENU_COLCORRRESETVERIFY:
        if (input)
        {
            g_videoGamma = DEFAULT_GAMMA;
            g_videoContrast = DEFAULT_CONTRAST;
            g_videoSaturation = DEFAULT_SATURATION;
            ud.brightness = 0;
            r_ambientlight = r_ambientlightrecip = 1.f;
            r_splitscreen_brightness = 3.f;
            r_splitscreen_brightnessrecip = 1.f / r_splitscreen_brightness;
            videoSetPalette(ud.brightness>>2,g_player[myconnectindex].ps->palette,0);
            Menu_SettingsChanged();
        }
        break;

    case MENU_KEYSRESETVERIFY:
        if (input)
        {
            CONFIG_SetDefaultKeys(keydefaults);
            Menu_SettingsChanged();
        }
        break;
    case MENU_KEYSCLASSICVERIFY:
        if (input)
        {
            CONFIG_SetDefaultKeys(oldkeydefaults);
            Menu_SettingsChanged();
        }
        break;
    case MENU_JOYDEFAULTVERIFY:
        if (input)
        {
            if (Menu_IsEditingPrimaryJoystick())
                CONFIG_SetGameControllerDefaults();
            else
                CONFIG_SetSplitScreenGameControllerDefaults(Menu_GetSelectedJoystickController());

            Menu_PopulateJoystick();
            Menu_SettingsChanged();
        }
        break;
    case MENU_KEYOVERRIDEVERIFY:
        Bassert(s_savedKeyColumn != nullptr);
        if (input)
            Menu_SetKeyboardScanCode(s_savedKeyColumn, M_KEYBOARDKEYS.currentColumn, s_savedScanCode, input == 1);
        break;

    case MENU_LEVELREPLAYVERIFY:
        if (input)
            Menu_StartReplayLevel();
        break;

    case MENU_QUIT:
    case MENU_QUIT_INGAME:
        if (input)
            G_GameQuit();
        else
            g_quitDeadline = 0;
        break;

    case MENU_QUITTOTITLE:
        if (input)
            Menu_QuitToTitle();
        break;

    case MENU_NETWAITVOTES:
        if (!input)
            Net_SendMapVoteCancel(0);
        break;

    default:
        break;
    }
}

static int Menu_CheatStringMatch(char const * input, char const * cheat)
{
    while (*cheat || *input)
    {
        if (*cheat != *input)
        {
            if (!(*cheat == '#' && Bisdigit(*input)))
                return 0;
        }

        ++cheat;
        ++input;
    }

    return 1;
}

static void Menu_TextFormSubmit(char *input)
{
    switch (g_currentMenu)
    {
    case MENU_ADULTPASSWORD:
        if (Bstrlen(input) && (ud.pwlockout[0] == 0 || ud.lockout == 0))
            Bstrcpy(&ud.pwlockout[0], input);
        else if (Bstrcmp(input, &ud.pwlockout[0]) == 0)
        {
            for (int x=0; x<g_animWallCnt; x++)
                if ((unsigned) animwall[x].wallnum < (unsigned)numwalls && wall[animwall[x].wallnum].picnum != W_SCREENBREAK &&
                        wall[animwall[x].wallnum].picnum != W_SCREENBREAK+1 &&
                        wall[animwall[x].wallnum].picnum != W_SCREENBREAK+2)
                    if (wall[animwall[x].wallnum].extra >= 0)
                        wall[animwall[x].wallnum].picnum = wall[animwall[x].wallnum].extra;
            ud.lockout = 0;
        }

        Menu_SettingsChanged();
        S_PlaySound(PISTOL_BODYHIT);
        Menu_Change(MENU_GAMESETUP);
        break;

    case MENU_CHEATENTRY:
    {
        const size_t inputlength = Bstrlen(input);
        Bstrcpy(tempbuf, input);
        for (size_t i = 0; i < inputlength; i++)
            tempbuf[i] = Btolower(tempbuf[i]);

        int8_t cheatID = -1;

        if (inputlength > 2 && tempbuf[0] == g_keyAsciiTable[CheatKeys[0]] && tempbuf[1] == g_keyAsciiTable[CheatKeys[1]])
        {
            for (int i = 0; i < NUMCHEATS; i++)
                if (Menu_CheatStringMatch(tempbuf+2, CheatStrings[i]))
                {
                    cheatID = i;
                    break;
                }
        }

        switch (cheatID)
        {
            case -1:
                S_PlaySound(KICK_HIT);
                break;
            case CHEAT_SCOTTY:
            {
                char const * const numberpos = Bstrchr(CheatStrings[CHEAT_SCOTTY], '#');
                if (numberpos == NULL)
                {
                    S_PlaySound(KICK_HIT);
                    break;
                }

                Menu_Cheat_Warp(input + (numberpos - CheatStrings[CHEAT_SCOTTY]) + 2);
                if (g_player[myconnectindex].ps->gm&MODE_MENU)
                    S_PlaySound(DUKE_GET);
                break;
            }
            case CHEAT_SKILL:
            {
                char const * const numberpos = Bstrchr(CheatStrings[CHEAT_SKILL], '#');
                if (numberpos == NULL)
                {
                    S_PlaySound(KICK_HIT);
                    break;
                }

                Menu_Cheat_Skill(input + (numberpos - CheatStrings[CHEAT_SKILL]) + 2);
                if (g_player[myconnectindex].ps->gm&MODE_MENU)
                    S_PlaySound(DUKE_GET);
                break;
            }
            default:
                Menu_DoCheat(cheatID);
                S_PlaySound(DUKE_GET);
                break;
        }

        if (cheatID >= 0)
            cl_cheatmask |= CheatFunctionFlags[cheatID];

        if ((NAM_WW2GI && (cl_cheatmask & (1<<CHEATFUNC_QUOTETODD))) ||
            ((cl_cheatmask & (1<<CHEATFUNC_QUOTEBETA)) && (cl_cheatmask & (1<<CHEATFUNC_QUOTETODD)) && (cl_cheatmask & (1<<CHEATFUNC_QUOTEALLEN))))
        {
            S_PlaySound(DUKE_GETWEAPON6);
            cl_cheatmask = ~0;
        }

        Menu_Change(MENU_CHEATS);
        break;
    }

    case MENU_CHEAT_WARP:
        if (Menu_Cheat_Warp(input))
            S_PlaySound(KICK_HIT);
        Menu_Change(MENU_CHEATS);
        break;

    case MENU_CHEAT_SKILL:
        if (Menu_Cheat_Skill(input))
            S_PlaySound(KICK_HIT);
        Menu_Change(MENU_CHEATS);
        break;

    default:
        break;
    }
}

void klistbookends(BUILDVFS_FIND_REC *start)
{
    auto end = start;

    if (!start)
        return;

    while (start->prev)
        start = start->prev;

    while (end->next)
        end = end->next;

    int i = 0;

    for (auto n = start; n; n = n->next)
    {
        n->type = i; // overload this...
        n->usera = start;
        n->userb = end;
        i++;
    }
}

static void Menu_FileSelectInit(MenuFileSelect_t *object)
{
    fnlist_clearnames(&object->fnlist);

    // important: object->destination stores a reference (e.g. boardfilename)
    if (!object->destination[0])
        Bstrcpy(object->destination, object->lastdir[0] ? object->lastdir : "/");
    Bcorrectfilename(object->destination, 1);

    fnlist_getnames(&object->fnlist, object->destination, object->pattern, 0, 0);

    if (!object->lastdir[0])
    {
        // check for startdir -- hack to open startdir from GRP and ZIP files
        auto cdir = object->fnlist.finddirs;
        char pathbuf[BMAX_PATH];
        while (cdir)
        {
            Bsnprintf(pathbuf, BMAX_PATH, "/%s/", cdir->name);
            if (!Bstrcmp(object->startdir, pathbuf))
            {
                Bstrcpy(object->destination, object->startdir);
                Bcorrectfilename(object->destination, 1);
                fnlist_getnames(&object->fnlist, object->destination, object->pattern, 0, 0);
                break;
            }
            cdir = cdir->next;
        }

        Bstrcpy(object->lastdir, object->destination);
    }

    object->findhigh[0] = object->fnlist.finddirs;
    object->findhigh[1] = object->fnlist.findfiles;

    for (int i = 0; i < 2; ++i)
    {
        object->scrollPos[i] = 0;
        klistbookends(object->findhigh[i]);
    }

    object->currentList = 0;
    if (object->findhigh[1])
        object->currentList = 1;

    KB_FlushKeyboardQueue();
}

static void Menu_FileSelect(int32_t input)
{
    switch (g_currentMenu)
    {
    case MENU_NETUSERMAP:
        if ((g_netServer || ud.multimode > 1))
            Net_SendUserMapName();
        fallthrough__;
    case MENU_USERMAP:
        if (input)
        {
            g_simplePendingVolume = 0;
            g_simplePendingLevel = 7;
            ud.m_volume_number = 0;
            ud.m_level_number = 7;

            if (g_maxDefinedSkill > 0)
                Menu_AnimateChange(MENU_SKILL, MA_Advance);
            else
            {
                Menu_CommitPendingSimpleGameState();
                Menu_StartGameWithoutSkill();
            }
        }
        break;
#ifndef EDUKE32_RETAIL_MENU
    case MENU_SOUND_SF2:
        Menu_AnimateChange(MENU_SOUND_DEVSETUP, MA_Advance);
        break;
#endif
    default:
        break;
    }
}





static Menu_t* Menu_BinarySearch(MenuID_t query, uint16_t searchstart, uint16_t searchend)
{
    const uint16_t thissearch = (searchstart + searchend) / 2;
    const MenuID_t difference = query - Menus[thissearch].menuID;

    if (difference == 0)
        return &Menus[thissearch];
    else if (searchstart == searchend)
        return NULL;
    else if (difference > 0)
    {
        if (thissearch == searchend)
            return NULL;
        searchstart = thissearch + 1;
    }
    else if (difference < 0)
    {
        if (thissearch == searchstart)
            return NULL;
        searchend = thissearch - 1;
    }

    return Menu_BinarySearch(query, searchstart, searchend);
}

static Menu_t* Menu_Find(MenuID_t query)
{
    if ((unsigned) query > (unsigned) Menus[numMenus-1].menuID)
        return NULL;

    return Menu_BinarySearch(query, 0, numMenus-1);
}

static Menu_t* Menu_FindFiltered(MenuID_t query)
{
    if ((g_player[myconnectindex].ps->gm&MODE_GAME) && query == MENU_MAIN)
        query = MENU_MAIN_INGAME;

    return Menu_Find(query);
}

MenuAnimation_t m_animation;

int32_t Menu_Anim_SinOutRight(MenuAnimation_t *animdata)
{
    return sintable[divscale10(timerGetTicks() - animdata->start, animdata->length) + 512] - 16384;
}
int32_t Menu_Anim_SinInRight(MenuAnimation_t *animdata)
{
    return sintable[divscale10(timerGetTicks() - animdata->start, animdata->length) + 512] + 16384;
}
int32_t Menu_Anim_SinOutLeft(MenuAnimation_t *animdata)
{
    return -sintable[divscale10(timerGetTicks() - animdata->start, animdata->length) + 512] + 16384;
}
int32_t Menu_Anim_SinInLeft(MenuAnimation_t *animdata)
{
    return -sintable[divscale10(timerGetTicks() - animdata->start, animdata->length) + 512] - 16384;
}

void Menu_AnimateChange(int32_t cm, MenuAnimationType_t animtype)
{
    if (FURY)
    {
        m_animation.start  = 0;
        m_animation.length = 0;
        Menu_Change(cm);
        I_ClearAllInput();
        return;
    }

    switch (animtype)
    {
        case MA_Advance:
        {
            Menu_t * const previousMenu = m_currentMenu;

            if (!Menu_Change(cm))
            {
                m_animation.out    = Menu_Anim_SinOutRight;
                m_animation.in     = Menu_Anim_SinInRight;
                m_animation.start  = timerGetTicks();
                m_animation.length = 250;

                m_animation.previous = previousMenu;
                m_animation.current  = m_currentMenu;
            }

            break;
        }
        case MA_Return:
        {
            Menu_t * const previousMenu = m_currentMenu;

            if (!Menu_Change(cm))
            {
                m_animation.out    = Menu_Anim_SinOutLeft;
                m_animation.in     = Menu_Anim_SinInLeft;
                m_animation.start  = timerGetTicks();
                m_animation.length = 250;

                m_animation.previous = previousMenu;
                m_animation.current  = m_currentMenu;
            }

            break;
        }
        default:
            m_animation.start  = 0;
            m_animation.length = 0;
            Menu_Change(cm);
            break;
    }

    I_ClearAllInput();
}

static void Menu_MaybeSetSelectionToChild(Menu_t * m, MenuID_t id)
{
    if (m->type == Menu || m->type == List)
    {
        auto  menu = (MenuMenu_t *)m->object;

        if (menu->currentEntry < menu->numEntries)
        {
            MenuEntry_t const * currentEntry = menu->entrylist[menu->currentEntry];
            if (currentEntry != NULL && currentEntry->type == Link)
            {
                auto const * link = (MenuLink_t const *)currentEntry->entry;
                if (link->linkID == id)
                     return; // already good to go
            }
        }

        for (int i = 0, i_end = menu->numEntries; i < i_end; ++i)
        {
            MenuEntry_t const * entry = menu->entrylist[i];
            if (entry != NULL && entry->type == Link && !(entry->flags & MEF_Hidden))
            {
                auto const * link = (MenuLink_t const *)entry->entry;
                if (link->linkID == id)
                {
                    menu->currentEntry = i;
                    Menu_AdjustForCurrentEntryAssignmentBlind(menu);
                    break;
                }
            }
        }
    }
}

static void Menu_ReadSaveGameHeaders()
{
    ReadSaveGameHeaders();

    int const numloaditems = max<int>(g_nummenusaves, 1), numsaveitems = g_nummenusaves+1;
    ME_LOAD = (MenuEntry_t *)Xrealloc(ME_LOAD, g_nummenusaves * sizeof(MenuEntry_t));
    MEL_LOAD = (MenuEntry_t **)Xrealloc(MEL_LOAD, numloaditems * sizeof(MenuEntry_t *));
    MEO_SAVE = (MenuString_t *)Xrealloc(MEO_SAVE, g_nummenusaves * sizeof(MenuString_t));
    ME_SAVE = (MenuEntry_t *)Xrealloc(ME_SAVE, g_nummenusaves * sizeof(MenuEntry_t));
    MEL_SAVE = (MenuEntry_t **)Xrealloc(MEL_SAVE, numsaveitems * sizeof(MenuEntry_t *));

    MEL_SAVE[0] = &ME_SAVE_NEW;
    ME_SAVE_NEW.name = s_NewSaveGame;
    for (int i = 0; i < g_nummenusaves; ++i)
    {
        MEL_LOAD[i] = &ME_LOAD[i];
        MEL_SAVE[i+1] = &ME_SAVE[i];
        ME_LOAD[i] = ME_LOAD_TEMPLATE;
        ME_SAVE[i] = ME_SAVE_TEMPLATE;
        ME_SAVE[i].entry = &MEO_SAVE[i];
        MEO_SAVE[i] = MEO_SAVE_TEMPLATE;

        ME_LOAD[i].name = g_menusaves[i].brief.name;
        MEO_SAVE[i].variable = g_menusaves[i].brief.name;
    }

    if (g_nummenusaves == 0)
        MEL_LOAD[0] = &ME_LOAD_EMPTY;

    M_LOAD.entrylist = MEL_LOAD;
    M_LOAD.numEntries = numloaditems;
    M_SAVE.entrylist = MEL_SAVE;
    M_SAVE.numEntries = numsaveitems;

    // lexicographical sorting?
}

static inline int Menu_IsEntryActive(MenuEntry_t const * pEntry)
{
    return pEntry != nullptr && !(pEntry->flags & MEF_Hidden) && pEntry->type != Spacer;
}

static void Menu_ValidateSelectionIsActive(Menu_t* m)
{
    auto const menu = (MenuMenu_t *)m->object;
    MenuEntry_t ** const entrylist = menu->entrylist;
    int32_t const currentEntry = menu->currentEntry;

    for (int32_t i = currentEntry; i >= 0; --i)
    {
        if (Menu_IsEntryActive(entrylist[i]))
        {
            menu->currentEntry = i;
            return;
        }
    }

    int32_t const numEntries = menu->numEntries;

    for (int32_t i = currentEntry + 1; i < numEntries; ++i)
    {
        if (Menu_IsEntryActive(entrylist[i]))
        {
            menu->currentEntry = i;
            return;
        }
    }

    G_GameExit("Menu_ValidateSelectionIsActive: menu has no active entries!");
}

static void Menu_AboutToStartDisplaying(Menu_t * m)
{
    switch (m->menuID)
    {
    case MENU_MAIN:
        if (FURY)
            ME_MAIN_LOADGAME.name = s_Continue;
        break;

    case MENU_MAIN_INGAME:
        if (FURY)
            ME_MAIN_LOADGAME.name = s_LoadGame;
        M_MAIN_INGAME.scrollPos = max<int32_t>(M_MAIN_INGAME.scrollPos, 0);
        break;

    case MENU_NEWGAMECUSTOM:
        Menu_PopulateNewGameCustom();
        break;

    case MENU_NEWGAMECUSTOMSUB:
        Menu_PopulateNewGameCustomSub(M_NEWGAMECUSTOM.currentEntry);
        break;

    case MENU_NEWGAMECUSTOML3:
        Menu_PopulateNewGameCustomL3(M_NEWGAMECUSTOM.currentEntry, M_NEWGAMECUSTOMSUB.currentEntry);
        break;

    case MENU_LOAD:
        if (FURY)
            M_LOAD.title = (g_player[myconnectindex].ps->gm & MODE_GAME) ? s_LoadGame : s_Continue;

        Menu_LoadReadHeaders();

        if (g_quickload && g_quickload->isValid())
        {
            for (int i = 0; i < g_nummenusaves; ++i)
            {
                if (strcmp(g_menusaves[i].brief.path, g_quickload->path) == 0)
                {
                    M_LOAD.currentEntry = i;
                    Menu_AdjustForCurrentEntryAssignmentBlind(&M_LOAD);
                    break;
                }
            }
        }
        break;

    case MENU_SAVE:
        if (g_previousMenu == MENU_SAVEVERIFY || g_previousMenu == MENU_SAVEDELVERIFY)
            break;

        Menu_SaveReadHeaders();

        if (g_lastusersave.isValid())
        {
            for (int i = 0; i < g_nummenusaves; ++i)
            {
                if (strcmp(g_menusaves[i].brief.path, g_lastusersave.path) == 0)
                {
                    M_SAVE.currentEntry = i+1;
                    Menu_AdjustForCurrentEntryAssignmentBlind(&M_SAVE);
                    break;
                }
            }
        }

        break;

    case MENU_LEVELREPLAY:
        Menu_PopulateReplayLevelMenu();
        break;

    case MENU_JOYSTICKSETUP:
        Menu_UpdateJoystickAimEntries();
        Menu_UpdateJoystickAdvancedEntries();
        Menu_UpdateControlSetupEntries();
        break;

    case MENU_CONTROLS:
        Menu_UpdateControlSetupEntries();
        break;

    case MENU_JOYSTICKADV:
        Menu_UpdateJoystickAdvancedEntries();
        break;

    case MENU_JOYSTICKAXES:
    case MENU_JOYSTICKBTNS:
        Menu_PopulateJoystick();
        break;

    case MENU_DISPLAYSETUP:
        newlanguage = -1;
        break;

    case MENU_VIDEOSETUP:
        newresolution = -1;
        newrendermode = videoGetRenderMode();
        newfullscreen = fullscreen;
        newvsync = vsync;
        newborderless = r_borderless;
        newmaxfps = r_maxfps;
        newdisplayindex = r_displayindex;
        break;

#ifndef EDUKE32_RETAIL_MENU
    case MENU_SOUND:
    case MENU_SOUND_INGAME:
    case MENU_SOUND_SF2:
        Bstrcpy(sf2bankfile, SF2_BankFile);
        break;
#endif

    case MENU_SOUND_DEVSETUP:
#ifndef EDUKE32_RETAIL_MENU
        // enter in file selector = MENU_SOUND_SF2, esc in file selector = MENU_SOUND_DEVSETUP
        if (m_previousMenu->menuID == MENU_SOUND_DEVSETUP && !sf2bankfile[0])
            Bstrcpy(sf2bankfile, SF2_BankFile);
        ME_SOUND_SF2.name = (!sf2bankfile[0]) ? "Select sound bank..." : sf2bankfile;
        if (m_previousMenu->menuID == MENU_SOUND_SF2 && sf2bankfile[0])
        {
            // vomit copied from CONFIG_GetMapEntryName()
            char *p = Bstrrchr(sf2bankfile, '/');
            if (!p) p = Bstrrchr(sf2bankfile,  '\\');
            if (p == sf2bankfile) { Bmemmove(sf2bankfile, p+1, Bstrlen(p)); }
        }
        else if (m_previousMenu->menuID == MENU_SOUND || m_previousMenu->menuID == MENU_SOUND_INGAME)
#endif
            Menu_RefreshSoundProperties();
        break;

    default:
        break;
    }

    switch (m->type)
    {
    case TextForm:
        typebuf[0] = 0;
        ((MenuTextForm_t*)m->object)->input = typebuf;
        break;
    case FileSelect:
        Menu_FileSelectInit((MenuFileSelect_t*)m->object);
        break;
    case Menu:
    case List:
    {
        auto menu = (MenuMenu_t*)m->object;
        // MenuEntry_t* currentry = menu->entrylist[menu->currentEntry];

        // need this for MENU_SKILL
        if (menu->currentEntry >= menu->numEntries)
            menu->currentEntry = 0;

        Menu_ValidateSelectionIsActive(m);

        Menu_EntryFocus(/*currentry*/);
        break;
    }
    default:
        break;
    }
}

static void Menu_ChangingTo(Menu_t * m)
{
    switch (m->menuID)
    {
    case MENU_GAMEMODE:
        if (!Menu_HaveSimpleNewGameFlow(g_previousMenu) || g_forceSimpleGameModeDefault)
        {
            Menu_ResetPendingSimpleGameState(g_forceSimpleGameModeDefault);
            g_forceSimpleGameModeDefault = false;
        }

        MEO_GAMEMODE_SINGLE.linkID = MENU_EPISODE;
        MEO_GAMEMODE_COOPERATIVE.linkID = MENU_PLAYERCOUNT;
        MEO_GAMEMODE_DUKEMATCH.linkID = MENU_DUKEMATCHSETUP;
        MenuEntry_HideOnCondition(&ME_GAMEMODE_SURVIVAL, Survival_Level(0) < 0);
        ((MenuMenu_t *)m->object)->currentEntry = Menu_GetPendingSimpleGameMode();
        break;

    case MENU_ASSIGNINPUT:
        G_RebuildActiveInputs();
        Menu_PopulateAssignInputOptions();
        break;

    case MENU_PLAYERCOUNT:
    {
        MEO_PLAYERCOUNT_2.linkID = MENU_EPISODE;
        MEO_PLAYERCOUNT_3.linkID = MENU_EPISODE;
        MEO_PLAYERCOUNT_4.linkID = MENU_EPISODE;
        M_PLAYERCOUNT.currentEntry = Menu_GetPendingLocalPlayerCount() - 2;
        m->parentID = MENU_GAMEMODE;
        break;
    }

    case MENU_DUKEMATCHSETUP:
        if (MEOS_DUKEMATCHSETUP_MAP.numOptions == 0)
            MEOS_DUKEMATCHSETUP_MAP.numOptions = Menu_ListDukeMatchMaps(MEOSN_DUKEMATCHSETUP_MAP, MEOSV_DUKEMATCHSETUP_MAP);
        Menu_CheckLevelSetupRows(&M_DUKEMATCHSETUP, &ud.config.DukeMatchPlayers);
        break;

    case MENU_SURVIVALSETUP:
        if (MEOS_SURVIVALSETUP_MAP.numOptions == 0)
            MEOS_SURVIVALSETUP_MAP.numOptions = Menu_ListSurvivalMaps(MEOSN_SURVIVALSETUP_MAP, MEOSV_SURVIVALSETUP_MAP);
        Menu_CheckLevelSetupRows(&M_SURVIVALSETUP, &ud.config.SurvivalPlayers);
        break;

    case MENU_EPISODE:
    {
        bool const showUserMap = Menu_GetPendingSimpleGameMode() != MENU_SIMPLE_GAMEMODE_DUKEMATCH;
        Menu_UpdateEpisodeMenu(showUserMap);
        if (g_previousMenu == MENU_GAMEMODE || g_previousMenu == MENU_PLAYERCOUNT)
            m->parentID = g_previousMenu;
        else
            m->parentID = MENU_MAIN;

        M_EPISODE.currentEntry = g_addonNum != ADDON_NONE
            ? Menu_GetActiveContentEntryIndex()
            : (g_developerMode ? clamp(g_simplePendingVolume, 0, max(g_volumeCnt - 1, 0)) : 0);
        break;
    }

    case MENU_EXTRACONTENT:
    {
        Menu_PrepareAddonEpisodeEntries();
        M_EXTRACONTENT.numEntries = MENU_ADDON_EPISODE_COUNT;
        M_EXTRACONTENT.currentEntry = 0;
        MMF_Top_ExtraContent.pos.y = 68 << 16;

        for (int32_t i = 0; i < MENU_ADDON_EPISODE_COUNT; ++i)
        {
            if (g_addonNum == Menu_AddonEpisodes[i].addonNum)
            {
                M_EXTRACONTENT.currentEntry = i;
                break;
            }
        }

        m->parentID = MENU_EPISODE;
        break;
    }

    case MENU_LEVELSELECT:
        m->parentID = MENU_EPISODE;
        MEO_LEVEL.linkID = g_maxDefinedSkill == 0 ? MENU_NULL : MENU_SKILL;
        Menu_PopulateSimpleLevelMenu(g_simplePendingVolume >= 0 ? g_simplePendingVolume : M_EPISODE.currentEntry);
        break;

    case MENU_LEVELREPLAY:
        Menu_PopulateReplayLevelMenu();
        break;

    case MENU_SKILL:
        Menu_RefreshSkillMenuNames();
        break;

    case MENU_ADDONMESSAGE:
        m->parentID = g_previousMenu == MENU_EXTRACONTENT || g_previousMenu == MENU_MAIN ? g_previousMenu : MENU_EPISODE;
        ((MenuMessage_t *)m->object)->linkID = m->parentID;
        g_addonMessageWaitForInputRelease = 1;
        I_ClearAllInput();
        break;

    case MENU_USERMAP:
        // terrible hack
        if (g_previousMenu != MENU_SKILL && g_previousMenu != MENU_USERMAP)
            m->parentID = g_previousMenu;
        break;
    }

#ifdef __ANDROID__
    if (m->menuID == MENU_TOUCHBUTTONS)
        AndroidToggleButtonEditor();
#endif

    switch (m->type)
    {
    case TextForm:
        Menu_StartTextInput();
        break;
    default:
        break;
    }
}

int Menu_Change(MenuID_t cm)
{
    Menu_t * beginMenu = m_currentMenu;

    cm = VM_OnEventWithReturn(EVENT_CHANGEMENU, g_player[screenpeek].ps->i, screenpeek, cm);

    if (cm == MENU_PREVIOUS)
    {
        m_currentMenu = m_previousMenu;
        g_currentMenu = g_previousMenu;
    }
    else if (cm == MENU_CLOSE)
        Menu_Close(myconnectindex);
    else if (cm >= 0)
    {
        Menu_t * search = Menu_FindFiltered(cm);

        if (search == NULL)
            return 0; // intentional, so that users don't use any random value as "don't change"

        // security
        if (search->type == Verify &&
            search->parentID != MENU_PREVIOUS &&
            search->parentID != MENU_CLOSE &&
            search->parentID != g_currentMenu)
            return 1;

        m_previousMenu = m_currentMenu;
        g_previousMenu = g_currentMenu;
        m_currentMenu = search;
        g_currentMenu = search->menuID;
    }
    else
        return 1;

    if (FURY)
    {
        Menu_t * parent = m_currentMenu, * result = NULL;

        while (parent != NULL && parent->menuID != MENU_OPTIONS && parent->menuID != MENU_MAIN && parent->menuID != MENU_MAIN_INGAME)
        {
            result = parent = Menu_FindFiltered(parent->parentID);
        }

        m_parentMenu = result;

        if (result)
        {
            Menu_MaybeSetSelectionToChild(result, m_currentMenu->menuID);
            Menu_AboutToStartDisplaying(result);
        }
    }

    Menu_MaybeSetSelectionToChild(m_currentMenu, beginMenu->menuID);
    Menu_AboutToStartDisplaying(m_currentMenu);
    Menu_ChangingTo(m_currentMenu);

#if !defined EDUKE32_TOUCH_DEVICES
    m_menuchange_watchpoint = 1;
#endif

    return 0;
}










int G_CheckPlayerColor(int color)
{
    for (int i : MEOSV_PLAYER_COLOR)
        if (i == color)
            return color;

    return -1;
}


int32_t Menu_DetermineSpecialState(MenuEntry_t *entry)
{
    if (entry == NULL)
        return 0;

    if (entry->type == String)
    {
        if (((MenuString_t*)entry->entry)->editfield)
            return 1;
    }
    else if (entry->type == Option)
    {
        if (((MenuOption_t*)entry->entry)->options->currentEntry >= 0)
            return 2;
    }
    else if (entry->type == Custom2Col)
    {
        if (((MenuCustom2Col_t*)entry->entry)->screenOpen)
            return 2;
    }

    return 0;
}

int32_t Menu_IsTextInput(Menu_t *cm)
{
    switch (m_currentMenu->type)
    {
        case Verify:
        case TextForm:
        case FileSelect:
        case Message:
        case List:
            return 1;
            break;
        case Panel:
            return 0;
            break;
        case Menu:
        {
            auto menu  = (MenuMenu_t *)cm->object;
            auto entry = menu->entrylist[menu->currentEntry];
            return Menu_DetermineSpecialState(entry);
        }
            break;
    }

    return 0;
}

static inline int32_t Menu_BlackTranslucentBackgroundOK(MenuID_t cm)
{
    switch (cm)
    {
        case MENU_COLCORR:
        case MENU_COLCORR_INGAME:
            return 0;
            break;
        default:
            return 1;
            break;
    }

    return 1;
}

static inline int32_t Menu_UpdateScreenOK(MenuID_t cm)
{
    switch (cm)
    {
        case MENU_LOAD:
        case MENU_SAVE:
        case MENU_LOADVERIFY:
        case MENU_LOADDELVERIFY:
        case MENU_SAVEVERIFY:
        case MENU_SAVEDELVERIFY:
            return 0;
            break;
        default:
            return 1;
            break;
    }

    return 1;
}


/*
    Code below this point is entirely general,
    so if you want to change or add a menu,
    chances are you should scroll up.
*/

void Menu_Open(uint8_t playerID)
{
    bool const openingGameMenu = (g_player[playerID].ps->gm & MODE_GAME) != 0;
    g_player[playerID].ps->gm |= MODE_MENU;

    if (openingGameMenu)
        I_LockNonPrimaryMenuGamepads(1000);

    I_ClearAllInput();

    mouseReadAbs(&m_prevmousepos, &g_mouseAbs);
    m_mouselastactivity = -M_MOUSETIMEOUT;

#if !defined EDUKE32_TOUCH_DEVICES
    m_mousewake_watchpoint = 0;
#endif

    mouseLockToWindow(0);
}

void Menu_Close(uint8_t playerID)
{
    auto & gm = g_player[playerID].ps->gm;
    if (gm & (MODE_GAME | MODE_DEMO))
    {
        if (gm & MODE_MENU)
            I_ClearAllInput();

        // The following lines are here so that you cannot close the menu when no game is running.
        gm &= ~MODE_MENU;
        mouseLockToWindow(1);

        if ((!g_netServer && (ud.multimode < 2 || G_HaveSplitScreen() || g_dukeMatchMode)) && ud.recstat != 2)
        {
            ready2send = 1;
            totalclock = ototalclock;
            CAMERACLOCK = (int32_t) totalclock;
            CAMERADIST = 65536;
            m_animation.start = 0;
            m_animation.length = 0;

            // Reset next-viewscreen-redraw counter.
            // XXX: are there any other cases like that in need of handling?
            for (int vscrIndex = 0; vscrIndex < MAX_ACTIVE_VIEWSCREENS; vscrIndex++)
            {
                if (g_activeVscrSprite[vscrIndex] >= 0)
                    actor[g_activeVscrSprite[vscrIndex]].t_data[0] = (int32_t) totalclock;
            }
        }

        walock[TILE_SAVESHOT] = CACHE1D_FREE;
        G_UpdateScreenArea();
        S_PauseSounds(ud.pause_on || (ud.recstat == 2 && g_demo_paused));
    }
}

static int32_t x_widescreen_left(void)
{
    return (320<<15) - scale(240<<15, xdim, ydim);
}

static int32_t xdim_from_320_16(int32_t x)
{
    const int32_t screenwidth = scale(240<<16, xdim, ydim);
    return scale(x + (screenwidth>>1) - (160<<16), xdim, screenwidth);
}
static int32_t ydim_from_200_16(int32_t y)
{
    y = mulscale16(y + rotatesprite_y_offset - (200<<15), rotatesprite_yxaspect) + (200<<15);
    return scale(y, ydim, 200<<16);
}

static void Menu_BlackRectangle(int32_t x, int32_t y, int32_t width, int32_t height, int32_t orientation)
{
    const int32_t xscale = divscale16(width, tilesiz[0].x<<16), yscale = divscale16(height, tilesiz[0].y<<16);

    rotatesprite_(x, y, max(xscale, yscale), 0, 0, 127, ud.shadow_pal, (orientation&(1|32))|2|8|16, 0, 0, xdim_from_320_16(x), ydim_from_200_16(y), xdim_from_320_16(x + width), ydim_from_200_16(y + height));
}

enum MenuTextFlags_t
{
    MT_Selected = 1<<0,
    MT_Disabled = 1<<1,
    MT_XCenter  = 1<<2,
    MT_XRight   = 1<<3,
    MT_YCenter  = 1<<4,
    MT_Literal  = 1<<5,
    MT_RightSide = 1<<6,
};

static void Menu_GetFmt(const MenuFont_t *font, uint8_t const status, int32_t *s, int32_t *z)
{
    if (status & MT_Selected)
        *s = VM_OnEventWithReturn(EVENT_MENUSHADESELECTED, -1, myconnectindex, sintable[(timer120()<<5)&2047]>>12);
    else
        *s = font->shade_deselected;
    // sum shade values
    if (status & MT_Disabled)
        *s += font->shade_disabled;

    if (FURY && status & MT_Selected)
        *z += (*z >> 4);
}

static vec2_t Menu_Text(int32_t x, int32_t y, const MenuFont_t *font, const char *t, uint8_t status, int32_t ydim_upper, int32_t ydim_lower)
{
    int32_t s, p, ybetween = font->between.y;
    int32_t f = font->textflags;
    if (status & MT_XCenter)
        f |= TEXT_XCENTER;
    if (status & MT_XRight)
        f |= TEXT_XRIGHT;
    if (status & MT_YCenter)
    {
        f |= TEXT_YCENTER | TEXT_YOFFSETZERO;
        ybetween = font->emptychar.y; // <^ the battle against 'Q'
    }
    if (status & MT_Literal)
        f |= TEXT_LITERALESCAPE | TEXT_NOLOCALE;

    int32_t z = font->zoom;

    if (status & MT_Disabled)
        p = (status & MT_RightSide) ? font->pal_disabled_right : font->pal_disabled;
    else if (status & MT_Selected)
        p = (status & MT_RightSide) ? font->pal_selected_right : font->pal_selected;
    else
        p = (status & MT_RightSide) ? font->pal_deselected_right : font->pal_deselected;

    Menu_GetFmt(font, status, &s, &z);

    return G_ScreenText(font->tilenum, x, y, z, 0, 0, t, s, p, g_textstat, 0, font->emptychar.x, font->emptychar.y, font->between.x, ybetween, f, 0, ydim_upper, xdim-1, ydim_lower);
}

#if 0
static vec2_t Menu_TextSize(int32_t x, int32_t y, const MenuFont_t *font, const char *t, uint8_t status)
{
    int32_t f = font->textflags;
    if (status & MT_Literal)
        f |= TEXT_LITERALESCAPE | TEXT_NOLOCALE;

    return G_ScreenTextSize(font->tilenum, x, y, font->zoom, 0, t, g_textstat, font->emptychar.x, font->emptychar.y, font->between.x, font->between.y, f, 0, 0, xdim-1, ydim-1);
}
#endif

static int32_t Menu_FindOptionLinearSearch(MenuOption_t *object, const int32_t query, uint16_t searchstart, uint16_t searchend)
{
    for (int i = searchstart; i < searchend; ++i)
        if (object->options->optionValues[i] == query)
            return i;

    return -1;
}

static int32_t Menu_FindOptionBinarySearch(MenuOption_t *object, const int32_t query, uint16_t searchstart, uint16_t searchend)
{
    const uint16_t thissearch    = (searchstart + searchend) / 2;
    const int      isIdentityMap = object->options->optionValues == NULL;
    const int32_t  destination   = isIdentityMap ? (int32_t)thissearch : object->options->optionValues[thissearch];
    const int32_t  difference    = query - destination;

    Bassert(!isIdentityMap || query >= 0);

    if (difference == 0)
        return thissearch;
    else if (searchstart == searchend)
        return -1;
    else if (difference > 0)
    {
        if (thissearch == searchend)
            return -1;
        searchstart = thissearch + 1;
    }
    else if (difference < 0)
    {
        if (thissearch == searchstart)
            return -1;
        searchend = thissearch - 1;
    }

    return Menu_FindOptionBinarySearch(object, query, searchstart, searchend);
}

static int32_t Menu_MouseOutsideBounds(vec2_t const * const pos, const int32_t x, const int32_t y, const int32_t width, const int32_t height)
{
    return pos->x < x || pos->x >= x + width || pos->y < y || pos->y >= y + height;
}

static void Menu_RunScrollbar(Menu_t *cm, MenuMenuFormat_t const * const format, const int32_t totalextent, int32_t * const scrollPos, const int32_t rightedge, const vec2_t origin)
{
    if (totalextent > klabs(format->bottomcutoff))
    {
        int32_t scrollTile = (ud.menu_scrollbartilenum >= 0) ? ud.menu_scrollbartilenum : -1;
        int32_t scrollTileTop = (ud.menu_scrollbartilenum >= 0) ? ud.menu_scrollbartilenum + 1 : -1;
        int32_t scrollTileBottom = (ud.menu_scrollbartilenum >= 0) ? ud.menu_scrollbartilenum + 2 : -1;
        int32_t scrollTileCursor = (ud.menu_scrollbartilenum >= 0) ? ud.menu_scrollbartilenum + 3 : SELECTDIR;

        const int32_t scrollwidth = (scrollTile >= 0) ? tilesiz[scrollTile].x*ud.menu_scrollbarz : tilesiz[scrollTileCursor].x*ud.menu_scrollcursorz;
        const int32_t scrollx = origin.x + rightedge - scrollwidth, scrolly = origin.y + format->pos.y;
        const int32_t scrollheight = klabs(format->bottomcutoff) - format->pos.y;
        int32_t scrollregionstart = scrolly;
        int32_t scrollregionend = scrolly + scrollheight;
        if (ud.menu_scrollbartilenum >= 0)
        {
            scrollregionstart += tilesiz[scrollTileTop].y*ud.menu_scrollbarz;
            scrollregionend -= tilesiz[scrollTileBottom].y*ud.menu_scrollbarz;
        }
        const int32_t scrollregionheight = scrollregionend - scrollregionstart - (tilesiz[scrollTileCursor].y*ud.menu_scrollcursorz);
        const int32_t scrollPosMax = totalextent - klabs(format->bottomcutoff);

        if (scrollTile >= 0)
        {
            // draw the scrollbar (minus the top tile) twice to fill the gaps between tiles
            if (tilesiz[scrollTile].y > 0)
            {
                for (int32_t y = scrollregionstart + ((tilesiz[scrollTileTop].y == 0)*tilesiz[scrollTile].y*ud.menu_scrollbarz); y < scrollregionend; y += tilesiz[scrollTile].y*ud.menu_scrollbarz)
                    rotatesprite(scrollx, y - (ud.menu_scrollbarz>>1), ud.menu_scrollbarz, 0, scrollTile, 0, 0, 26, 0, 0, xdim-1, ydim_from_200_16(scrollregionend));
            }
            rotatesprite_fs(scrollx, scrollregionend - (ud.menu_scrollbarz>>1), ud.menu_scrollbarz, 0, scrollTileBottom, 0, 0, 26);

            if (tilesiz[scrollTile].y > 0)
            {
                for (int32_t y = scrollregionstart; y < scrollregionend; y += tilesiz[scrollTile].y*ud.menu_scrollbarz)
                    rotatesprite(scrollx, y, ud.menu_scrollbarz, 0, scrollTile, 0, 0, 26, 0, 0, xdim-1, ydim_from_200_16(scrollregionend));
            }
            rotatesprite_fs(scrollx, scrolly, ud.menu_scrollbarz, 0, scrollTileTop, 0, 0, 26);
            rotatesprite_fs(scrollx, scrollregionend, ud.menu_scrollbarz, 0, scrollTileBottom, 0, 0, 26);
        }
        else
            Menu_BlackRectangle(scrollx, scrolly, scrollwidth, scrollheight, 1);

        rotatesprite_fs(scrollx + ((scrollwidth>>17)<<16) - ((tilesiz[scrollTileCursor].x>>1)*ud.menu_scrollcursorz), scrollregionstart + scale(scrollregionheight, *scrollPos, scrollPosMax), ud.menu_scrollcursorz, 0, scrollTileCursor, 0, 0, 26);

        if (cm == m_currentMenu && !m_mousecaught && MOUSEACTIVECONDITIONAL(g_mouseClickState == MOUSE_PRESSED || g_mouseClickState == MOUSE_HELD))
        {
            const int32_t scrolltilehalfheight = (tilesiz[scrollTileCursor].y>>1)*ud.menu_scrollcursorz;
            const int32_t scrollregiony = scrollregionstart + scrolltilehalfheight;

            // region between the y-midline of the arrow at the extremes scrolls proportionally
            if (!Menu_MouseOutsideBounds(&m_mousepos, scrollx, scrollregiony, scrollwidth, scrollregionheight))
            {
                *scrollPos = scale(m_mousepos.y - scrollregiony, scrollPosMax, scrollregionheight);

                m_mousecaught = 1;
            }
            // region outside the y-midlines clamps to the extremes
            else if (!Menu_MouseOutsideBounds(&m_mousepos, scrollx, scrolly, scrollwidth, scrollheight))
            {
                if (m_mousepos.y > scrolly + ((scrollheight>>17)<<16))
                    *scrollPos = scrollPosMax;
                else
                    *scrollPos = 0;

                m_mousecaught = 1;
            }
        }
    }
}

typedef enum MenuMovement_t
{
    MM_Up = 1,
    MM_End = 3,
    MM_Down = 4,
    MM_Home = 12,
    MM_Left = 16,
    MM_AllTheWayLeft = 48,
    MM_Right = 64,
    MM_AllTheWayRight = 192,
    MM_Swap = 80,
} MenuMovement_t;

static MenuEntry_t *Menu_RunInput_Menu_MovementVerify(MenuMenu_t *menu);
static MenuEntry_t *Menu_RunInput_Menu_Movement(MenuMenu_t *menu, MenuMovement_t direction);
static void Menu_RunInput_EntryLink_Activate(MenuEntry_t *entry);
static void Menu_RunInput_EntryOptionList_MovementVerify(MenuOption_t *object);
static void Menu_RunInput_EntryOptionList_Movement(MenuOption_t *object, MenuMovement_t direction);
static int32_t Menu_RunInput_EntryOption_Modify(MenuEntry_t *entry, MenuOption_t *object, int32_t newValueIndex);
static int32_t Menu_RunInput_EntryOption_Movement(MenuEntry_t *entry, MenuOption_t *object, MenuMovement_t direction);
static int32_t Menu_RunInput_EntryOption_Activate(MenuEntry_t *entry, MenuOption_t *object);
static int32_t Menu_RunInput_EntryOptionList_Activate(MenuEntry_t *entry, MenuOption_t *object);
static void Menu_RunInput_EntryCustom2Col_Activate(MenuEntry_t *entry);
static void Menu_RunInput_EntryRangeInt32_MovementVerify(MenuEntry_t *entry, MenuRangeInt32_t *object, int32_t newValue);
static void Menu_RunInput_EntryRangeInt32_MovementArbitrary(MenuEntry_t *entry, MenuRangeInt32_t *object, int32_t newValue);
static void Menu_RunInput_EntryRangeInt32_Movement(MenuEntry_t *entry, MenuRangeInt32_t *object, MenuMovement_t direction);
static void Menu_RunInput_EntryRangeFloat_MovementVerify(MenuEntry_t *entry, MenuRangeFloat_t *object, float newValue);
static void Menu_RunInput_EntryRangeFloat_MovementArbitrary(MenuEntry_t *entry, MenuRangeFloat_t *object, float newValue);
static void Menu_RunInput_EntryRangeFloat_Movement(MenuEntry_t *entry, MenuRangeFloat_t *object, MenuMovement_t direction);
#ifdef MENU_ENABLE_RANGEDOUBLE
static void Menu_RunInput_EntryRangeDouble_MovementVerify(/*MenuEntry_t *entry, */MenuRangeDouble_t *object, double newValue);
static void Menu_RunInput_EntryRangeDouble_MovementArbitrary(/*MenuEntry_t *entry, */MenuRangeDouble_t *object, double newValue);
static void Menu_RunInput_EntryRangeDouble_Movement(/*MenuEntry_t *entry, */MenuRangeDouble_t *object, MenuMovement_t direction);
#endif
static void Menu_RunInput_EntryString_Activate(MenuEntry_t *entry);
static void Menu_RunInput_EntryString_Submit(/*MenuEntry_t *entry, */MenuString_t *object);
static void Menu_RunInput_EntryString_Cancel(/*MenuEntry_t *entry, */MenuString_t *object);
static void Menu_RunInput_FileSelect_MovementVerify(MenuFileSelect_t *object);
static void Menu_RunInput_FileSelect_Movement(MenuFileSelect_t *object, MenuMovement_t direction);
static void Menu_RunInput_FileSelect_Select(MenuFileSelect_t *object);

static int32_t M_RunMenu_Menu(Menu_t *cm, MenuMenu_t *menu, MenuEntry_t *currentry, int32_t state, const vec2_t origin, int actually_draw)
{
    int32_t totalHeight = 0;

    // RIP MenuGroup_t b. 2014-03-?? d. 2014-11-29
    {
        int32_t e;
        const int32_t y_upper = menu->format->pos.y;
        const int32_t y_lower = klabs(menu->format->bottomcutoff);
        int32_t y = 0;
        int32_t calculatedentryspacing = 0;

        if (menu->format->bottomcutoff < 0)
        {
            int32_t totalheight = 0, numvalidentries = 0;

            for (e = 0; e < menu->numEntries; ++e)
            {
                MenuEntry_t *entry = menu->entrylist[e];

                if (entry == NULL || (entry->flags & MEF_Hidden))
                    continue;

                ++numvalidentries;

                // assumes height == font->get_yline()!
                totalheight += entry->getHeight();
            }

            calculatedentryspacing = (klabs(menu->format->bottomcutoff) - menu->format->pos.y - totalheight) / (numvalidentries > 1 ? numvalidentries - 1 : 1);
        }

        // totalHeight calculating pass
        for (e = 0; e < menu->numEntries; ++e)
        {
            MenuEntry_t *entry = menu->entrylist[e];

            if (entry == NULL || (entry->flags & MEF_Hidden))
                continue;

            int32_t const height = entry->getHeight();

            y += height;
            totalHeight = y;
            y += (!calculatedentryspacing || calculatedentryspacing > entry->getMarginBottom()) ? entry->getMarginBottom() : calculatedentryspacing;
        }
        y = 0;

        int32_t ydim_upper, ydim_lower;
        if (y_upper + totalHeight > y_lower)
        {
            ydim_upper = ydim_from_200_16(origin.y + y_upper);
            ydim_lower = ydim_from_200_16(origin.y + y_lower);
        }
        else
        {
            ydim_upper = 0;
            ydim_lower = ydim-1;
        }

        for (e = 0; e < menu->numEntries; ++e)
        {
            MenuEntry_t *entry = menu->entrylist[e];

            if (entry == NULL || (entry->flags & MEF_Hidden))
                continue;

            int32_t const indent = entry->getIndent();
            int32_t x = menu->format->pos.x;

            uint8_t status = 0;
            if (e == menu->currentEntry)
                status |= MT_Selected;
            if (entry->flags & (MEF_Disabled|MEF_LookDisabled))
                status |= MT_Disabled;
            if (entry->format->width == 0)
                status |= MT_XCenter;

            int const dodraw = entry->type != Spacer && actually_draw &&
                               0 <= y - menu->scrollPos + entry->font->get_yline() &&
                               y - menu->scrollPos <= klabs(menu->format->bottomcutoff) - menu->format->pos.y;

            int32_t const height = entry->getHeight(); // max(textsize.y, entry->font->get_yline()); // bluefont Q ruins this
            int32_t const padding = entry->font->get_yoffset();
            status |= MT_YCenter;
            int32_t const y_internal = origin.y + y_upper + y + ((height>>17)<<16) + (padding>>1) - menu->scrollPos;

            vec2_t textsize{};
            if (dodraw && entry->name != nullptr)
                textsize = Menu_Text(origin.x + x + indent, y_internal, entry->font, entry->name, status, ydim_upper, ydim_lower);

            if (entry->format->width < 0)
                status |= MT_XRight;

            if (dodraw && (status & MT_Selected) && state != 1 && (cm == nullptr || cm->menuID != MENU_LEVELREPLAY)
                && entry->format != &MEF_LevelSetupMap)
            {
                if (status & MT_XCenter)
                {
                    Menu_DrawCursorLeft(origin.x + (MENU_MARGIN_CENTER<<16) + entry->font->cursorCenterPosition, y_internal, entry->font->cursorScale);
                    Menu_DrawCursorRight(origin.x + (MENU_MARGIN_CENTER<<16) - entry->font->cursorCenterPosition, y_internal, entry->font->cursorScale);
                }
                else
                    Menu_DrawCursorLeft(origin.x + x + indent - entry->font->cursorLeftPosition, y_internal, entry->font->cursorScale);
            }

            if (entry->name != nullptr && entry->name[0] != '\0')
                status |= MT_RightSide;

            // need this up here to avoid race conditions
            entry->ybottom = (entry->ytop = y_upper + y) + height;

            if (dodraw)
            {
                const int32_t mousex = origin.x + x - ((status & MT_XCenter) ? ((textsize.x>>17)<<16) : 0);
                const int32_t mousey = origin.y + y_upper + y - menu->scrollPos;
                int32_t mousewidth = (status & MT_XCenter) ? textsize.x : klabs(entry->format->width);

                if (entry->name)
                    x += klabs(entry->format->width);

                switch (entry->type)
                {
                    case Spacer:
                        break;
                    case Dummy:
                        if (MOUSEACTIVECONDITIONAL(state != 1 && cm == m_currentMenu && !Menu_MouseOutsideBounds(&m_mousepos, mousex, mousey, mousewidth, height)))
                        {
                            if (MOUSEWATCHPOINTCONDITIONAL(Menu_MouseOutsideBounds(&m_prevmousepos, mousex, mousey, mousewidth, height)))
                            {
                                menu->currentEntry = e;
                                Menu_RunInput_Menu_MovementVerify(menu);
                            }
                        }
                        break;
                    case Link:
                        if (MOUSEACTIVECONDITIONAL(state != 1 && cm == m_currentMenu && !Menu_MouseOutsideBounds(&m_mousepos, mousex, mousey, mousewidth, height)))
                        {
                            if (MOUSEWATCHPOINTCONDITIONAL(Menu_MouseOutsideBounds(&m_prevmousepos, mousex, mousey, mousewidth, height)))
                            {
                                menu->currentEntry = e;
                                Menu_RunInput_Menu_MovementVerify(menu);
                            }

                            if (!m_mousecaught && g_mouseClickState == MOUSE_RELEASED && !Menu_MouseOutsideBounds(&m_mousedownpos, mousex, mousey, mousewidth, height))
                            {
                                menu->currentEntry = e;
                                Menu_RunInput_Menu_MovementVerify(menu);

                                if (entry->flags & MEF_Disabled)
                                    break;

                                Menu_RunInput_EntryLink_Activate(entry);

                                if (g_player[myconnectindex].ps->gm&MODE_MENU) // for skill selection
                                    S_PlaySound(PISTOL_BODYHIT);

                                m_mousecaught = 1;
                            }
                        }
                        break;
                    case Option:
                    {
                        int32_t currentOption;
                        auto object = (MenuOption_t*)entry->entry;

                        // if unsorted, use linear search; otherwise use binary search
                        auto searchFunc = object->options->features & 4 ? Menu_FindOptionLinearSearch : Menu_FindOptionBinarySearch;
                        currentOption = searchFunc(object, object->data == NULL ? Menu_EntryOptionSource(entry, object->currentOption) : *object->data, 0, object->options->numOptions);

                        if (currentOption >= 0)
                            object->currentOption = currentOption;

                        int32_t optiontextx = origin.x + x;
                        const int32_t optiontexty = origin.y + y_upper + y - menu->scrollPos;

                        uint8_t optionStatus = status;
                        int32_t const assignInputPlayer = Menu_GetAssignInputPlayer(entry);
                        if (assignInputPlayer >= 0 && currentOption >= 0 && currentOption < object->options->numOptions
                            && Menu_IsAssignInputUnavailable(assignInputPlayer, object->options->optionValues[currentOption]))
                            optionStatus |= MT_Disabled;

                        const vec2_t optiontextsize = Menu_Text(optiontextx, optiontexty + ((height>>17)<<16), object->font,
                            currentOption < 0 ? MenuCustom : currentOption < object->options->numOptions ? object->options->optionNames[currentOption] : "",
                            optionStatus, ydim_upper, ydim_lower);

                        if (!(status & MT_XRight))
                            mousewidth += optiontextsize.x;
                        else
                            optiontextx -= optiontextsize.x;

                        // a centred value without a name
                        int32_t const optionmousex = (status & (MT_XCenter|MT_RightSide)) == MT_XCenter ? mousex - ((optiontextsize.x>>17)<<16) : mousex;

                        if (MOUSEACTIVECONDITIONAL(state != 1 && cm == m_currentMenu && !Menu_MouseOutsideBounds(&m_mousepos, optionmousex, mousey, mousewidth, height)))
                        {
                            if (MOUSEWATCHPOINTCONDITIONAL(Menu_MouseOutsideBounds(&m_prevmousepos, optionmousex, mousey, mousewidth, height)))
                            {
                                menu->currentEntry = e;
                                Menu_RunInput_Menu_MovementVerify(menu);
                            }

                            if (!m_mousecaught && g_mouseClickState == MOUSE_RELEASED && !Menu_MouseOutsideBounds(&m_mousedownpos, optionmousex, mousey, mousewidth, height))
                            {
                                menu->currentEntry = e;
                                Menu_RunInput_Menu_MovementVerify(menu);

                                if (entry->flags & MEF_Disabled)
                                    break;

                                Menu_RunInput_EntryOption_Activate(entry, object);

                                S_PlaySound(PISTOL_BODYHIT);

                                m_mousecaught = 1;
                            }
                        }

                        break;
                    }
                    case Custom2Col:
                    {
                        auto object = (MenuCustom2Col_t*)entry->entry;
                        int32_t const objectHeight = height; // object->font->get_yline();
                        int32_t const columnWidth = object->columnWidth;
                        int32_t columnx[2] =
                        {
                            origin.x + x - ((status & MT_XRight) ? columnWidth : 0),
                            origin.x + x + ((status & MT_XRight) ? 0 : columnWidth),
                        };
                        const int32_t columny = origin.y + y_upper + y - menu->scrollPos;

                        vec2_t const columnTextSize[2] =
                        {
                            Menu_Text(columnx[0], columny + ((height>>17)<<16), object->font, object->key[*object->column[0]], menu->currentColumn == 0 ? status : (status & ~MT_Selected), ydim_upper, ydim_lower),
                            Menu_Text(columnx[1], columny + ((height>>17)<<16), object->font, object->key[*object->column[1]], menu->currentColumn == 1 ? status : (status & ~MT_Selected), ydim_upper, ydim_lower),
                        };

                        if (!(status & MT_XRight))
                        {
                            mousewidth += columnWidth + columnTextSize[1].x;
                        }
                        else
                        {
                            columnx[0] -= columnTextSize[0].x;
                            columnx[1] -= columnTextSize[1].x;
                        }

                        if (MOUSEACTIVECONDITIONAL(state != 1 && cm == m_currentMenu && !Menu_MouseOutsideBounds(&m_mousepos, mousex, mousey, mousewidth, height)))
                        {
                            if (MOUSEWATCHPOINTCONDITIONAL(Menu_MouseOutsideBounds(&m_prevmousepos, mousex, mousey, mousewidth, height)))
                            {
                                menu->currentEntry = e;
                                Menu_RunInput_Menu_MovementVerify(menu);
                            }

                            for (int c = 1; c >= 0; --c)
                            {
                                if (!Menu_MouseOutsideBounds(&m_mousepos, columnx[c], mousey, columnTextSize[c].x, objectHeight))
                                {
                                    if (MOUSEWATCHPOINTCONDITIONAL(Menu_MouseOutsideBounds(&m_prevmousepos, columnx[c], mousey, columnTextSize[c].x, objectHeight)))
                                    {
                                        menu->currentColumn = c;
                                    }

                                    if (!m_mousecaught && g_mouseClickState == MOUSE_RELEASED && !Menu_MouseOutsideBounds(&m_mousedownpos, columnx[c], mousey, columnTextSize[c].x, objectHeight))
                                    {
                                        menu->currentEntry = e;
                                        Menu_RunInput_Menu_MovementVerify(menu);
                                        menu->currentColumn = c;

                                        if (entry->flags & MEF_Disabled)
                                            break;

                                        Menu_RunInput_EntryCustom2Col_Activate(entry);

                                        S_PlaySound(PISTOL_BODYHIT);

                                        m_mousecaught = 1;
                                    }

                                    break;
                                }
                            }
                        }
                        break;
                    }
                    case RangeInt32:
                    {
                        auto object = (MenuRangeInt32_t*)entry->entry;

                        int32_t s, p;
                        int32_t z = entry->font->cursorScale;
                        Menu_GetFmt(object->font, status|MT_RightSide, &s, &z);

                        if (status & MT_Disabled)
                            p = ud.slidebar_paldisabled;
                        else if (status & MT_Selected)
                            p = ud.slidebar_palselected;
                        else
                            p = 0;

                        const int32_t slidebarwidth = mulscale16(tilesiz[SLIDEBAR].x * ud.menu_slidebarz, z);
                        const int32_t slidebarheight = mulscale16(tilesiz[SLIDEBAR].y * ud.menu_slidebarz, z);

                        if (status & MT_XRight)
                            x -= slidebarwidth;
                        else
                            mousewidth += slidebarwidth;

                        const int32_t slidebarx = origin.x + x;
                        const int32_t slidebary = origin.y + y_upper + y + (((height - slidebarheight)>>17)<<16) - menu->scrollPos;

                        rotatesprite_ybounds(slidebarx, slidebary, mulscale16(ud.menu_slidebarz, z), 0, SLIDEBAR, s, p, 2|8|16, ydim_upper, ydim_lower);

                        const int32_t slideregionwidth = mulscale16((tilesiz[SLIDEBAR].x * ud.menu_slidebarz) - (ud.menu_slidebarmargin<<1) - (tilesiz[SLIDEBAR+1].x * ud.menu_slidecursorz), z);
                        const int32_t slidepointx = slidebarx + mulscale16(ud.menu_slidebarmargin, z)
                                                  + scale(slideregionwidth, clamp(*object->variable - object->min, 0, object->max - object->min), object->max - object->min);
                        const int32_t slidepointy = slidebary + mulscale16((((tilesiz[SLIDEBAR].y>>1) * ud.menu_slidebarz) - ((tilesiz[SLIDEBAR+1].y>>1) * ud.menu_slidecursorz)), z);

                        rotatesprite_ybounds(slidepointx, slidepointy, mulscale16(ud.menu_slidecursorz, z), 0, SLIDEBAR+1, s, p, 2|8|16, ydim_upper, ydim_lower);

                        if (object->flags & DisplayTypeMask)
                        {
                            status |= MT_XRight;

                            int32_t onehundredpercent = object->onehundredpercent;
                            if (onehundredpercent == 0)
                                onehundredpercent = object->max;

                            switch (object->flags & DisplayTypeMask)
                            {
                                case DisplayTypeInteger:
                                    Bsprintf(tempbuf, "%d", *object->variable);
                                    break;
                                case DisplayTypePercent:
                                    Bsprintf(tempbuf, "%d%%", roundscale(*object->variable, 100, onehundredpercent));
                                    break;
                                case DisplayTypeNormalizedDecimal:
                                    Bsprintf(tempbuf, "%.2f", (double) *object->variable / (double) onehundredpercent);
                                    break;
                            }

                            Menu_Text(origin.x + x - (4<<16), origin.y + y_upper + y + ((height>>17)<<16) - menu->scrollPos, object->font, tempbuf, status, ydim_upper, ydim_lower);
                        }

                        if (MOUSEACTIVECONDITIONAL(state != 1 && cm == m_currentMenu && !Menu_MouseOutsideBounds(&m_mousepos, mousex, mousey, mousewidth, height)))
                        {
                            if (MOUSEWATCHPOINTCONDITIONAL(Menu_MouseOutsideBounds(&m_prevmousepos, mousex, mousey, mousewidth, height)))
                            {
                                menu->currentEntry = e;
                                Menu_RunInput_Menu_MovementVerify(menu);
                            }

                            if (!m_mousecaught && (g_mouseClickState == MOUSE_PRESSED || g_mouseClickState == MOUSE_HELD))
                            {
                                const int32_t slidepointhalfwidth = mulscale16((((tilesiz[SLIDEBAR+1].x)*ud.menu_slidecursorz)>>1) + ud.menu_slidebarmargin, z);
                                const int32_t slideregionx = slidebarx + slidepointhalfwidth;

                                menu->currentEntry = e;
                                Menu_RunInput_Menu_MovementVerify(menu);

                                if (entry->flags & MEF_Disabled)
                                    break;

                                // region between the x-midline of the slidepoint at the extremes slides proportionally
                                if (!Menu_MouseOutsideBounds(&m_mousepos, slideregionx, mousey, slideregionwidth, height))
                                {
                                    Menu_RunInput_EntryRangeInt32_MovementArbitrary(entry, object, roundscale(object->max - object->min, m_mousepos.x - slideregionx, slideregionwidth) + object->min);

                                    m_mousecaught = 1;
                                }
                                // region outside the x-midlines clamps to the extremes
                                else if (!Menu_MouseOutsideBounds(&m_mousepos, slidebarx, mousey, slidebarwidth, height))
                                {
                                    if (m_mousepos.x > slideregionx + ((slideregionwidth>>17)<<16))
                                        Menu_RunInput_EntryRangeInt32_MovementVerify(entry, object, object->max);
                                    else
                                        Menu_RunInput_EntryRangeInt32_MovementVerify(entry, object, object->min);

                                    m_mousecaught = 1;
                                }
                            }
                        }

                        break;
                    }
                    case RangeFloat:
                    {
                        auto object = (MenuRangeFloat_t*)entry->entry;

                        int32_t s, p;
                        int32_t z = entry->font->cursorScale;
                        Menu_GetFmt(object->font, status|MT_RightSide, &s, &z);

                        if (status & MT_Disabled)
                            p = ud.slidebar_paldisabled;
                        else if (status & MT_Selected)
                            p = ud.slidebar_palselected;
                        else
                            p = 0;

                        const int32_t slidebarwidth = mulscale16(tilesiz[SLIDEBAR].x * ud.menu_slidebarz, z);
                        const int32_t slidebarheight = mulscale16(tilesiz[SLIDEBAR].y * ud.menu_slidebarz, z);

                        if (status & MT_XRight)
                            x -= slidebarwidth;
                        else
                            mousewidth += slidebarwidth;

                        const int32_t slidebarx = origin.x + x;
                        const int32_t slidebary = origin.y + y_upper + y + (((height - slidebarheight)>>17)<<16) - menu->scrollPos;

                        rotatesprite_ybounds(slidebarx, slidebary, mulscale16(ud.menu_slidebarz, z), 0, SLIDEBAR, s, p, 2|8|16, ydim_upper, ydim_lower);

                        const int32_t slideregionwidth = mulscale16((tilesiz[SLIDEBAR].x * ud.menu_slidebarz) - (ud.menu_slidebarmargin<<1) - (tilesiz[SLIDEBAR+1].x * ud.menu_slidecursorz), z);
                        const int32_t slidepointx = slidebarx + mulscale16(ud.menu_slidebarmargin, z)
                                                  + Blrintf((float) slideregionwidth * clamp(*object->variable - object->min, 0.f, object->max - object->min) / (object->max - object->min));
                        const int32_t slidepointy = slidebary + mulscale16(((tilesiz[SLIDEBAR].y>>1) * ud.menu_slidebarz) - ((tilesiz[SLIDEBAR+1].y>>1) * ud.menu_slidecursorz), z);

                        rotatesprite_ybounds(slidepointx, slidepointy, mulscale16(ud.menu_slidecursorz, z), 0, SLIDEBAR+1, s, p, 2|8|16, ydim_upper, ydim_lower);

                        if (object->flags & DisplayTypeMask)
                        {
                            status |= MT_XRight;

                            float onehundredpercent = object->onehundredpercent;
                            if (onehundredpercent == 0.f)
                                onehundredpercent = 1.f;

                            switch (object->flags & DisplayTypeMask)
                            {
                                case DisplayTypeInteger:
                                    Bsprintf(tempbuf, "%.2f", *object->variable);
                                    break;
                                case DisplayTypePercent:
                                    Bsprintf(tempbuf, "%ld%%", lrintf(*object->variable * 100.f / onehundredpercent));
                                    break;
                                case DisplayTypeNormalizedDecimal:
                                    Bsprintf(tempbuf, "%.2f", *object->variable / onehundredpercent);
                                    break;
                            }

                            Menu_Text(origin.x + x - (4<<16), origin.y + y_upper + y + ((height>>17)<<16) - menu->scrollPos, object->font, tempbuf, status, ydim_upper, ydim_lower);
                        }

                        if (MOUSEACTIVECONDITIONAL(state != 1 && cm == m_currentMenu && !Menu_MouseOutsideBounds(&m_mousepos, mousex, mousey, mousewidth, height)))
                        {
                            if (MOUSEWATCHPOINTCONDITIONAL(Menu_MouseOutsideBounds(&m_prevmousepos, mousex, mousey, mousewidth, height)))
                            {
                                menu->currentEntry = e;
                                Menu_RunInput_Menu_MovementVerify(menu);
                            }

                            if (!m_mousecaught && (g_mouseClickState == MOUSE_PRESSED || g_mouseClickState == MOUSE_HELD))
                            {
                                const int32_t slidepointhalfwidth = mulscale16((((tilesiz[SLIDEBAR+1].x)*ud.menu_slidecursorz)>>1) + ud.menu_slidebarmargin, z);
                                const int32_t slideregionx = slidebarx + slidepointhalfwidth;

                                menu->currentEntry = e;
                                Menu_RunInput_Menu_MovementVerify(menu);

                                if (entry->flags & MEF_Disabled)
                                    break;

                                // region between the x-midline of the slidepoint at the extremes slides proportionally
                                if (!Menu_MouseOutsideBounds(&m_mousepos, slideregionx, mousey, slideregionwidth, height))
                                {
                                    Menu_RunInput_EntryRangeFloat_MovementArbitrary(entry, object, (object->max - object->min) * (m_mousepos.x - slideregionx) / slideregionwidth + object->min);

                                    m_mousecaught = 1;
                                }
                                // region outside the x-midlines clamps to the extremes
                                else if (!Menu_MouseOutsideBounds(&m_mousepos, slidebarx, mousey, slidebarwidth, height))
                                {
                                    if (m_mousepos.x > slideregionx + (slideregionwidth>>17<<16))
                                        Menu_RunInput_EntryRangeFloat_MovementVerify(entry, object, object->max);
                                    else
                                        Menu_RunInput_EntryRangeFloat_MovementVerify(entry, object, object->min);

                                    m_mousecaught = 1;
                                }
                            }
                        }

                        break;
                    }
#ifdef MENU_ENABLE_RANGEDOUBLE
                    case RangeDouble:
                    {
                        MenuRangeDouble_t *object = (MenuRangeDouble_t*)entry->entry;

                        int32_t s, p;
                        int32_t z = entry->font->cursorScale;
                        Menu_GetFmt(object->font, status|MT_RightSide, &s, &z);

                        if (status & MT_Disabled)
                            p = ud.slidebar_paldisabled;
                        else if (status & MT_Selected)
                            p = ud.slidebar_palselected;
                        else
                            p = 0;

                        const int32_t slidebarwidth = mulscale16(tilesiz[SLIDEBAR].x * ud.menu_slidebarz, z);
                        const int32_t slidebarheight = mulscale16(tilesiz[SLIDEBAR].y * ud.menu_slidebarz, z);

                        if (status & MT_XRight)
                            x -= slidebarwidth;
                        else
                            mousewidth += slidebarwidth;

                        const int32_t slidebarx = origin.x + x;
                        const int32_t slidebary = origin.y + y_upper + y + (((height - slidebarheight)>>17)<<16) - menu->scrollPos;

                        rotatesprite_ybounds(slidebarx, slidebary, mulscale16(ud.menu_slidebarz, z), 0, SLIDEBAR, s, p, 2|8|16, ydim_upper, ydim_lower);

                        const int32_t slideregionwidth = mulscale16((tilesiz[SLIDEBAR].x * ud.menu_slidebarz) - (ud.menu_slidebarmargin<<1) - (tilesiz[SLIDEBAR+1].x * ud.menu_slidecursorz), z);
                        const int32_t slidepointx = slidebarx + mulscale16(ud.menu_slidebarmargin, z)
                                                  + lrint((double) slideregionwidth * clamp(*object->variable - object->min, 0., object->max - object->min) / (object->max - object->min));
                        const int32_t slidepointy = slidebary + mulscale16(((tilesiz[SLIDEBAR].y)>>1 * ud.menu_slidebarz) - ((tilesiz[SLIDEBAR+1].y)>>1 * ud.menu_slidecursorz), z);

                        rotatesprite_ybounds(slidepointx, slidepointy, mulscale16(ud.menu_slidecursorz, z), 0, SLIDEBAR+1, s, p, 2|8|16, ydim_upper, ydim_lower);

                        if (object->flags & DisplayTypeMask)
                        {
                            status |= MT_XRight;

                            double onehundredpercent = object->onehundredpercent;
                            if (onehundredpercent == 0.)
                                onehundredpercent = 1.;

                            switch (object->flags & DisplayTypeMask)
                            {
                                case DisplayTypeInteger:
                                    Bsprintf(tempbuf, "%.2f", *object->variable);
                                    break;
                                case DisplayTypePercent:
                                    Bsprintf(tempbuf, "%ld%%", lrint(*object->variable * 100. / onehundredpercent));
                                    break;
                                case DisplayTypeNormalizedDecimal:
                                    Bsprintf(tempbuf, "%.2f", *object->variable / onehundredpercent);
                                    break;
                            }

                            Menu_Text(origin.x + x - (4<<16), origin.y + y_upper + y + ((height>>17)<<16) - menu->scrollPos, object->font, tempbuf, status, ydim_upper, ydim_lower);
                        }

                        if (MOUSEACTIVECONDITIONAL(state != 1 && cm == m_currentMenu && !Menu_MouseOutsideBounds(&m_mousepos, mousex, mousey, mousewidth, height)))
                        {
                            if (MOUSEWATCHPOINTCONDITIONAL(Menu_MouseOutsideBounds(&m_prevmousepos, mousex, mousey, mousewidth, height)))
                            {
                                menu->currentEntry = e;
                                Menu_RunInput_Menu_MovementVerify(menu);
                            }

                            if (!m_mousecaught && (g_mouseClickState == MOUSE_PRESSED || g_mouseClickState == MOUSE_HELD))
                            {
                                const int32_t slidepointhalfwidth = mulscale16((((tilesiz[SLIDEBAR+1].x)*ud.menu_slidecursorz)>>1) + ud.menu_slidebarmargin, z);
                                const int32_t slideregionx = slidebarx + slidepointhalfwidth;

                                menu->currentEntry = e;
                                Menu_RunInput_Menu_MovementVerify(menu);

                                if (entry->flags & MEF_Disabled)
                                    break;

                                // region between the x-midline of the slidepoint at the extremes slides proportionally
                                if (!Menu_MouseOutsideBounds(&m_mousepos, slideregionx, mousey, slideregionwidth, height))
                                {
                                    Menu_RunInput_EntryRangeDouble_MovementArbitrary(/*entry, */object, (object->max - object->min) * (m_mousepos.x - slideregionx) / slideregionwidth + object->min);

                                    m_mousecaught = 1;
                                }
                                // region outside the x-midlines clamps to the extremes
                                else if (!Menu_MouseOutsideBounds(&m_mousepos, slidebarx, mousey, slidebarwidth, height))
                                {
                                    if (m_mousepos.x > slideregionx + ((slideregionwidth>>17)<<16))
                                        Menu_RunInput_EntryRangeDouble_MovementVerify(/*entry, */object, object->max);
                                    else
                                        Menu_RunInput_EntryRangeDouble_MovementVerify(/*entry, */object, object->min);

                                    m_mousecaught = 1;
                                }
                            }
                        }

                        break;
                    }
#endif
                    case String:
                    {
                        auto object = (MenuString_t*)entry->entry;

                        vec2_t dim{};
                        int32_t stringx = x;
                        const int32_t stringy = origin.y + y_upper + y + ((height>>17)<<16) - menu->scrollPos;
                        int32_t h = entry->font->get_yline();

                        if (entry == currentry && object->editfield != NULL)
                        {
                            dim = Menu_Text(origin.x + stringx, stringy, object->font, object->editfield, (status & ~MT_Disabled) | MT_Literal, ydim_upper, ydim_lower);
                            if (h < dim.y)
                                h = dim.y;

                            Menu_DrawCursorText(origin.x + x + dim.x + (1<<16), stringy, h, ydim_upper, ydim_lower);
                        }
                        else if (object->variable != nullptr)
                        {
                            dim = Menu_Text(origin.x + stringx, stringy, object->font, object->variable, status, ydim_upper, ydim_lower);
                            if (h < dim.y)
                                h = dim.y;
                        }

                        if (!(status & MT_XRight))
                        {
                            if (entry->name)
                                mousewidth += dim.x;
                        }
                        else
                            stringx -= dim.x;

                        if (MOUSEACTIVECONDITIONAL(cm == m_currentMenu && !Menu_MouseOutsideBounds(&m_mousepos, mousex, mousey, mousewidth, h)))
                        {
                            if (state != 1 && Menu_MouseOutsideBounds(&m_prevmousepos, mousex, mousey, mousewidth, h))
                            {
                                menu->currentEntry = e;
                                Menu_RunInput_Menu_MovementVerify(menu);
                            }

    #ifndef EDUKE32_TOUCH_DEVICES
                            if (!m_mousecaught && g_mouseClickState == MOUSE_RELEASED && !Menu_MouseOutsideBounds(&m_mousepos, mousex, mousey, mousewidth, h) && !Menu_MouseOutsideBounds(&m_mousedownpos, mousex, mousey, mousewidth, h))
    #endif
                            {
                                if (entry == currentry && object->editfield != NULL)
                                {
                                    Menu_RunInput_EntryString_Submit(/*entry, */object);

                                    S_PlaySound(PISTOL_BODYHIT);

                                    m_mousecaught = 1;
                                }
                                else if (state != 1)
                                {
                                    menu->currentEntry = e;
                                    Menu_RunInput_Menu_MovementVerify(menu);

                                    if (entry->flags & MEF_Disabled)
                                        break;

                                    Menu_RunInput_EntryString_Activate(entry);

                                    S_PlaySound(PISTOL_BODYHIT);

                                    m_mousecaught = 1;
                                }
                            }
                        }

                        break;
                    }
                }
            }

            // prepare for the next line
            y += height;
            y += (!calculatedentryspacing || calculatedentryspacing > entry->getMarginBottom()) ? entry->getMarginBottom() : calculatedentryspacing;
        }

        // draw indicators if applicable
        if (actually_draw)
            Menu_RunScrollbar(cm, menu->format, y_upper + totalHeight, &menu->scrollPos, 320<<16, origin);
    }

    return totalHeight;
}

static void Menu_RunOptionList(Menu_t *cm, MenuEntry_t *entry, MenuOption_t *object, const vec2_t origin)
{
    int32_t e, y = 0;
    const int32_t y_upper = object->options->menuFormat->pos.y;
    const int32_t y_lower = object->options->menuFormat->bottomcutoff;
    int32_t calculatedentryspacing = object->options->getMarginBottom();

    // assumes height == font->get_yline()!
    if (calculatedentryspacing < 0)
        calculatedentryspacing = (-calculatedentryspacing - object->options->font->get_yline()) / (object->options->numOptions - 1) - object->options->font->get_yline();

    int32_t totalHeight = 0;
    for (e = 0; e < object->options->numOptions; ++e)
    {
        int32_t const height = object->options->font->get_yline();

        y += height;
        totalHeight = y;
        y += calculatedentryspacing;
    }
    y = 0;

    int32_t ydim_upper, ydim_lower;
    if (y_upper + totalHeight > y_lower)
    {
        ydim_upper = ydim_from_200_16(origin.y + y_upper);
        ydim_lower = ydim_from_200_16(origin.y + y_lower);
    }
    else
    {
        ydim_upper = 0;
        ydim_lower = ydim-1;
    }

    for (e = 0; e < object->options->numOptions; ++e)
    {
        int32_t const x = object->options->menuFormat->pos.x;

        uint8_t status = 0;
        if (e == object->options->currentEntry)
            status |= MT_Selected;
        if (object->options->entryFormat->width == 0)
            status |= MT_XCenter;

        int const dodraw = 0 <= y - object->options->scrollPos + object->options->font->get_yline() &&
                           y - object->options->scrollPos <= object->options->menuFormat->bottomcutoff - object->options->menuFormat->pos.y;

        int32_t const height = object->options->font->get_yline(); // max(textsize.y, object->options->font->get_yline());
        status |= MT_YCenter;
        int32_t const y_internal = origin.y + y_upper + y + ((height>>17)<<16) - object->options->scrollPos;

        vec2_t textsize;
        if (dodraw)
            textsize = Menu_Text(origin.x + x, y_internal, object->options->font, object->options->optionNames[e], status, ydim_upper, ydim_lower);

        if (object->options->entryFormat->width < 0)
            status |= MT_XRight;

        if (dodraw && (status & MT_Selected))
        {
            if (status & MT_XCenter)
            {
                Menu_DrawCursorLeft(origin.x + (MENU_MARGIN_CENTER<<16) + object->options->font->cursorCenterPosition, y_internal, object->options->font->cursorScale);
                Menu_DrawCursorRight(origin.x + (MENU_MARGIN_CENTER<<16) - object->options->font->cursorCenterPosition, y_internal, object->options->font->cursorScale);
            }
            else
                Menu_DrawCursorLeft(origin.x + x - object->options->font->cursorLeftPosition, y_internal, object->options->font->cursorScale);
        }

        if (dodraw)
        {
            const int32_t mousex = origin.x + x - ((status & MT_XCenter) ? ((textsize.x>>17)<<16) : 0);
            const int32_t mousey = origin.y + y_upper + y - object->options->scrollPos;
            const int32_t mousewidth = (status & MT_XCenter) ? textsize.x : klabs(object->options->entryFormat->width);

            if (MOUSEACTIVECONDITIONAL(cm == m_currentMenu && !Menu_MouseOutsideBounds(&m_mousepos, mousex, mousey, mousewidth, object->options->font->get_yline())))
            {
                if (MOUSEWATCHPOINTCONDITIONAL(Menu_MouseOutsideBounds(&m_prevmousepos, mousex, mousey, mousewidth, object->options->font->get_yline())))
                {
                    object->options->currentEntry = e;
                }

                if (!m_mousecaught && g_mouseClickState == MOUSE_RELEASED && !Menu_MouseOutsideBounds(&m_mousedownpos, mousex, mousey, mousewidth, object->options->font->get_yline()))
                {
                    object->options->currentEntry = e;

                    if (!Menu_RunInput_EntryOptionList_Activate(entry, object))
                        S_PlaySound(PISTOL_BODYHIT);

                    m_mousecaught = 1;
                }
            }
        }

        // prepare for the next line
        y += height;
        y += calculatedentryspacing;
    }

    // draw indicators if applicable
    Menu_RunScrollbar(cm, object->options->menuFormat, y_upper + totalHeight, &object->options->scrollPos, 320<<16, origin);
}

static int32_t Menu_RunInput_MouseAdvance(void)
{
    return MOUSEACTIVECONDITIONAL(!m_mousecaught && g_mouseClickState == MOUSE_RELEASED);
}

static int32_t Menu_RunInput_MouseReturn_status;

#if !defined EDUKE32_TOUCH_DEVICES
static void Menu_Run_MouseReturn(Menu_t *cm, const vec2_t origin)
{
    if (!MOUSEACTIVECONDITION)
        return;

    if (cm->menuID == MENU_MAIN)
        return;

    uint32_t const posx = tilesiz[SELECTDIR].y * SELECTDIR_z;

    rotatesprite_(origin.x + posx, 0, SELECTDIR_z, 512, SELECTDIR,
                  Menu_RunInput_MouseReturn_status ? 4 - (sintable[(timer120() << 4) & 2047] >> 11) : 6, 0,
                  2 | 8 | 16 | RS_ALIGN_L, MOUSEALPHA, 0, xdim_from_320_16(origin.x + x_widescreen_left()), 0,
                  xdim_from_320_16(origin.x + x_widescreen_left() + ((posx>>17)<<16)), ydim - 1);
}
#endif

static int32_t Menu_RunInput_MouseReturn(void)
{
#if !defined EDUKE32_TOUCH_DEVICES
    if (!MOUSEACTIVECONDITION)
    {
        Menu_RunInput_MouseReturn_status = 0;
        return 0;
    }
#endif

    if (g_currentMenu == MENU_MAIN)
        return 0;

    const int32_t MouseReturnRegionX = x_widescreen_left();

    vec2_t backbuttonbound = { ((tilesiz[SELECTDIR].y * SELECTDIR_z)>>17)<<16, tilesiz[SELECTDIR].x * SELECTDIR_z };

    if (!Menu_MouseOutsideBounds(&m_mousepos, MouseReturnRegionX, 0, backbuttonbound.x, backbuttonbound.y))
    {
#if !defined EDUKE32_TOUCH_DEVICES
        Menu_RunInput_MouseReturn_status = 1;
#else
        Menu_RunInput_MouseReturn_status = (g_mouseClickState == MOUSE_PRESSED || g_mouseClickState == MOUSE_HELD);
#endif

        return !m_mousecaught && g_mouseClickState == MOUSE_RELEASED && !Menu_MouseOutsideBounds(&m_mousedownpos, MouseReturnRegionX, 0, backbuttonbound.x, backbuttonbound.y);
    }

    Menu_RunInput_MouseReturn_status = 0;

    return 0;
}

static void Menu_Run_AbbreviateNameIntoBuffer(const char* name, int32_t entrylength)
{
    int32_t len = Bstrlen(name);
    Bstrncpy(tempbuf, name, ARRAY_SIZE(tempbuf));
    if (len > entrylength)
    {
        len = entrylength-3;
        tempbuf[len] = 0;
        while (len < entrylength)
            tempbuf[len++] = '.';
    }
    tempbuf[len] = 0;
}

static void Menu_Recurse(MenuID_t cm, const vec2_t origin)
{
    switch (cm)
    {
    case MENU_SAVECLEANVERIFY:
    case MENU_RESETSTATSVERIFY:
    case MENU_LOADVERIFY:
    case MENU_LOADDELVERIFY:
    case MENU_SAVEVERIFY:
    case MENU_SAVEDELVERIFY:
    case MENU_COLCORRRESETVERIFY:
    case MENU_KEYSRESETVERIFY:
    case MENU_KEYSCLASSICVERIFY:
    case MENU_JOYDEFAULTVERIFY:
    case MENU_KEYOVERRIDEVERIFY:
    case MENU_ADULTPASSWORD:
    case MENU_CHEATENTRY:
    case MENU_CHEAT_WARP:
    case MENU_CHEAT_SKILL:
        Menu_Run(m_previousMenu, origin);
        break;
    default:
        break;
    }
}

static void Menu_Run(Menu_t *cm, const vec2_t origin)
{
    Menu_Recurse(cm->menuID, origin);

    switch (cm->type)
    {
        case Verify:
        {
            auto object = (MenuVerify_t*)cm->object;

            Menu_Pre(cm->menuID);

            Menu_PreDrawBackground(cm->menuID, origin);

            Menu_PreDraw(cm->menuID, NULL, origin);

            Menu_DrawCursorLeft(origin.x + object->cursorpos.x, origin.y + object->cursorpos.y, 65536);

            break;
        }

        case Message:
        {
            auto object = (MenuMessage_t*)cm->object;

            Menu_Pre(cm->menuID);

            Menu_PreDrawBackground(cm->menuID, origin);

            Menu_PreDraw(cm->menuID, NULL, origin);

            Menu_DrawCursorLeft(origin.x + object->cursorpos.x, origin.y + object->cursorpos.y, 65536);

            break;
        }

        case TextForm:
        {
            auto object = (MenuTextForm_t*)cm->object;

            Menu_Pre(cm->menuID);

            Menu_PreDrawBackground(cm->menuID, origin);

            Menu_BlackRectangle(origin.x + (60<<16), origin.y + (86<<16), 200<<16, 28<<16, 0);

            mgametextcenter(origin.x, origin.y + (98<<16), object->instructions, TEXT_YBOTTOM);

            const char *displaytext = object->input;

            if (object->flags & MTF_Password)
            {
                size_t x;
                for (x = 0; x < Bstrlen(object->input); ++x)
                    tempbuf[x] = '*';
                tempbuf[x] = 0;

                displaytext = tempbuf;
            }

            const vec2_t textreturn = mgametextcenter(origin.x, origin.y + (102<<16), displaytext);

            Menu_PreDraw(cm->menuID, NULL, origin);

            int32_t const h = MF_Bluefont.get_yline();

            Menu_DrawCursorText(origin.x + (MENU_MARGIN_CENTER<<16) + ((textreturn.x>>17)<<16) + (1<<16), origin.y + (102<<16) + ((h>>17)<<16), h);

            break;
        }

        case FileSelect:
        {
            auto object = (MenuFileSelect_t*)cm->object;
            const int32_t MenuFileSelect_scrollbar_rightedge[2] = { 160<<16, 284<<16 };
            int32_t i, selected = 0;

            Menu_Pre(cm->menuID);

            Menu_PreDrawBackground(cm->menuID, origin);

            if (object->title != NoTitle)
                Menu_DrawTopBar(origin);


            // black translucent background underneath file lists
            Menu_BlackRectangle(origin.x + (36<<16), origin.y + (42<<16), 248<<16, 123<<16, 1|32);

            // path
            Bsnprintf(tempbuf, sizeof(tempbuf), "Path: %s", object->destination);
            mgametext(origin.x + object->format[0]->pos.x, origin.y + (32<<16), tempbuf);

            uint8_t column_status[2] = { 0, MT_RightSide };

            for (i = 0; i < 2; ++i)
            {
                if (object->findhigh[i])
                {
                    BUILDVFS_FIND_REC *dir;
                    int32_t y = 0;
                    const int32_t y_upper = object->format[i]->pos.y;
                    const int32_t y_lower = klabs(object->format[i]->bottomcutoff);

                    int32_t totalHeight = 0;
                    for (dir = object->findhigh[i]->usera; dir; dir = dir->next)
                    {
                        y += object->font[i]->get_yline();
                        totalHeight = y;
                        y += object->getMarginBottom(i);
                    }
                    y = 0;

                    int32_t ydim_upper, ydim_lower;
                    if (y_upper + totalHeight > y_lower)
                    {
                        ydim_upper = ydim_from_200_16(origin.y + y_upper);
                        ydim_lower = ydim_from_200_16(origin.y + y_lower);
                    }
                    else
                    {
                        ydim_upper = 0;
                        ydim_lower = ydim-1;
                    }

                    for (dir = object->findhigh[i]->usera; dir; dir = dir->next)
                    {
                        uint8_t status = column_status[i];
                        if (dir == object->findhigh[i] && object->currentList == i)
                            status |= MT_Selected;

                        // pal = dir->source==BUILDVFS_SOURCE_ZIP ? 8 : 2

                        Menu_Run_AbbreviateNameIntoBuffer(dir->name, USERMAPENTRYLENGTH);

                        const int32_t thisx = object->format[i]->pos.x;
                        const int32_t thisy = y - object->scrollPos[i];

                        int32_t const height = object->font[i]->get_yline();

                        if (0 <= thisy + height && thisy <= klabs(object->format[i]->bottomcutoff) - object->format[i]->pos.y)
                        {
                            status |= MT_YCenter;

                            const int32_t mousex = origin.x + thisx;
                            const int32_t mousey = origin.y + y_upper + thisy + ((height>>17)<<16);

                            vec2_t textdim = Menu_Text(mousex, mousey, object->font[i], tempbuf, status, ydim_upper, ydim_lower);

                            if (MOUSEACTIVECONDITIONAL(cm == m_currentMenu && !Menu_MouseOutsideBounds(&m_mousepos, mousex, mousey, textdim.x, object->font[i]->get_yline())))
                            {
                                if (MOUSEWATCHPOINTCONDITIONAL(Menu_MouseOutsideBounds(&m_prevmousepos, mousex, mousey, textdim.x, object->font[i]->get_yline())))
                                {
                                    object->findhigh[i] = dir;
                                    object->currentList = i;

                                    Menu_RunInput_FileSelect_MovementVerify(object);
                                }

                                if (!m_mousecaught && g_mouseClickState == MOUSE_RELEASED && !Menu_MouseOutsideBounds(&m_mousedownpos, mousex, mousey, textdim.x, object->font[i]->get_yline()))
                                {
                                    object->findhigh[i] = dir;
                                    object->currentList = i;

                                    Menu_RunInput_FileSelect_MovementVerify(object);

                                    m_mousecaught = 1;
                                    selected = 1;
                                }
                            }
                        }

                        y += object->font[i]->get_yline() + object->getMarginBottom(i);
                    }

                    Menu_RunScrollbar(cm, object->format[i], y_upper + totalHeight, &object->scrollPos[i], MenuFileSelect_scrollbar_rightedge[i], origin);
                }
            }

            Menu_PreDraw(cm->menuID, NULL, origin);

            if (object->title != NoTitle)
                Menu_DrawTopBarCaption(object->title, origin);

            if (selected)
            {
                Menu_RunInput_FileSelect_Select(object);

                S_PlaySound(PISTOL_BODYHIT);

                m_mousecaught = 1;
            }

            break;
        }

        case Panel:
        {
            auto object = (MenuPanel_t*)cm->object;

            Menu_Pre(cm->menuID);

            Menu_PreDrawBackground(cm->menuID, origin);

            if (object->title != NoTitle)
                Menu_DrawTopBar(origin);

            Menu_PreDraw(cm->menuID, NULL, origin);

            if (object->title != NoTitle)
                Menu_DrawTopBarCaption(object->title, origin);

            break;
        }

        case Menu:
        case List:
        {
            Menu_ValidateSelectionIsActive(cm);

            int32_t state;

            auto menu = (MenuMenu_t*)cm->object;
            MenuEntry_t *currentry = menu->entrylist[menu->currentEntry];

            state = Menu_DetermineSpecialState(currentry);

            if (state != 2)
            {
                Menu_Pre(cm->menuID);

                Menu_PreDrawBackground(cm->menuID, origin);

                if (menu->title != NoTitle)
                    Menu_DrawTopBar(origin);

                Menu_PreDraw(cm->menuID, currentry, origin);

                M_RunMenu_Menu(cm, menu, currentry, state, origin);
            }
            else
            {
                Menu_PreDrawBackground(cm->menuID, origin);

                if (menu->title != NoTitle)
                    Menu_DrawTopBar(origin);

                if (currentry->type == Option)
                {
                    if (currentry->name)
                        Menu_DrawTopBarCaption(currentry->name, origin);

                    Menu_PreOptionListDraw(currentry, origin);

                    Menu_RunOptionList(cm, currentry, (MenuOption_t*)currentry->entry, origin);
                }
                else if (currentry->type == Custom2Col)
                {
                    Menu_PreCustom2ColScreenDraw(currentry, origin);
                }
            }

            if ((currentry->type != Option || state != 2) && menu->title != NoTitle)
                Menu_DrawTopBarCaption(menu->title, origin);

            break;
        }
    }

#if !defined EDUKE32_TOUCH_DEVICES
    Menu_Run_MouseReturn(cm, origin);
#endif
}

/*
Note: When menus are exposed to scripting, care will need to be taken so that
a user cannot define an empty MenuEntryList, or one containing only spacers,
or else this function will recurse infinitely.
*/
static MenuEntry_t *Menu_RunInput_Menu_MovementVerify(MenuMenu_t *menu)
{
    return Menu_AdjustForCurrentEntryAssignment(menu);
}

static MenuEntry_t *Menu_RunInput_Menu_Movement(MenuMenu_t *menu, MenuMovement_t direction)
{
    if (menu->numEntries == 1)
        return menu->entrylist[menu->currentEntry];

    switch (direction)
    {
        case MM_End:
            menu->currentEntry = menu->numEntries;
            fallthrough__;
        case MM_Up:
                do
                {
                    --menu->currentEntry;
                    if (menu->currentEntry < 0)
                        return Menu_RunInput_Menu_Movement(menu, MM_End);
                }
                while (!Menu_IsEntryActive(menu->entrylist[menu->currentEntry]));
            break;

        case MM_Home:
            menu->currentEntry = -1;
            fallthrough__;
        case MM_Down:
                do
                {
                    ++menu->currentEntry;
                    if (menu->currentEntry >= menu->numEntries)
                        return Menu_RunInput_Menu_Movement(menu, MM_Home);
                }
                while (!Menu_IsEntryActive(menu->entrylist[menu->currentEntry]));
            break;

        case MM_Swap:
            menu->currentColumn = !menu->currentColumn;
            break;

        default:
            break;
    }

    return Menu_RunInput_Menu_MovementVerify(menu);
}

static void Menu_RunInput_EntryLink_Activate(MenuEntry_t *entry)
{
    int32_t const assignInputConnectionPlayer = Menu_GetAssignInputConnectionPlayer(entry);
    if (assignInputConnectionPlayer > 0)
    {
        // A second press right after the first must not undo it.
        static uint32_t changeClock;
        if (!Menu_IsAssignInputConnectionEditable() || (changeClock != 0 && timerGetTicks() - changeClock < 700))
            return;
        changeClock = timerGetTicks();

        if (G_IsSplitScreenPlayerActive(assignInputConnectionPlayer))
            G_DisconnectSplitScreenPlayer(assignInputConnectionPlayer);
        else
            G_AddSplitScreenPlayer(assignInputConnectionPlayer);

        Menu_PopulateAssignInputOptions();
        Menu_RunInput_Menu_MovementVerify(&M_ASSIGNINPUT);
        return;
    }

#ifdef SPLITSCREEN_DESKTOP_WIN32
    if (entry == &ME_GAMESETUP_CHECKUPDATES)
    {
        Menu_StartSplitScreenUpdateCheck();
        return;
    }

    if (entry == &ME_GAMESETUP_INSTALLUPDATE)
    {
        Menu_InstallSplitScreenUpdate();
        return;
    }
#endif

    if (entry == &ME_REPLAY_LEVEL_GOTO && Menu_IsReplayLevelCurrent(g_replayLevelSelectedIndex))
        return;

    if (entry == &ME_PLAYER_DISCONNECT)
    {
        int const playerNum = Menu_GetSelectedPlayerSetupPlayer();
        if (playerNum != myconnectindex && G_DisconnectSplitScreenPlayer(playerNum) == 0)
        {
            Menu_UpdatePlayerSetupEntries();
            Menu_RunInput_Menu_MovementVerify(&M_PLAYER);
        }
        return;
    }

    auto link = (MenuLink_t*)entry->entry;

    Menu_EntryLinkActivate(entry);

    Menu_AnimateChange(link->linkID, link->animation);
    I_ClearAllInput();
}

static void Menu_RunInput_EntryOptionList_MovementVerify(MenuOption_t *object)
{
    const int32_t listytop = object->options->menuFormat->pos.y;
    // assumes height == font->get_yline()!
    const int32_t unitheight = object->options->getMarginBottom() < 0 ? (-object->options->getMarginBottom() - object->options->font->get_yline()) / object->options->numOptions : (object->options->font->get_yline() + object->options->getMarginBottom());
    const int32_t ytop = listytop + object->options->currentEntry * unitheight;
    const int32_t ybottom = ytop + object->options->font->get_yline();

    if (ybottom - object->options->scrollPos > object->options->menuFormat->bottomcutoff)
        object->options->scrollPos = ybottom - object->options->menuFormat->bottomcutoff;
    else if (ytop - object->options->scrollPos < listytop)
        object->options->scrollPos = ytop - listytop;
}

static void Menu_RunInput_EntryOptionList_Movement(MenuOption_t *object, MenuMovement_t direction)
{
    switch (direction)
    {
        case MM_Up:
            --object->options->currentEntry;
            if (object->options->currentEntry >= 0)
                break;
            fallthrough__;
        case MM_End:
            object->options->currentEntry = object->options->numOptions-1;
            break;

        case MM_Down:
            ++object->options->currentEntry;
            if (object->options->currentEntry < object->options->numOptions)
                break;
            fallthrough__;
        case MM_Home:
            object->options->currentEntry = 0;
            break;

        default:
            break;
    }

    Menu_RunInput_EntryOptionList_MovementVerify(object);
}

static int32_t Menu_RunInput_EntryOption_Modify(MenuEntry_t *entry, MenuOption_t *object, int32_t newValueIndex)
{
    int32_t newValue = (object->options->optionValues == NULL) ? newValueIndex : object->options->optionValues[newValueIndex];
    if (!Menu_EntryOptionModify(entry, newValue))
    {
        object->currentOption = newValueIndex;

        if ((int32_t*)object->data != NULL) // NULL implies the functions will handle it
            *((int32_t*)object->data) = newValue;

        Menu_EntryOptionDidModify(entry);
        Menu_SettingsChanged();

        return 0;
    }

    return -1;
}

static int32_t Menu_RunInput_EntryOption_Movement(MenuEntry_t *entry, MenuOption_t *object, MenuMovement_t direction)
{
    int32_t newValueIndex = object->currentOption;

    switch (direction)
    {
        case MM_Left:
            --newValueIndex;
            if (newValueIndex >= 0)
                break;
            fallthrough__;
        case MM_AllTheWayRight:
            newValueIndex = object->options->numOptions-1;
            break;

        case MM_Right:
            ++newValueIndex;
            if (newValueIndex < object->options->numOptions)
                break;
            fallthrough__;
       case MM_AllTheWayLeft:
            newValueIndex = 0;
            break;

        default:
            break;
    }

    return Menu_RunInput_EntryOption_Modify(entry, object, newValueIndex);
}

static int32_t Menu_LevelSetupArrowClicked(int32_t const x)
{
    return !Menu_MouseOutsideBounds(&m_mousepos, (x - 14)<<16, (LEVELSETUP_MAP_Y - 12)<<16, 28<<16, 24<<16);
}

// L and R on a pad and the arrows with the mouse change the map from any row.
static void Menu_LevelSetupInput(MenuEntry_t * const mapEntry)
{
    MenuMovement_t movement;

    if (I_MenuTabLeft())
    {
        I_MenuTabLeftClear();
        movement = MM_Left;
    }
    else if (I_MenuTabRight())
    {
        I_MenuTabRightClear();
        movement = MM_Right;
    }
#if !defined EDUKE32_TOUCH_DEVICES
    else if (MOUSEACTIVECONDITIONAL(!m_mousecaught && g_mouseClickState == MOUSE_RELEASED)
             && (Menu_LevelSetupArrowClicked(LEVELSETUP_LEFT_X) || Menu_LevelSetupArrowClicked(LEVELSETUP_RIGHT_X)))
    {
        movement = Menu_LevelSetupArrowClicked(LEVELSETUP_LEFT_X) ? MM_Left : MM_Right;
        m_mousecaught = 1;
    }
#endif
    else
        return;

    Menu_RunInput_EntryOption_Movement(mapEntry, (MenuOption_t *)mapEntry->entry, movement);
    S_PlaySound(KICK_HIT);
}

static int32_t Menu_RunInput_EntryOption_Activate(MenuEntry_t *entry, MenuOption_t *object)
{
    if ((object->options->features & 2) || (object->options->numOptions > 0 && object->options->numOptions <= 5))
        return Menu_RunInput_EntryOption_Movement(entry, object, MM_Right);
    else
    {
        object->options->currentEntry = object->currentOption >= 0 ? object->currentOption : 0;
        Menu_RunInput_EntryOptionList_MovementVerify(object);

        return 0;
    }
}

static int32_t Menu_RunInput_EntryOptionList_Activate(MenuEntry_t *entry, MenuOption_t *object)
{
    if (!Menu_RunInput_EntryOption_Modify(entry, object, object->options->currentEntry))
    {
        object->options->currentEntry = -1;

        return 0;
    }

    return -1;
}

static void Menu_RunInput_EntryCustom2Col_Activate(MenuEntry_t *entry)
{
    auto object = (MenuCustom2Col_t*)entry->entry;

    Menu_Custom2ColScreen(/*entry*/);

    object->screenOpen = 1;
}

static void Menu_RunInput_EntryRangeInt32_MovementVerify(MenuEntry_t *entry, MenuRangeInt32_t *object, int32_t newValue)
{
    if (*object->variable != newValue)  // (a mouse drag repeats the same value every frame)
        Menu_SettingsChanged();
    if (!Menu_EntryRangeInt32Modify(entry, newValue))
        *object->variable = newValue;
}

static void Menu_RunInput_EntryRangeInt32_MovementArbitrary(MenuEntry_t *entry, MenuRangeInt32_t *object, int32_t newValue)
{
    if (object->flags & EnforceIntervals)
    {
        int32_t const range = object->max - object->min;
        int32_t const maxInterval = object->steps - 1;
        int32_t const newValueIndex = roundscale(newValue - object->min, maxInterval, range);
        newValue = newValueIndex * range / maxInterval + object->min;
    }

    Menu_RunInput_EntryRangeInt32_MovementVerify(entry, object, newValue);
}

static void Menu_RunInput_EntryRangeInt32_Movement(MenuEntry_t *entry, MenuRangeInt32_t *object, MenuMovement_t direction)
{
    int32_t const oldValue = *object->variable;
    int32_t const range = object->max - object->min;
    int32_t const maxInterval = object->steps - 1;
    int32_t const oldValueIndex = roundscale(oldValue - object->min, maxInterval, range);
    int32_t const oldValueQuantized = oldValueIndex * range / maxInterval + object->min;
    int32_t newValueIndex = oldValueIndex;

    switch (direction)
    {
        case MM_Left:
            if (oldValueQuantized >= oldValue)
                --newValueIndex;
            if (newValueIndex >= 0)
                break;
            fallthrough__;
        case MM_AllTheWayLeft:
            newValueIndex = 0;
            break;

        case MM_Right:
            if (oldValueQuantized <= oldValue)
                ++newValueIndex;
            if (newValueIndex <= maxInterval)
                break;
            fallthrough__;
        case MM_AllTheWayRight:
            newValueIndex = maxInterval;
            break;

        default:
            break;
    }

    int32_t const newValue = newValueIndex * range / maxInterval + object->min;
    Menu_RunInput_EntryRangeInt32_MovementVerify(entry, object, newValue);
}

static void Menu_RunInput_EntryRangeFloat_MovementVerify(MenuEntry_t *entry, MenuRangeFloat_t *object, float newValue)
{
    if (*object->variable != newValue)
        Menu_SettingsChanged();
    if (!Menu_EntryRangeFloatModify(entry, newValue))
    {
        *object->variable = newValue;
        Menu_EntryRangeFloatDidModify(entry);
    }
}

static void Menu_RunInput_EntryRangeFloat_MovementArbitrary(MenuEntry_t *entry, MenuRangeFloat_t *object, float newValue)
{
    if (object->flags & EnforceIntervals)
    {
        float const range = object->max - object->min;
        float const maxInterval = (float)(object->steps - 1);
        float const newValueIndex = rintf((newValue - object->min) * maxInterval / range);
        newValue = newValueIndex * range / maxInterval + object->min;
    }

    Menu_RunInput_EntryRangeFloat_MovementVerify(entry, object, newValue);
}

static void Menu_RunInput_EntryRangeFloat_Movement(MenuEntry_t *entry, MenuRangeFloat_t *object, MenuMovement_t direction)
{
    float const oldValue = *object->variable;
    float const range = object->max - object->min;
    float const maxInterval = (float)(object->steps - 1);
    float const oldValueIndexUnrounded = (oldValue - object->min) * maxInterval / range;
    float const oldValueIndex = rintf(oldValueIndexUnrounded);
    float const oldValueQuantized = oldValueIndex * range / maxInterval + object->min;
    float newValueIndex = oldValueIndex;

    switch (direction)
    {
        case MM_Left:
            if (oldValueQuantized >= oldValue)
                newValueIndex -= 1.f;
            if (newValueIndex >= 0.f)
                break;
            fallthrough__;
        case MM_AllTheWayLeft:
            newValueIndex = 0.f;
            break;

        case MM_Right:
            if (oldValueQuantized <= oldValue)
                newValueIndex += 1.f;
            if (newValueIndex <= maxInterval)
                break;
            fallthrough__;
        case MM_AllTheWayRight:
            newValueIndex = maxInterval;
            break;

        default:
            break;
    }

    float const newValue = newValueIndex * range / maxInterval + object->min;
    Menu_RunInput_EntryRangeFloat_MovementVerify(entry, object, newValue);
}

#ifdef MENU_ENABLE_RANGEDOUBLE
static void Menu_RunInput_EntryRangeDouble_MovementVerify(/*MenuEntry_t *entry, */MenuRangeDouble_t *object, double newValue)
{
    if (!Menu_EntryRangeDoubleModify(/*entry, newValue*/))
        *object->variable = newValue;
}

static void Menu_RunInput_EntryRangeDouble_MovementArbitrary(/*MenuEntry_t *entry, */MenuRangeDouble_t *object, double newValue)
{
    if (object->flags & EnforceIntervals)
    {
        double const range = object->max - object->min;
        double const maxInterval = object->steps - 1;
        double const newValueIndex = rint((newValue - object->min) * maxInterval / range);
        newValue = newValueIndex * range / maxInterval + object->min;
    }

    Menu_RunInput_EntryRangeDouble_MovementVerify(/*entry, */object, newValue);
}

static void Menu_RunInput_EntryRangeDouble_Movement(/*MenuEntry_t *entry, */MenuRangeDouble_t *object, MenuMovement_t direction)
{
    double const oldValue = *object->variable;
    double const range = object->max - object->min;
    double const maxInterval = object->steps - 1;
    double const oldValueIndex = rint((oldValue - object->min) * maxInterval / range);
    double const oldValueQuantized = oldValueIndex * range / maxInterval + object->min;
    double newValueIndex = oldValueIndex;

    switch (direction)
    {
        case MM_Left:
            if (oldValueQuantized >= oldValue)
                newValueIndex -= 1.;
            if (newValueIndex >= 0.)
                break;
            fallthrough__;
        case MM_AllTheWayLeft:
            newValueIndex = 0.;
            break;

        case MM_Right:
            if (oldValueQuantized <= oldValue)
                newValueIndex += 1.;
            if (newValueIndex <= maxInterval)
                break;
            fallthrough__;
        case MM_AllTheWayRight:
            newValueIndex = maxInterval;
            break;

        default:
            break;
    }

    double const newValue = newValueIndex * range / maxInterval + object->min;
    Menu_RunInput_EntryRangeDouble_MovementVerify(/*entry, */object, newValue);
}
#endif

static void Menu_RunInput_EntryString_Activate(MenuEntry_t *entry)
{
    auto object = (MenuString_t*)entry->entry;

    g_saveMenuActivatedDirectly = false;

    if (object->variable)
        Bstrncpyz(typebuf, object->variable, TYPEBUFSIZE);
    else
        typebuf[0] = '\0';
    object->editfield = typebuf;

    // this limitation is an arbitrary implementation detail
    if (object->bufsize > TYPEBUFSIZE)
        object->bufsize = TYPEBUFSIZE;

    Menu_EntryStringActivate(/*entry*/);

    if (g_saveMenuActivatedDirectly)
    {
        g_saveMenuActivatedDirectly = false;
        object->editfield = nullptr;
        return;
    }

    Menu_StartTextInput();
}

static void Menu_RunInput_EntryString_Submit(/*MenuEntry_t *entry, */MenuString_t *object)
{
    g_saveMenuNeedsRefresh = false;

    if (!Menu_EntryStringSubmit(/*entry, */object->editfield))
    {
        if (object->variable)
            strncpy(object->variable, object->editfield, object->bufsize);
        if (g_currentMenu != MENU_SAVE)  // (saving a game writes the config itself)
            Menu_SettingsChanged();
    }

    if (g_currentMenu == MENU_PLAYER && object == &MEO_PLAYER_NAME)
    {
        CommandName = nullptr;
        Menu_ApplySelectedPlayerSetup();
    }

    object->editfield = NULL;
    Menu_StopTextInput();

    if (g_saveMenuNeedsRefresh)
    {
        g_saveMenuNeedsRefresh = false;
        Menu_RefreshSaveMenuAfterSave();
    }
}

static void Menu_RunInput_EntryString_Cancel(/*MenuEntry_t *entry, */MenuString_t *object)
{
    Menu_EntryStringCancel(/*entry*/);

    object->editfield = NULL;
    Menu_StopTextInput();
}

static void Menu_RunInput_FileSelect_MovementVerify(MenuFileSelect_t *object)
{
    const int32_t listytop = object->format[object->currentList]->pos.y;
    const int32_t listybottom = klabs(object->format[object->currentList]->bottomcutoff);
    const int32_t ytop = listytop + object->findhigh[object->currentList]->type * (object->font[object->currentList]->get_yline() + object->getMarginBottom(object->currentList));
    const int32_t ybottom = ytop + object->font[object->currentList]->get_yline();

    if (ybottom - object->scrollPos[object->currentList] > listybottom)
        object->scrollPos[object->currentList] = ybottom - listybottom;
    else if (ytop - object->scrollPos[object->currentList] < listytop)
        object->scrollPos[object->currentList] = ytop - listytop;
}

static void Menu_RunInput_FileSelect_Movement(MenuFileSelect_t *object, MenuMovement_t direction)
{
    switch (direction)
    {
        case MM_Up:
            if (!object->findhigh[object->currentList])
                return;
            if (object->findhigh[object->currentList]->prev)
            {
                object->findhigh[object->currentList] = object->findhigh[object->currentList]->prev;
                break;
            }
            fallthrough__;
        case MM_End:
            object->findhigh[object->currentList] = object->findhigh[object->currentList]->userb;
            break;

        case MM_Down:
            if (!object->findhigh[object->currentList])
                return;
            if (object->findhigh[object->currentList]->next)
            {
                object->findhigh[object->currentList] = object->findhigh[object->currentList]->next;
                break;
            }
            fallthrough__;
        case MM_Home:
            object->findhigh[object->currentList] = object->findhigh[object->currentList]->usera;
            break;

        case MM_Swap:
            object->currentList = !object->currentList;
            break;

        default:
            break;
    }

    Menu_RunInput_FileSelect_MovementVerify(object);
}

static void Menu_RunInput_FileSelect_Select(MenuFileSelect_t *object)
{
    if (!object->findhigh[object->currentList])
        return;

    Bstrcat(object->destination, object->findhigh[object->currentList]->name);

    if (object->currentList == 0)
    {
        Bstrcat(object->destination, "/");
        Bcorrectfilename(object->destination, 1);
        Bstrcpy(object->lastdir, object->destination);

        Menu_FileSelectInit(object);
    }
    else
    {
        Menu_FileSelect(1);
    }
}

static void Menu_RunInput(Menu_t *cm)
{
    I_BeginMenuInputFrame();

    switch (cm->type)
    {
        case Panel:
        {
            auto panel = (MenuPanel_t*)cm->object;

            if (I_ReturnTrigger() || I_EscapeTrigger() || Menu_RunInput_MouseReturn())
            {
                I_ReturnTriggerClear();
                I_EscapeTriggerClear();
                m_mousecaught = 1;

                S_PlaySound(EXITMENUSOUND);

                Menu_AnimateChange(cm->parentID, cm->parentAnimation);
            }
            else if (I_PanelUp())
            {
                I_PanelUpClear();

                S_PlaySound(KICK_HIT);
                Menu_AnimateChange(panel->previousID, panel->previousAnimation);
            }
            else if (I_PanelDown() || Menu_RunInput_MouseAdvance())
            {
                I_PanelDownClear();
                m_mousecaught = 1;

                S_PlaySound(KICK_HIT);
                Menu_AnimateChange(panel->nextID, panel->nextAnimation);
            }
            break;
        }

        case TextForm:
        {
            auto object = (MenuTextForm_t*)cm->object;
            int32_t hitstate = I_EnterText(object->input, object->bufsize-1, 0);

            if (hitstate == -1 || Menu_RunInput_MouseReturn())
            {
                m_mousecaught = 1;

                S_PlaySound(EXITMENUSOUND);

                object->input = NULL;

                Menu_AnimateChange(cm->parentID, cm->parentAnimation);
                Menu_StopTextInput();
            }
            else if (hitstate == 1 || Menu_RunInput_MouseAdvance())
            {
                m_mousecaught = 1;

                Menu_TextFormSubmit(object->input);

                object->input = NULL;
                Menu_StopTextInput();
            }
            break;
        }

        case FileSelect:
        {
            auto object = (MenuFileSelect_t*)cm->object;

            if (I_ReturnTrigger() || Menu_RunInput_MouseReturn())
            {
                I_ReturnTriggerClear();
                m_mousecaught = 1;

                S_PlaySound(EXITMENUSOUND);

                object->destination[0] = 0;

                Menu_FileSelect(0);

                Menu_AnimateChange(cm->parentID, MA_Return);
            }
            else if (I_AdvanceTrigger())
            {
                I_AdvanceTriggerClear();

                Menu_RunInput_FileSelect_Select(object);

                S_PlaySound(PISTOL_BODYHIT);
            }
            else if (KB_KeyPressed(sc_Home))
            {
                KB_ClearKeyDown(sc_Home);

                Menu_RunInput_FileSelect_Movement(object, MM_Home);

                S_PlaySound(KICK_HIT);
            }
            else if (KB_KeyPressed(sc_End))
            {
                KB_ClearKeyDown(sc_End);

                Menu_RunInput_FileSelect_Movement(object, MM_End);

                S_PlaySound(KICK_HIT);
            }
            else if (KB_KeyPressed(sc_PgUp) || MOUSE_GetButtons() & M_WHEELUP)
            {
                int32_t i;

                BUILDVFS_FIND_REC *seeker = object->findhigh[object->currentList];

                KB_ClearKeyDown(sc_PgUp);
                MOUSE_ClearButton(M_WHEELUP);

                for (i = 0; i < 6; ++i)
                {
                    if (seeker && seeker->prev)
                        seeker = seeker->prev;
                }

                if (seeker)
                {
                    object->findhigh[object->currentList] = seeker;

                    Menu_RunInput_FileSelect_MovementVerify(object);

                    S_PlaySound(KICK_HIT);
                }
            }
            else if (KB_KeyPressed(sc_PgDn) || MOUSE_GetButtons() & M_WHEELDOWN)
            {
                int32_t i;

                BUILDVFS_FIND_REC *seeker = object->findhigh[object->currentList];

                KB_ClearKeyDown(sc_PgDn);
                MOUSE_ClearButton(M_WHEELDOWN);

                for (i = 0; i < 6; ++i)
                {
                    if (seeker && seeker->next)
                        seeker = seeker->next;
                }

                if (seeker)
                {
                    object->findhigh[object->currentList] = seeker;

                    Menu_RunInput_FileSelect_MovementVerify(object);

                    S_PlaySound(KICK_HIT);
                }
            }
            else if (I_MenuLeft() || I_MenuRight())
            {
                I_MenuLeftClear();
                I_MenuRightClear();

                if ((object->currentList ? object->fnlist.numdirs : object->fnlist.numfiles) > 0)
                {
                    Menu_RunInput_FileSelect_Movement(object, MM_Swap);

                    S_PlaySound(KICK_HIT);
                }
            }
            else if (I_MenuUp())
            {
                I_MenuUpClear();

                Menu_RunInput_FileSelect_Movement(object, MM_Up);

                S_PlaySound(KICK_HIT);
            }
            else if (I_MenuDown())
            {
                I_MenuDownClear();

                Menu_RunInput_FileSelect_Movement(object, MM_Down);

                S_PlaySound(KICK_HIT);
            }
            else
            {
                // JBF 20040208: seek to first name matching pressed character
                char ch2, ch;
                ch = KB_GetCh();
                if (ch > 0 && ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')))
                {
                    BUILDVFS_FIND_REC *seeker = object->findhigh[object->currentList]->usera;
                    if (ch >= 'a')
                        ch -= ('a'-'A');
                    while (seeker)
                    {
                        ch2 = seeker->name[0];
                        if (ch2 >= 'a' && ch2 <= 'z')
                            ch2 -= ('a'-'A');
                        if (ch2 == ch)
                            break;
                        seeker = seeker->next;
                    }
                    if (seeker)
                    {
                        object->findhigh[object->currentList] = seeker;

                        Menu_RunInput_FileSelect_MovementVerify(object);

                        S_PlaySound(KICK_HIT);
                    }
                }
            }

            Menu_PreInput(NULL);
            break;
        }

        case Message:
            if (cm->menuID == MENU_ADDONMESSAGE && g_addonMessageWaitForInputRelease)
            {
                if (I_CheckAllInput() || I_AdvanceTrigger() || I_ReturnTrigger() || I_EscapeTrigger())
                {
                    I_ClearAllInput();
                    Menu_PreInput(NULL);
                    break;
                }

                g_addonMessageWaitForInputRelease = 0;
            }

            if (I_ReturnTrigger() || Menu_RunInput_MouseReturn())
            {
                I_ReturnTriggerClear();
                m_mousecaught = 1;

                S_PlaySound(EXITMENUSOUND);

                Menu_AnimateChange(cm->parentID, cm->parentAnimation);
            }

            if (I_CheckAllInput())
            {
                auto message = (MenuMessage_t*)cm->object;

                I_ClearAllInput();

                S_PlaySound(EXITMENUSOUND);

                Menu_AnimateChange(message->linkID, message->animation);
            }

            Menu_PreInput(NULL);
            break;

        case Verify:
            if (g_currentMenu == MENU_KEYOVERRIDEVERIFY && KB_KeyPressed(sc_N))
            {
                // special case -- N sets key, but doesn't override other keybinds
                I_ReturnTriggerClear();
                KB_ClearKeyDown(sc_N);
                m_mousecaught = 1;

                Menu_Verify(2);

                Menu_AnimateChange(cm->parentID, cm->parentAnimation);

                S_PlaySound(PISTOL_BODYHIT);
            }
            else if (I_ReturnTrigger() || KB_KeyPressed(sc_N) || Menu_RunInput_MouseReturn())
            {
                I_ReturnTriggerClear();
                KB_ClearKeyDown(sc_N);
                m_mousecaught = 1;

                Menu_Verify(0);

                Menu_AnimateChange(cm->parentID, cm->parentAnimation);

                S_PlaySound(EXITMENUSOUND);
            }
            else if (I_AdvanceTrigger() || KB_KeyPressed(sc_Y) || Menu_RunInput_MouseAdvance())
            {
                auto verify = (MenuVerify_t*)cm->object;

                I_AdvanceTriggerClear();
                KB_FlushKeyboardQueue();
                KB_ClearKeyDown(sc_Y);
                m_mousecaught = 1;

                Menu_Verify(1);

                Menu_AnimateChange(verify->linkID, verify->animation);

                S_PlaySound(PISTOL_BODYHIT);
            }

            Menu_PreInput(NULL);
            break;

        case Menu:
        case List:
        {
            int32_t state;

            auto menu = (MenuMenu_t*)cm->object;
            MenuEntry_t *currentry = menu->entrylist[menu->currentEntry];

            state = Menu_DetermineSpecialState(currentry);

            if (state == 0)
            {
                bool entryActivated = false;

                if (currentry != NULL)
                switch (currentry->type)
                {
                    case Dummy:
                    case Spacer:
                        break;
                    case Link:
                        if (currentry->flags & MEF_Disabled)
                            break;
                        if (I_AdvanceTrigger())
                        {
                            I_AdvanceTriggerClear();

                            Menu_RunInput_EntryLink_Activate(currentry);
                            entryActivated = true;

                            if (g_player[myconnectindex].ps->gm&MODE_MENU) // for skill selection
                                S_PlaySound(PISTOL_BODYHIT);
                        }
                        break;
                    case Option:
                    {
                        auto object = (MenuOption_t*)currentry->entry;

                        if (currentry->flags & MEF_Disabled)
                            break;

                        if (I_AdvanceTrigger())
                        {
                            I_AdvanceTriggerClear();

                            Menu_RunInput_EntryOption_Activate(currentry, object);
                            entryActivated = true;

                            S_PlaySound(PISTOL_BODYHIT);
                        }
                        else if (I_MenuRight())
                        {
                            I_MenuRightClear();

                            Menu_RunInput_EntryOption_Movement(currentry, object, MM_Right);

                            S_PlaySound(PISTOL_BODYHIT);
                        }
                        else if (I_MenuLeft())
                        {
                            I_MenuLeftClear();

                            Menu_RunInput_EntryOption_Movement(currentry, object, MM_Left);

                            S_PlaySound(PISTOL_BODYHIT);
                        }
                    }
                        break;
                    case Custom2Col:
                        if (I_MenuLeft() || I_MenuRight())
                        {
                            I_MenuLeftClear();
                            I_MenuRightClear();

                            Menu_RunInput_Menu_Movement(menu, MM_Swap);

                            S_PlaySound(KICK_HIT);
                        }

                        if (currentry->flags & MEF_Disabled)
                            break;

                        if (I_AdvanceTrigger())
                        {
                            I_AdvanceTriggerClear();

                            Menu_RunInput_EntryCustom2Col_Activate(currentry);
                            entryActivated = true;

                            S_PlaySound(PISTOL_BODYHIT);
                        }
                        break;
                    case RangeInt32:
                    {
                        auto object = (MenuRangeInt32_t*)currentry->entry;

                        if (currentry->flags & MEF_Disabled)
                            break;

                        if (I_SliderLeft())
                        {
                            I_SliderLeftClear();

                            Menu_RunInput_EntryRangeInt32_Movement(currentry, object, MM_Left);

                            S_PlaySound(KICK_HIT);
                        }
                        else if (I_SliderRight())
                        {
                            I_SliderRightClear();

                            Menu_RunInput_EntryRangeInt32_Movement(currentry, object, MM_Right);

                            S_PlaySound(KICK_HIT);
                        }
                        break;
                    }
                    case RangeFloat:
                    {
                        auto object = (MenuRangeFloat_t*)currentry->entry;

                        if (currentry->flags & MEF_Disabled)
                            break;

                        if (I_SliderLeft())
                        {
                            I_SliderLeftClear();

                            Menu_RunInput_EntryRangeFloat_Movement(currentry, object, MM_Left);

                            S_PlaySound(KICK_HIT);
                        }
                        else if (I_SliderRight())
                        {
                            I_SliderRightClear();

                            Menu_RunInput_EntryRangeFloat_Movement(currentry, object, MM_Right);

                            S_PlaySound(KICK_HIT);
                        }
                        break;
                    }
#ifdef MENU_ENABLE_RANGEDOUBLE
                    case RangeDouble:
                    {
                        MenuRangeDouble_t *object = (MenuRangeDouble_t*)currentry->entry;

                        if (currentry->flags & MEF_Disabled)
                            break;

                        if (I_SliderLeft())
                        {
                            I_SliderLeftClear();

                            Menu_RunInput_EntryRangeDouble_Movement(/*currentry, */object, MM_Left);

                            S_PlaySound(KICK_HIT);
                        }
                        else if (I_SliderRight())
                        {
                            I_SliderRightClear();

                            Menu_RunInput_EntryRangeDouble_Movement(/*currentry, */object, MM_Right);

                            S_PlaySound(KICK_HIT);
                        }
                        break;
                    }
#endif

                    case String:
                    {
                        if (currentry->flags & MEF_Disabled)
                            break;

                        if (I_AdvanceTrigger())
                        {
                            I_AdvanceTriggerClear();

                            Menu_RunInput_EntryString_Activate(currentry);
                            entryActivated = true;

                            S_PlaySound(PISTOL_BODYHIT);
                        }

                        break;
                    }
                }

                if (!entryActivated && (I_ReturnTrigger() || I_EscapeTrigger() || Menu_RunInput_MouseReturn()))
                {
                    bool const keyboardMouse = KB_KeyPressed(sc_Escape) || (MOUSE_GetButtons() & M_RIGHTBUTTON);
                    bool const padBack = !keyboardMouse && !I_EscapeTrigger() && I_ReturnTrigger();

                    I_ReturnTriggerClear();
                    I_EscapeTriggerClear();
                    m_mousecaught = 1;

                    if (cm->menuID == MENU_MAIN && (g_player[myconnectindex].ps->gm & MODE_GAME) == 0)
                    {
                        // On the title, START is like A (I_GetUserInput) and a pad's B does nothing.
                        if (!padBack)
                        {
                            g_noLogoAnim = 0;
                            G_DisplayLogo();
                        }
                    }
                    else
                    {
                        if (cm->parentID != MENU_CLOSE || (g_player[myconnectindex].ps->gm & MODE_GAME))
                            S_PlaySound(EXITMENUSOUND);

                        Menu_AnimateChange(cm->parentID, cm->parentAnimation);
                    }
                }
                else if (!entryActivated && KB_KeyPressed(sc_Home))
                {
                    KB_ClearKeyDown(sc_Home);

                    S_PlaySound(KICK_HIT);

                    currentry = Menu_RunInput_Menu_Movement(menu, MM_Home);
                }
                else if (!entryActivated && KB_KeyPressed(sc_End))
                {
                    KB_ClearKeyDown(sc_End);

                    S_PlaySound(KICK_HIT);

                    currentry = Menu_RunInput_Menu_Movement(menu, MM_End);
                }
                else if (!entryActivated && I_MenuUp())
                {
                    I_MenuUpClear();

                    S_PlaySound(KICK_HIT);

                    currentry = Menu_RunInput_Menu_Movement(menu, MM_Up);
                }
                else if (!entryActivated && I_MenuDown())
                {
                    I_MenuDownClear();

                    S_PlaySound(KICK_HIT);

                    currentry = Menu_RunInput_Menu_Movement(menu, MM_Down);
                }
                else if (!entryActivated && (KB_KeyPressed(sc_PgUp) || MOUSE_GetButtons() & M_WHEELUP))
                {
                    if (cm->type != List)
                        break;

                    KB_ClearKeyDown(sc_PgUp);
                    MOUSE_ClearButton(M_WHEELUP);

                    menu->currentEntry -= 6;

                    if (menu->currentEntry < 0)
                        menu->currentEntry = 0;

                    S_PlaySound(KICK_HIT);

                    Menu_RunInput_Menu_MovementVerify(menu);
                }
                else if (!entryActivated && (KB_KeyPressed(sc_PgDn) || MOUSE_GetButtons() & M_WHEELDOWN))
                {
                    if (cm->type != List)
                        break;

                    KB_ClearKeyDown(sc_PgDn);
                    MOUSE_ClearButton(M_WHEELDOWN);

                    menu->currentEntry += 6;

                    if (menu->currentEntry > menu->numEntries - 1)
                        menu->currentEntry = menu->numEntries - 1;

                    S_PlaySound(KICK_HIT);

                    Menu_RunInput_Menu_MovementVerify(menu);
                }
                else if (!entryActivated && KB_KeyWaiting() && KB_KeyPressed(KB_GetLastScanCode()))
                {
                    // this is fucking terrible, sorry
                    char ch = KB_GetCh(), ch2 = KB_ScanCodeToString(KB_GetLastScanCode())[0];

                    if (ch >= 'a')
                        ch -= ('a' - 'A');

                    if (ch2 != ch || ch <= 0 || ((ch < 'A' || ch > 'Z') && (ch < '0' || ch > '9')))
                        break;

                    int index = 0;
                    auto seeker = menu->entrylist[menu->currentEntry];

                    do
                    {
                        seeker = menu->entrylist[(index + menu->currentEntry) % menu->numEntries];

                        if (!seeker || !seeker->name)
                            continue;

                        ch2 = seeker->name[0];

                        if (ch2 >= 'a' && ch2 <= 'z')
                            ch2 -= ('a' - 'A');

                        if (ch2 == ch && (index + menu->currentEntry) % menu->numEntries != menu->currentEntry)
                            break;
                    }
                    while (++index < menu->numEntries);

                    if ((index + menu->currentEntry) % menu->numEntries != menu->currentEntry)
                    {
                        menu->currentEntry = (index + menu->currentEntry) % menu->numEntries;

                        KB_ClearKeysDown();
                        KB_ClearLastScanCode();

                        Menu_RunInput_Menu_MovementVerify(menu);

                        S_PlaySound(KICK_HIT);
                    }
                }

                if (!entryActivated && currentry != NULL)
                    Menu_PreInput(currentry);
            }
            else if (state == 1)
            {
                if (currentry->type == String)
                {
                    auto object = (MenuString_t*)currentry->entry;

                    int32_t hitstate = I_EnterText(object->editfield, object->bufsize-1, object->flags);

                    if (hitstate == -1 || Menu_RunInput_MouseReturn())
                    {
                        m_mousecaught = 1;

                        Menu_RunInput_EntryString_Cancel(/*currentry, */object);

                        S_PlaySound(EXITMENUSOUND);
                    }
                    else if (hitstate == 1)
                    {
                        Menu_RunInput_EntryString_Submit(/*currentry, */object);

                        S_PlaySound(PISTOL_BODYHIT);
                    }
                }
            }
            else if (state == 2)
            {
                if (currentry->type == Option)
                {
                    auto object = (MenuOption_t*)currentry->entry;

                    if (I_ReturnTrigger() || Menu_RunInput_MouseReturn())
                    {
                        I_ReturnTriggerClear();
                        m_mousecaught = 1;

                        S_PlaySound(EXITMENUSOUND);

                        object->options->currentEntry = -1;
                    }
                    else if (I_AdvanceTrigger())
                    {
                        I_AdvanceTriggerClear();

                        if (!Menu_RunInput_EntryOptionList_Activate(currentry, object))
                            S_PlaySound(PISTOL_BODYHIT);
                    }
                    else if (KB_KeyPressed(sc_Home))
                    {
                        KB_ClearKeyDown(sc_Home);

                        S_PlaySound(KICK_HIT);

                        Menu_RunInput_EntryOptionList_Movement(object, MM_Home);
                    }
                    else if (KB_KeyPressed(sc_End))
                    {
                        KB_ClearKeyDown(sc_End);

                        S_PlaySound(KICK_HIT);

                        Menu_RunInput_EntryOptionList_Movement(object, MM_End);
                    }
                    else if (I_MenuUp())
                    {
                        I_MenuUpClear();

                        S_PlaySound(KICK_HIT);

                        Menu_RunInput_EntryOptionList_Movement(object, MM_Up);
                    }
                    else if (I_MenuDown())
                    {
                        I_MenuDownClear();

                        S_PlaySound(KICK_HIT);

                        Menu_RunInput_EntryOptionList_Movement(object, MM_Down);
                    }
                    else if (KB_KeyPressed(sc_PgUp) || MOUSE_GetButtons() & M_WHEELUP)
                    {
                        KB_ClearKeyDown(sc_PgUp);
                        MOUSE_ClearButton(M_WHEELUP);

                        object->options->currentEntry -= 6;

                        if (object->options->currentEntry < 0)
                            object->options->currentEntry = 0;

                        S_PlaySound(KICK_HIT);

                        Menu_RunInput_EntryOptionList_MovementVerify(object);
                    }
                    else if (KB_KeyPressed(sc_PgDn) || MOUSE_GetButtons() & M_WHEELDOWN)
                    {
                        KB_ClearKeyDown(sc_PgDn);
                        MOUSE_ClearButton(M_WHEELDOWN);

                        object->options->currentEntry += 6;

                        if (object->options->currentEntry > object->options->numOptions-1)
                            object->options->currentEntry = object->options->numOptions-1;

                        S_PlaySound(KICK_HIT);

                        Menu_RunInput_EntryOptionList_MovementVerify(object);
                    }
                }
                else if (currentry->type == Custom2Col)
                {
                    if (I_EscapeTrigger() || Menu_RunInput_MouseReturn())
                    {
                        I_EscapeTriggerClear();
                        m_mousecaught = 1;

                        S_PlaySound(EXITMENUSOUND);

                        ((MenuCustom2Col_t*)currentry->entry)->screenOpen = 0;
                    }
                    else if (Menu_PreCustom2ColScreen(currentry))
                        ((MenuCustom2Col_t*)currentry->entry)->screenOpen = 0;
                }
            }

            break;
        }
    }
}

// This function MUST NOT RECURSE. That is why Menu_Run is separate.
void M_DisplayMenus(void)
{
    vec2_t origin = { 0, 0 }, previousOrigin = { 0, 0 };

    Net_GetPackets();
    Menu_SaveChangedSettings();

    if ((g_player[myconnectindex].ps->gm&MODE_MENU) == 0)
    {
        walock[TILE_LOADSHOT] = CACHE1D_FREE;
        return;
    }

    // In a game the frame did it already.
    if ((g_player[myconnectindex].ps->gm & MODE_GAME) == 0)
        I_PollInputDevices();

    if (!Menu_IsTextInput(m_currentMenu) && KB_KeyPressed(sc_Q))
        Menu_AnimateChange(MENU_QUIT, MA_Advance);

    int32_t mousestatus = mouseReadAbs(&m_mousepos, &g_mouseAbs);
    if (mousestatus && g_mouseClickState == MOUSE_PRESSED)
        m_mousedownpos = m_mousepos;

#if !defined EDUKE32_TOUCH_DEVICES
    int32_t const gamepadButtonActivity = I_MenuGamepadActivity();
    if (gamepadButtonActivity)
    {
        // Gamepad focus must be applied before Menu_RunInput/Menu_Run. Otherwise
        // mouse hover can immediately overwrite currentEntry after d-pad/stick movement.
        m_mouselastactivity = -M_MOUSETIMEOUT;
        m_mousewake_watchpoint = 0;
    }

    if (gamepadButtonActivity)
        m_suppressSyntheticMouseClickFrames = 8;

    if (m_suppressSyntheticMouseClickFrames > 0)
    {
        if (g_mouseClickState != MOUSE_IDLE)
        {
            MOUSE_ClearAllButtons();
            g_mouseClickState = MOUSE_IDLE;
            m_mousecaught = 1;
        }

        if (!gamepadButtonActivity)
            --m_suppressSyntheticMouseClickFrames;
    }
#endif

    M_UpdateDeveloperModeToggle();
    Menu_RunInput(m_currentMenu);

    g_player[myconnectindex].ps->gm &= (0xff-MODE_TYPE);
    // g_player[myconnectindex].ps->fta = 0;

    int32_t const backgroundOK = ud.menubackground && Menu_BlackTranslucentBackgroundOK(g_currentMenu);

    // need EVENT_DISPLAYMENUBACKGROUND here

    if (!FURY && ((g_player[myconnectindex].ps->gm&MODE_GAME) || ud.recstat==2) && backgroundOK)
        videoFadeToBlack(1);

    if ((g_player[myconnectindex].ps->gm & MODE_GAME) == 0)
    {
        videoSetViewableArea(0, 0, xdim - 1, ydim - 1);
        Menu_DrawBackground({ 0, 0 });
    }
    else if (Menu_UpdateScreenOK(g_currentMenu))
        G_UpdateScreenArea();

#if !defined EDUKE32_TOUCH_DEVICES
    if (m_menuchange_watchpoint > 0)
        m_menuchange_watchpoint++;
#endif

    if (m_parentMenu)
    {
        ud.returnvar[0] = origin.x;
        ud.returnvar[1] = origin.y;
        if (m_parentMenu->type == Menu)
        {
            ud.returnvar[2] = ((MenuMenu_t *)m_parentMenu->object)->currentEntry;
            if (m_parentMenu->menuID == MENU_NEWGAMECUSTOMSUB)
                ud.returnvar[3] = M_NEWGAMECUSTOM.currentEntry;
            else if (m_parentMenu->menuID == MENU_NEWGAMECUSTOML3)
                ud.returnvar[3] = M_NEWGAMECUSTOMSUB.currentEntry;
        }
        VM_OnEventWithReturn(EVENT_DISPLAYINACTIVEMENU, g_player[screenpeek].ps->i, screenpeek, m_parentMenu->menuID);
        origin.x = ud.returnvar[0];
        origin.y = ud.returnvar[1];
    }

    // Determine animation values.
    if (timerGetTicks() < m_animation.start + m_animation.length)
    {
        const int32_t screenwidth = scale(240<<16, xdim, ydim);

        origin.x = mulscale15(screenwidth, m_animation.in(&m_animation));
        previousOrigin.x = mulscale15(screenwidth, m_animation.out(&m_animation));

        ud.returnvar[0] = previousOrigin.x;
        ud.returnvar[1] = previousOrigin.y;
        if (m_animation.previous->type == Menu)
        {
            ud.returnvar[2] = ((MenuMenu_t *)m_animation.previous->object)->currentEntry;
            if (m_animation.previous->menuID == MENU_NEWGAMECUSTOMSUB)
                ud.returnvar[3] = M_NEWGAMECUSTOM.currentEntry;
            else if (m_animation.previous->menuID == MENU_NEWGAMECUSTOML3)
                ud.returnvar[3] = M_NEWGAMECUSTOMSUB.currentEntry;
        }
        VM_OnEventWithReturn(EVENT_DISPLAYINACTIVEMENU, g_player[screenpeek].ps->i, screenpeek, m_animation.previous->menuID);
        previousOrigin.x = ud.returnvar[0];
        previousOrigin.y = ud.returnvar[1];
    }

    ud.returnvar[0] = origin.x;
    ud.returnvar[1] = origin.y;
    if (m_currentMenu->type == Menu)
    {
        ud.returnvar[2] = ((MenuMenu_t *)m_currentMenu->object)->currentEntry;
        if (g_currentMenu == MENU_NEWGAMECUSTOMSUB)
            ud.returnvar[3] = M_NEWGAMECUSTOM.currentEntry;
        else if (g_currentMenu == MENU_NEWGAMECUSTOML3)
            ud.returnvar[3] = M_NEWGAMECUSTOMSUB.currentEntry;
    }
    VM_OnEventWithReturn(EVENT_DISPLAYMENU, g_player[screenpeek].ps->i, screenpeek, g_currentMenu);
    origin.x = ud.returnvar[0];
    origin.y = ud.returnvar[1];

    if (m_parentMenu && backgroundOK)
    {
        Menu_Run(m_parentMenu, origin);
    }

    // hack; need EVENT_DISPLAYMENUBACKGROUND above
    if (FURY && ((g_player[myconnectindex].ps->gm&MODE_GAME) || ud.recstat==2 || m_parentMenu != NULL || g_currentMenu == MENU_SKILL) && backgroundOK)
        videoFadeToBlack(1);

    // Display the menu, with a transition animation if applicable.
    if (timerGetTicks() < m_animation.start + m_animation.length)
    {
        Menu_Run(m_animation.previous, previousOrigin);
        Menu_Run(m_animation.current, origin);
    }
    else
        Menu_Run(m_currentMenu, origin);

#if !defined EDUKE32_TOUCH_DEVICES
    if (m_menuchange_watchpoint >= 3 && timerGetTicks() >= m_animation.start + m_animation.length)
        m_menuchange_watchpoint = 0;
#endif

    if (m_parentMenu)
    {
        ud.returnvar[0] = origin.x;
        ud.returnvar[1] = origin.y;
        if (m_parentMenu->type == Menu)
        {
            ud.returnvar[2] = ((MenuMenu_t *)m_parentMenu->object)->currentEntry;
            if (m_parentMenu->menuID == MENU_NEWGAMECUSTOMSUB)
                ud.returnvar[3] = M_NEWGAMECUSTOM.currentEntry;
            else if (m_parentMenu->menuID == MENU_NEWGAMECUSTOML3)
                ud.returnvar[3] = M_NEWGAMECUSTOMSUB.currentEntry;
        }
        VM_OnEventWithReturn(EVENT_DISPLAYINACTIVEMENUREST, g_player[screenpeek].ps->i, screenpeek, m_parentMenu->menuID);
    }

    if (timerGetTicks() < m_animation.start + m_animation.length)
    {
        ud.returnvar[0] = previousOrigin.x;
        ud.returnvar[1] = previousOrigin.y;
        if (m_animation.previous->type == Menu)
        {
            ud.returnvar[2] = ((MenuMenu_t *)m_animation.previous->object)->currentEntry;
            if (m_animation.previous->menuID == MENU_NEWGAMECUSTOMSUB)
                ud.returnvar[3] = M_NEWGAMECUSTOM.currentEntry;
            else if (m_animation.previous->menuID == MENU_NEWGAMECUSTOML3)
                ud.returnvar[3] = M_NEWGAMECUSTOMSUB.currentEntry;
        }
        VM_OnEventWithReturn(EVENT_DISPLAYINACTIVEMENUREST, g_player[screenpeek].ps->i, screenpeek, m_animation.previous->menuID);
    }

    ud.returnvar[0] = origin.x;
    ud.returnvar[1] = origin.y;
    if (m_currentMenu->type == Menu)
    {
        ud.returnvar[2] = ((MenuMenu_t *)m_currentMenu->object)->currentEntry;
        if (g_currentMenu == MENU_NEWGAMECUSTOMSUB)
            ud.returnvar[3] = M_NEWGAMECUSTOM.currentEntry;
        else if (g_currentMenu == MENU_NEWGAMECUSTOML3)
            ud.returnvar[3] = M_NEWGAMECUSTOMSUB.currentEntry;
    }
    VM_OnEventWithReturn(EVENT_DISPLAYMENUREST, g_player[screenpeek].ps->i, screenpeek, g_currentMenu);

#if !defined EDUKE32_TOUCH_DEVICES
    if (tilesiz[CROSSHAIR].x > 0 && mousestatus)
#else
    if (mousestatus)
#endif
    {
#if !defined EDUKE32_TOUCH_DEVICES
        if (!MOUSEACTIVECONDITION)
            m_mousewake_watchpoint = 1;
#endif

        if (MOUSEACTIVECONDITIONAL(mouseAdvanceClickState()) || m_mousepos.x != m_prevmousepos.x || m_mousepos.y != m_prevmousepos.y || g_mouseClickState != MOUSE_IDLE)
        {
            m_prevmousepos = m_mousepos;
            m_mouselastactivity = timer120();
        }
#if !defined EDUKE32_TOUCH_DEVICES
        else
            m_mousewake_watchpoint = 0;
#endif

        m_mousecaught = 0;
    }
    else
    {
        m_mouselastactivity = -M_MOUSETIMEOUT;

#if !defined EDUKE32_TOUCH_DEVICES
        m_mousewake_watchpoint = 0;
#endif
    }

#ifndef EDUKE32_TOUCH_DEVICES
    if (g_mouseClickState == MOUSE_IDLE && I_MenuGamepadActivity())
    {
        m_mouselastactivity = -M_MOUSETIMEOUT;
        m_mousewake_watchpoint = 0;
    }

    // Display the mouse cursor, except on touch devices.
    if (MOUSEACTIVECONDITION)
    {
        if (VM_HaveEvent(EVENT_DISPLAYCURSOR))
        {
            ud.returnvar[0] = m_mousepos.x;
            ud.returnvar[1] = m_mousepos.y;
            ud.returnvar[2] = CURSORALPHA;
        }
        int32_t a = VM_OnEventWithReturn(EVENT_DISPLAYCURSOR, g_player[screenpeek].ps->i, screenpeek, CROSSHAIR);

        if ((unsigned) a < MAXTILES)
        {
            vec2_t cursorpos = m_mousepos;
            int32_t z = 65536;
            uint8_t p = CROSSHAIR_PAL;
            uint32_t o = 2|8;

            auto const oyxaspect = yxaspect;
            int32_t alpha;
            if (FURY)
            {
                renderSetAspect(viewingrange, 65536);
                cursorpos.x = scale(cursorpos.x - (320<<15), ydim << 2, xdim * 3) + (320<<15);
                cursorpos.y = scale(cursorpos.y - (200<<15), (ydim << 2) * 6, (xdim * 3) * 5) + (200<<15);
                z = scale(32768, ydim << 2, xdim * 3);
                p = 0;
                o |= 1024;
                alpha = MOUSEALPHA;
            }
            else
            {
                alpha = CURSORALPHA;
            }

            rotatesprite_fs_alpha(cursorpos.x, cursorpos.y, z, 0, a, 0, p, o, alpha);

            if (FURY)
                renderSetAspect(viewingrange, oyxaspect);
        }
    }
    else
        g_mouseClickState = MOUSE_IDLE;
#endif

    if ((g_player[myconnectindex].ps->gm&MODE_MENU) != MODE_MENU)
    {
        G_UpdateScreenArea();
        CAMERACLOCK = (int32_t) totalclock;
        CAMERADIST = 65536;
    }
}
