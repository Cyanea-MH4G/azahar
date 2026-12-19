// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#pragma once

#include <string>
#include "common/common_types.h"

// MH4G Ver3.0 (online build): asks the Ver3.0 server whether this install is approved.
// The first contact files an application; the server answers with a 4 digit number that the
// player sends to the owner ("name, # number"). Nothing here blocks emulation: Start() only
// starts a background thread, and Get() returns the latest known state.
namespace Mh4gOnline {

constexpr u64 kTitleId = 0x000400000011D700ULL; ///< MONSTER HUNTER 4G (JPN)

enum class State {
    Idle,       ///< not started
    Connecting, ///< request in flight
    Pending,    ///< application filed, waiting for the owner
    Approved,
    Rejected,
    Disabled,
    Busy,    ///< the same install is in use on another line right now (this boot is refused)
    Offline, ///< the server could not be reached or the answer was not valid
};

struct Status {
    State state = State::Idle;
    int number = 0;       ///< application number (Pending)
    bool limited = false; ///< supporter content
    bool ta = false;      ///< TA content
    s64 valid_until = 0;  ///< unix time, 24 hours after the answer
    std::string name;     ///< the name the server has for this install
    std::string error;    ///< why Offline
};

/// Starts (or restarts) the check in a background thread. `username` is the console's user name.
void Start(const std::string& username);

/// Forgets the last answer (when the game is stopped).
void Reset();

Status Get();

} // namespace Mh4gOnline
