#pragma once

#include <cstdint>

#ifndef SFC_OFFLINE_SIM

#include <GeneralDefinitions.h>
#include <GeneralStructures.h>

#else

// Minimal ABI-matched POD value types for standalone offline simulation builds
// (zero YRpp / game-binary dependency; values match third_party/YRpp/GeneralDefinitions.h).

struct CoordStruct {
    int32_t X = 0;
    int32_t Y = 0;
    int32_t Z = 0;
};

enum class FireError : int {
    NONE = -1,
    OK = 0,
    AMMO = 1,
    FACING = 2,
    REARM = 3,
    ROTATING = 4,
    ILLEGAL = 5,
    CANT = 6,
    MOVING = 7,
    RANGE = 8,
    CLOAKED = 9,
    BUSY = 10,
    MUST_DEPLOY = 11
};

enum class NavalTargetingType : unsigned int {
    Underwater_Never = 0,
    Underwater_Secondary = 1,
    Underwater_Only = 2,
    Organic_Secondary = 3,
    SEAL_Special = 4,
    Naval_All = 5,
    Naval_None = 6,
    Naval_Primary = 7
};

#endif
