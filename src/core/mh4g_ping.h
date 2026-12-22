// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#pragma once

#include <string>
#include "common/common_types.h"

namespace Mh4gOnline {

/// Milliseconds a TCP connection to the address takes (one round trip), -1 if there is no answer
/// within two seconds. Blocks. In its own file because it needs the Boost.Asio headers.
int TcpPing(const std::string& address, u16 port);

} // namespace Mh4gOnline
