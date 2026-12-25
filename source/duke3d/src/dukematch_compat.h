//-------------------------------------------------------------------------
/*
Copyright (C) 2026 Duke Nukem 64 split-screen mod contributors

This file is part of the split-screen mod for EDuke32.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License version 2
as published by the Free Software Foundation.
*/
//-------------------------------------------------------------------------

// The names that dukematch.cpp has from the Duke Nukem 64 mod, for this game. Only dukematch.cpp
// includes this file.

#ifndef dukematch_compat_h_
#define dukematch_compat_h_

#define g_redSplitDukeMatchMode         g_dukeMatchMode
#define g_redSplitDukeMatchHumanPlayers g_dukeMatchOptions.humans
#define g_redSplitDukeMatchBots         g_dukeMatchOptions.bots
#define g_redSplitDukeMatchBotSkill     g_dukeMatchOptions.botSkill
#define g_redSplitDukeMatchType         g_dukeMatchOptions.type
#define g_redSplitDukeMatchLimit        g_dukeMatchOptions.limit
#define g_redSplitDukeMatchLevel        g_dukeMatchOptions.level

#define DM_MAP(episode, level) (((episode) - 1) * MAXLEVELS + (level) - 1)  // as in E3L9

#define DYNAMICTILEMAP(tile) tileGetMapping(tile)
#define DYNAMICWEAPONMAP(weapon) (weapon)

#define AIRTANK__STATIC           AIRTANK__
#define AMMO__STATIC              AMMO__
#define AMMOLOTS__STATIC          AMMOLOTS__
#define ATOMICHEALTH__STATIC      ATOMICHEALTH__
#define BATTERYAMMO__STATIC       BATTERYAMMO__
#define BOOTS__STATIC             BOOTS__
#define CHAINGUNSPRITE__STATIC    CHAINGUNSPRITE__
#define COLA__STATIC              COLA__
#define CRYSTALAMMO__STATIC       CRYSTALAMMO__
#define DEVISTATORAMMO__STATIC    DEVISTATORAMMO__
#define DEVISTATORSPRITE__STATIC  DEVISTATORSPRITE__
#define FIRSTAID__STATIC          FIRSTAID__
#define FIRSTGUNSPRITE__STATIC    FIRSTGUNSPRITE__
#define FLOORPLASMA__STATIC       FLOORPLASMA__
#define FLOORSLIME__STATIC        FLOORSLIME__
#define FREEZEAMMO__STATIC        FREEZEAMMO__
#define FREEZESPRITE__STATIC      FREEZESPRITE__
#define GROWAMMO__STATIC          GROWAMMO__
#define GROWSPRITEICON__STATIC    GROWSPRITEICON__
#define HBOMBAMMO__STATIC         HBOMBAMMO__
#define HEATSENSOR__STATIC        HEATSENSOR__
#define HOLODUKE__STATIC          HOLODUKE__
#define HURTRAIL__STATIC          HURTRAIL__
#define JETPACK__STATIC           JETPACK__
#define RPGAMMO__STATIC           RPGAMMO__
#define RPGSPRITE__STATIC         RPGSPRITE__
#define SHIELD__STATIC            SHIELD__
#define SHOTGUNAMMO__STATIC       SHOTGUNAMMO__
#define SHOTGUNSPRITE__STATIC     SHOTGUNSPRITE__
#define SHRINKERSPRITE__STATIC    SHRINKERSPRITE__
#define SIXPAK__STATIC            SIXPAK__
#define STEROIDS__STATIC          STEROIDS__
#define TRIPBOMBSPRITE__STATIC    TRIPBOMBSPRITE__

#define CHAINGUN_WEAPON__STATIC   CHAINGUN_WEAPON
#define DEVISTATOR_WEAPON__STATIC DEVISTATOR_WEAPON
#define FREEZE_WEAPON__STATIC     FREEZE_WEAPON
#define GROW_WEAPON__STATIC       GROW_WEAPON
#define KNEE_WEAPON__STATIC       KNEE_WEAPON
#define PISTOL_WEAPON__STATIC     PISTOL_WEAPON
#define RPG_WEAPON__STATIC        RPG_WEAPON
#define SHOTGUN_WEAPON__STATIC    SHOTGUN_WEAPON
#define SHRINKER_WEAPON__STATIC   SHRINKER_WEAPON

#endif
