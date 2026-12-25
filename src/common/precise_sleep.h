// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#pragma once

#include <chrono>

namespace Common {

/// Sleeps until the given time. More exact than std::this_thread::sleep_until, but it keeps the CPU
/// busy for the last part of a millisecond.
void PreciseSleepUntil(std::chrono::steady_clock::time_point time);

} // namespace Common
