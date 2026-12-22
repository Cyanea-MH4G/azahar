// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#include <algorithm>
#include <chrono>
#include <boost/asio.hpp>
#include "core/mh4g_ping.h"

namespace Mh4gOnline {

int TcpPing(const std::string& address, u16 port) {
    using Clock = std::chrono::steady_clock;
    boost::system::error_code error;
    const auto ip = boost::asio::ip::make_address(address, error);
    if (error) {
        return -1;
    }
    boost::asio::io_context io;
    boost::asio::ip::tcp::socket socket{io};
    const auto start = Clock::now();
    auto end = start;
    bool connected = false;
    socket.async_connect(boost::asio::ip::tcp::endpoint{ip, port},
                         [&](const boost::system::error_code& result) {
                             end = Clock::now();
                             connected = !result;
                         });
    io.run_for(std::chrono::seconds(2));
    boost::system::error_code ignored;
    socket.close(ignored);
    // Not connected in time: closing the socket ends the wait, run its handler before it goes away
    if (!io.stopped()) {
        io.run();
        return -1;
    }
    if (!connected) {
        return -1;
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count();
    return std::max(1, static_cast<int>(ms));
}

} // namespace Mh4gOnline
