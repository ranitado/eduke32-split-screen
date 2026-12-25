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

#ifndef testmode_h_
#define testmode_h_

#include "compat.h"

// Test runs: timed console commands, screenshots, virtual gamepads and keys, a dump of the players'
// state. Off, console commands included, without a -test... switch or EDUKE32_BACKGROUND=1. See the
// top of testmode.cpp for the switches and commands.
extern int32_t g_testMode;
extern int32_t g_testHold;  // > 0: a level is being loaded

int32_t Test_ParseCommandLineArg(char const *arg, int32_t argc, char const *const *argv, int32_t *index);
void Test_AddRelaunchArgs(char *commandLine, int32_t size);  // a change of add-on starts the game again
void Test_InitInput(void);  // before CONTROL_Startup(): the pads that are there from the start
void Test_Ready(void);      // the game is up: the clock starts
void Test_Update(void);     // from gameHandleEvents()

// While one of these is alive the timed commands wait, but for the test ones (testpad, teststate...).
struct Test_HoldCommands
{
    Test_HoldCommands() { ++g_testHold; }
    ~Test_HoldCommands() { --g_testHold; }
};

#endif
