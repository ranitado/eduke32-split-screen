// Survival spawn spots, map by map: where enemy squads come in (survival.cpp, Sv_AddCuratedSpots).
// Included only by survival.cpp.
//
// How a map's list is made: sv_spotsuggest writes candidate spots with their measurements,
// sv_spotshow puts a still trooper on spots for screenshots, sv_spotcheck checks the map's list as
// the game loads it and measures each spot's exposure. Keep 30-60 spots over 6-12 zones.
//
// At load, a spot is dropped (and the log says why) if it is not inside its sector, lies in
// water, a hazard, a door or a lift, is outside the arena, has no room for any class it lists,
// can't walk (or fly) to the players' part of the map, lies within 8 m of a good player start, or
// its exposure is over the limit for its kind (25 %: door, corridor; 12 %: window, cover, ledge,
// pad; 5 %: room, dead end, secret, nook, edge). A map whose board doesn't match the guard (sector
// and wall counts after the arena patch) uses automatic spots only.
//
// The automatic spot of a sector in the exposed list is not used, but as the last resort: when no
// squad has found a spot for 5 s, an automatic spot in open ground, out of sight and 20 m or more
// from every player (straight and by the way).

#pragma once

enum SvSpotKind_t
{
    SVSPOT_DOOR,      // just inside a door the enemies come through
    SVSPOT_CORRIDOR,  // a corridor, at an end
    SVSPOT_ROOM,      // the back of a small room off the play area
    SVSPOT_DEADEND,   // a dead end: one way out
    SVSPOT_WINDOW,    // a room behind a window or a sill
    SVSPOT_COVER,     // behind a prop (crates, cars, a pillar)
    SVSPOT_SECRET,    // a secret area
    SVSPOT_LEDGE,     // up on a ledge (flyers)
    SVSPOT_EDGE,      // a far corner of the map
    SVSPOT_NOOK,      // a hidden corner nearer the middle
    SVSPOT_PAD,       // beside a transporter's exit pad
    SVSPOT_KINDS
};

// Who may come in at a spot (bit 1 << the survival class): walkers (Enforcers too, when there is
// room), flyers, full size bosses.
enum
{
    SVS_WALK = 1,
    SVS_FLY  = 4,
    SVS_BIG  = 8,
};

struct SvSpotDef_t
{
    int32_t  x, y;
    int16_t  sect;
    int16_t  ang;       // facing (the way out to the players); -1: the nearest player
    uint8_t  kind;      // SvSpotKind_t
    uint8_t  classes;   // SVS_*
    uint8_t  cover;     // 1-3: how well hidden (3: seen from almost nowhere)
    uint8_t  zone;      // 0-15: the part of the map, so a wave's squads come from different parts
    uint8_t  cap;       // how many come in here at once (1-8; 0: 8)
    uint16_t exposure;  // tenths of a percent of the sample eye points that see it (sv_spotcheck)
};

struct SvSpotMap_t
{
    int16_t level, numSectors, numWalls;  // guard: the board as Survival sees it (after the arena patch)
    SvSpotDef_t const *spots;
    int16_t count;
    int16_t const *exposedSect;  // sectors whose automatic spawn point is never used (open ground)
    int16_t exposedCount;
};

// The maps' own lists (none yet: the automatic spots do).
static SvSpotMap_t const *const s_spotMaps[] = {
    nullptr,
};
