// Copyright 2026 Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

// Recently joined rooms (Direct Connect / public room browser).
// Stored newest first in UISettings::values.room_history as "ip\tport\tname".

#include <vector>
#include <QString>
#include <QStringList>
#include "citra_qt/uisettings.h"

namespace RoomHistory {

constexpr int MaxEntries = 10;

struct Entry {
    QString ip;
    QString port;
    QString name;
};

inline std::vector<Entry> Load() {
    std::vector<Entry> entries;
    for (const QString& line : UISettings::values.room_history) {
        const QStringList parts = line.split(QLatin1Char('\t'));
        if (parts.size() >= 2 && !parts[0].isEmpty()) {
            entries.push_back({parts[0], parts[1], parts.size() >= 3 ? parts[2] : QString{}});
        }
    }
    return entries;
}

inline void Add(QString ip, QString port, QString name) {
    const auto clean = [](QString text) {
        return text.replace(QLatin1Char('\t'), QLatin1Char(' '))
            .replace(QLatin1Char('\n'), QLatin1Char(' '))
            .trimmed();
    };
    ip = clean(ip);
    port = clean(port);
    name = clean(name);
    if (ip.isEmpty()) {
        return;
    }

    QStringList updated;
    updated.append(ip + QLatin1Char('\t') + port + QLatin1Char('\t') + name);
    for (const Entry& entry : Load()) {
        if (entry.ip == ip && entry.port == port) {
            continue;
        }
        if (updated.size() >= MaxEntries) {
            break;
        }
        updated.append(entry.ip + QLatin1Char('\t') + entry.port + QLatin1Char('\t') + entry.name);
    }
    UISettings::values.room_history = updated;
}

inline void Clear() {
    UISettings::values.room_history.clear();
}

} // namespace RoomHistory
