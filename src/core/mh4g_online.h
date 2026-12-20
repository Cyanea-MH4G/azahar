// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#pragma once

#include <string>
#include <vector>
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
    int number = 0;        ///< application number (Pending)
    bool limited = false;  ///< supporter content
    bool ta = false;       ///< TA content
    bool menu = false;     ///< the Plugin Menu (libctrpf) may be opened
    s64 valid_until = 0;   ///< unix time, 24 hours after the answer
    std::string name;      ///< the name the server has for this install
    std::string error;     ///< why Offline
    std::string base;      ///< the name registered at the server ("" = none): the hunter's name
    std::string room_host; ///< the Ver3.0 room ("" = not told): joins to it use `name` and
    int room_port = 0;     ///< `room_password`
    std::string room_password;
};

/// Starts (or restarts) the check in a background thread. `username` is the console's user name.
void Start(const std::string& username);

/// Android: the device's id (Settings.Secure.ANDROID_ID), given by the app before the game starts.
/// Other systems read their id themselves.
void SetMachineId(const std::string& id);

/// The name registered at the server for this install ("" = none, or the check has not finished).
/// The plugin writes it as the hunter's name.
std::string RegisteredName();

/// 1 while this install is in a room of the public lobby (Azahar's list of public rooms; the Ver3.0
/// server checks the address of the room), 2 while it is in the Ver3.0 room (the plugin turns
/// Ver3.0 on once), else 0. The plugin turns Ver3.0 off there. The first call after a join starts
/// the check (the answer comes a moment later).
int RoomPublic();

/// Forgets the last answer (when the game is stopped).
void Reset();

Status Get();

/// True once this run of Azahar has put a newer plugin in place (UpdatePlugin): the game uses it
/// from its next start, so the frontends ask the player to restart the game.
bool PluginUpdated();

/// The content a plugin of the given build may use: part 0 = base, 1 = limited, 2 = TA (machine
/// code), 3 = its cheats (ActionReplay text, only what the rights allow). Asks the server once per
/// build (blocking) and keeps the answer in memory only. 0 = `out` is filled, 1 = the check has not
/// finished yet (ask again), 2 = not allowed, 3 = the server has nothing for this build / part, 4 =
/// the server could not be reached, 6 = the plugin file (`plugin_path`, checked by its sha256) is
/// not one the server handed out.
int GetContent(const std::string& build, int part, const std::string& plugin_path,
               std::vector<u8>& out);

/// The rights for the plugin: bit 0 = approved (not busy), 1 = limited, 2 = TA, 3 = Plugin Menu.
/// 0xFFFFFFFF while the check at boot has not finished.
u32 Rights();

} // namespace Mh4gOnline
