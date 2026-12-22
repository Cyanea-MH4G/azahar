// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
#include <cryptopp/base64.h>
#include <cryptopp/filters.h>
#include <cryptopp/naclite.h>
#include <cryptopp/osrng.h>
#include <cryptopp/sha.h>
#include <cryptopp/zlib.h>
#include <fmt/format.h>
#include <httplib.h>
#include "common/file_util.h"
#include "common/logging/log.h"
#include "core/mh4g_online.h"
#include "core/mh4g_ping.h"
#include "network/network.h"
#include "network/room_member.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace Mh4gOnline {

namespace {

// The Ver3.0 server (plain HTTP; every body is a NaCl box, so only the holder of the server's
// secret key can answer).
constexpr const char* kHost = "133.167.65.168";
constexpr int kPort = 24880;
constexpr u8 kServerPublicKey[32] = {
    0x7f, 0xcc, 0x96, 0x92, 0x09, 0x26, 0xc9, 0x9b, 0x31, 0x73, 0xef, 0x0b, 0xd4, 0xd7, 0x90, 0xae,
    0x9e, 0x09, 0x23, 0xc9, 0x9c, 0xbb, 0xc1, 0xe1, 0xb6, 0x09, 0xe5, 0xde, 0x7e, 0x67, 0xdc, 0x63,
};
constexpr const char* kProtocolVersion = "pc-3";
// While the game runs the server is told every 5 minutes that this install is still in use. The
// server refuses the same install from another line while those beats keep coming, and the
// answer to a beat carries the current rights (a revoked right stops within 5 minutes).
constexpr int kBeatSeconds = 300;
constexpr int kPingSeconds = 5;

std::mutex g_mutex;
Status g_status;
std::atomic<u32> g_generation{0};
std::atomic<int> g_ping{-1};

std::string ToHex(const u8* data, std::size_t size) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(size * 2);
    for (std::size_t i = 0; i < size; i++) {
        out.push_back(digits[data[i] >> 4]);
        out.push_back(digits[data[i] & 15]);
    }
    return out;
}

std::mutex g_android_id_mutex;
std::string g_android_id; // Android: set by the app (SetMachineId)

/// A value that stays the same on this machine and differs on another one ("" if unknown).
std::string MachineId() {
#ifdef _WIN32
    char buf[128] = {};
    DWORD size = sizeof(buf) - 1;
    if (RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Cryptography", "MachineGuid",
                     RRF_RT_REG_SZ | 0x00010000 /* RRF_SUBKEY_WOW6464KEY */, nullptr, buf,
                     &size) == ERROR_SUCCESS) {
        return std::string(buf);
    }
    return {};
#elif defined(__linux__) && !defined(__ANDROID__)
    std::string id;
    if (FileUtil::ReadFileToString(true, "/etc/machine-id", id) > 0) {
        while (!id.empty() && (id.back() == '\n' || id.back() == '\r')) {
            id.pop_back();
        }
        return id;
    }
    return {};
#elif defined(__ANDROID__)
    std::scoped_lock lock{g_android_id_mutex};
    return g_android_id;
#else
    return {};
#endif
}

/// The install's key: sha256(32 random bytes kept in the config folder + the machine's id).
/// Copying the file to another machine gives another key, i.e. a new application.
std::string InstallKey() {
    const std::string path =
        FileUtil::GetUserPath(FileUtil::UserPath::ConfigDir) + "mh4g_online.key";
    std::string seed;
    bool ok = false;
    if (FileUtil::Exists(path) && FileUtil::ReadFileToString(true, path, seed) > 0) {
        while (!seed.empty() &&
               (seed.back() == '\n' || seed.back() == '\r' || seed.back() == ' ')) {
            seed.pop_back();
        }
        ok = seed.size() == 64 && seed.find_first_not_of("0123456789abcdef") == std::string::npos;
    }
    if (!ok) {
        u8 random[32];
        CryptoPP::AutoSeededRandomPool rng;
        rng.GenerateBlock(random, sizeof(random));
        seed = ToHex(random, sizeof(random));
        if (FileUtil::WriteStringToFile(true, path, seed) == 0) {
            LOG_ERROR(Frontend, "MH4G online: could not write {}", path);
        }
    }
    const std::string material = seed + "|" + MachineId();
    u8 digest[CryptoPP::SHA256::DIGESTSIZE];
    CryptoPP::SHA256().CalculateDigest(digest, reinterpret_cast<const u8*>(material.data()),
                                       material.size());
    return ToHex(digest, sizeof(digest));
}

/// The machine's id as the server sees it (a hash, never the id itself; "" if unknown). It lets
/// the server recognise a machine it has banned even after the key file was deleted.
std::string MachineHash() {
    const std::string id = MachineId();
    if (id.empty()) {
        return {};
    }
    const std::string material = "mh4g-machine|" + id;
    u8 digest[CryptoPP::SHA256::DIGESTSIZE];
    CryptoPP::SHA256().CalculateDigest(digest, reinterpret_cast<const u8*>(material.data()),
                                       material.size());
    return ToHex(digest, sizeof(digest));
}

std::string JsonEscape(const std::string& in) {
    std::string out;
    for (const unsigned char c : in) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(static_cast<char>(c));
        } else if (c < 0x20) {
            out += fmt::format("\\u{:04x}", c);
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

/// The value of "key" in a flat JSON object, as text (strings without their quotes). The
/// answers of the server are flat and short, so this is all the parsing that is needed.
std::string JsonField(const std::string& json, const std::string& key) {
    const std::string needle = "\"" + key + "\"";
    std::size_t pos = json.find(needle);
    if (pos == std::string::npos) {
        return {};
    }
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) {
        return {};
    }
    pos++;
    while (pos < json.size() && json[pos] == ' ') {
        pos++;
    }
    if (pos >= json.size()) {
        return {};
    }
    std::string out;
    if (json[pos] == '"') {
        for (pos++; pos < json.size() && json[pos] != '"'; pos++) {
            if (json[pos] == '\\' && pos + 1 < json.size()) {
                pos++;
            }
            out.push_back(json[pos]);
        }
    } else {
        while (pos < json.size() && json[pos] != ',' && json[pos] != '}' && json[pos] != ' ') {
            out.push_back(json[pos++]);
        }
    }
    return out;
}

/// One request: box(json) to the server, box(json) back. "" when anything fails (reason in
/// `error`).
std::string Call(const std::string& json, std::string& error, std::size_t max_answer = 65536) {
    using namespace CryptoPP::NaCl;
    u8 pk[crypto_box_PUBLICKEYBYTES], sk[crypto_box_SECRETKEYBYTES], nonce[crypto_box_NONCEBYTES];
    if (crypto_box_keypair(pk, sk) != 0) {
        error = "keypair";
        return {};
    }
    CryptoPP::AutoSeededRandomPool rng;
    rng.GenerateBlock(nonce, sizeof(nonce));

    std::vector<u8> plain(crypto_box_ZEROBYTES + json.size(), 0);
    std::memcpy(plain.data() + crypto_box_ZEROBYTES, json.data(), json.size());
    std::vector<u8> boxed(plain.size(), 0);
    if (crypto_box(boxed.data(), plain.data(), plain.size(), nonce, kServerPublicKey, sk) != 0) {
        error = "box";
        return {};
    }
    std::string body(reinterpret_cast<const char*>(pk), sizeof(pk));
    body.append(reinterpret_cast<const char*>(nonce), sizeof(nonce));
    body.append(reinterpret_cast<const char*>(boxed.data()) + crypto_box_BOXZEROBYTES,
                boxed.size() - crypto_box_BOXZEROBYTES);

    httplib::Client client(kHost, kPort);
    client.set_connection_timeout(6);
    client.set_read_timeout(8);
    client.set_write_timeout(6);
    const auto response = client.Post("/v1", body, "application/octet-stream");
    if (!response) {
        error = "no answer";
        return {};
    }
    if (response->status != 200) {
        error = fmt::format("http {}", response->status);
        return {};
    }
    const std::string& in = response->body;
    if (in.size() < crypto_box_NONCEBYTES + 16 || in.size() > max_answer) {
        error = "short answer";
        return {};
    }
    std::vector<u8> cipher(crypto_box_BOXZEROBYTES + in.size() - crypto_box_NONCEBYTES, 0);
    std::memcpy(cipher.data() + crypto_box_BOXZEROBYTES, in.data() + crypto_box_NONCEBYTES,
                in.size() - crypto_box_NONCEBYTES);
    std::vector<u8> opened(cipher.size(), 0);
    if (crypto_box_open(opened.data(), cipher.data(), cipher.size(),
                        reinterpret_cast<const u8*>(in.data()), kServerPublicKey, sk) != 0) {
        error = "answer is not from the server";
        return {};
    }
    return std::string(reinterpret_cast<const char*>(opened.data()) + crypto_box_ZEROBYTES,
                       opened.size() - crypto_box_ZEROBYTES);
}

/// Reads an answer of the server into `status`. False if the answer is not usable.
bool ReadAnswer(const std::string& answer, const std::string& nonce, Status& status) {
    if (answer.empty()) {
        return false;
    }
    if (JsonField(answer, "ok") != "true") {
        status.state = State::Offline;
        status.error = "refused: " + JsonField(answer, "error");
        return true;
    }
    if (JsonField(answer, "nonce") != nonce) {
        return false;
    }
    const std::string state = JsonField(answer, "status");
    status.state = state == "approved"   ? State::Approved
                   : state == "pending"  ? State::Pending
                   : state == "rejected" ? State::Rejected
                   : state == "disabled" ? State::Disabled
                   : state == "busy"     ? State::Busy
                                         : State::Offline;
    status.number = std::atoi(JsonField(answer, "number").c_str());
    status.limited = JsonField(answer, "limited") == "true";
    status.ta = JsonField(answer, "ta") == "true";
    status.menu = JsonField(answer, "menu") == "true";
    status.valid_until = std::atoll(JsonField(answer, "valid_until").c_str());
    status.name = JsonField(answer, "name");
    status.base = JsonField(answer, "base");
    status.room_host = JsonField(answer, "room_host");
    status.room_port = std::atoi(JsonField(answer, "room_port").c_str());
    status.room_password = JsonField(answer, "room_pw");
    status.error = status.state == State::Offline ? "unknown status" : "";
    return true;
}

std::string NewNonce() {
    u8 random[16];
    CryptoPP::AutoSeededRandomPool rng;
    rng.GenerateBlock(random, sizeof(random));
    return ToHex(random, sizeof(random));
}

void Publish(const Status& status, u32 generation) {
    LOG_INFO(Frontend, "MH4G online: state={} number={} limited={} ta={} menu={} error={}",
             static_cast<int>(status.state), status.number, status.limited, status.ta, status.menu,
             status.error);
    std::scoped_lock lock{g_mutex};
    if (generation == g_generation.load()) {
        g_status = status;
    }
}

/// Sends the new part of the plugin's log files to the server (only an approved install is
/// accepted). The plugin writes them on the emulated SD card; the 3DS plugin sends the same files
/// itself. What was sent is remembered per file in the config folder, so each line goes once; a
/// file that got shorter (the plugin moved it to log/old) is sent from its start.
void SendLogs(const std::string& key, u32 generation) {
    static const char* const kFiles[] = {"mh4g_game_log.txt", "mh4g_stats.txt",
                                         "mh4g_battle_log.txt", "mh4g_myset_log.txt",
                                         "mh4g_loot_log.txt"};
    static const char* const kTags[] = {"game", "stats", "battle", "myset", "loot"};
    // The loot log (appraised weapons and charms, derived guild quests) is never skipped: it goes
    // in chunks from where the last send stopped, each ending at a line end.
    constexpr std::size_t kLoot = 4;
    constexpr std::size_t kCount = sizeof(kFiles) / sizeof(kFiles[0]);
    constexpr std::size_t kChunk = 64 * 1024;
    const std::string dir =
        FileUtil::GetUserPath(FileUtil::UserPath::SDMCDir) + "luma/plugins/000400000011D700/log/";
    const std::string sent_path =
        FileUtil::GetUserPath(FileUtil::UserPath::ConfigDir) + "mh4g_log_sent.txt";
    u64 sent[kCount] = {};
    {
        std::string text;
        if (FileUtil::ReadFileToString(true, sent_path, text) > 0) {
            std::size_t pos = 0;
            for (std::size_t i = 0; i < kCount && pos < text.size(); i++) {
                char* end = nullptr;
                sent[i] = std::strtoull(text.c_str() + pos, &end, 10);
                pos = static_cast<std::size_t>(end - text.c_str());
            }
        }
    }
    bool changed = false;
    for (std::size_t i = 0; i < kCount; i++) {
        if (generation != g_generation.load()) {
            return;
        }
        FileUtil::IOFile file(dir + kFiles[i], "rb");
        if (!file.IsOpen()) {
            continue;
        }
        const u64 size = file.GetSize();
        u64 from = sent[i] > size ? 0 : sent[i];
        u64 to = size;
        if (i == kLoot) {
            if (to - from > kChunk) {
                to = from + kChunk;
            }
        } else if (size - from > kChunk) {
            from = size - kChunk;
        }
        if (from >= size) {
            continue;
        }
        std::string data(static_cast<std::size_t>(to - from), '\0');
        if (!file.Seek(static_cast<s64>(from), SEEK_SET) ||
            file.ReadBytes(data.data(), data.size()) != data.size()) {
            continue;
        }
        file.Close();
        if (i == kLoot && to < size) {
            const std::size_t cut = data.rfind('\n');
            if (cut != std::string::npos) {
                data.resize(cut + 1);
                to = from + data.size();
            }
        }
        std::string packed;
        try {
            CryptoPP::StringSource source(data, true,
                                          new CryptoPP::ZlibCompressor(new CryptoPP::Base64Encoder(
                                              new CryptoPP::StringSink(packed), false)));
        } catch (const CryptoPP::Exception&) {
            continue;
        }
        std::string error;
        const std::string answer =
            Call(fmt::format(R"({{"op":"log","key":"{}","tag":"{}","data":"{}"}})", key, kTags[i],
                             packed),
                 error);
        if (!answer.empty() && JsonField(answer, "ok") == "true") {
            sent[i] = to;
            changed = true;
        } else {
            LOG_WARNING(Frontend, "MH4G online: log {} not sent: {}", kTags[i],
                        answer.empty() ? error : answer);
        }
    }
    if (changed) {
        std::string text;
        for (std::size_t i = 0; i < kCount; i++) {
            text += fmt::format("{} ", sent[i]);
        }
        text += "\n";
        FileUtil::WriteStringToFile(true, sent_path, text);
    }
}

void Worker(std::string username, u32 generation) {
    Status status;
    status.state = State::Offline;

    const std::string key = InstallKey();
    std::string nonce = NewNonce();
#ifdef __ANDROID__
    const char* kind = "android";
#else
    const char* kind = "pc";
#endif
    const std::string request = fmt::format(
        R"({{"op":"hello","key":"{}","name":"{}","kind":"{}","ver":"{}","nonce":"{}","machine":"{}"}})",
        key, JsonEscape(username), kind, kProtocolVersion, nonce, MachineHash());

    std::string error;
    std::string answer;
    for (int attempt = 0; attempt < 3 && answer.empty(); attempt++) {
        if (attempt > 0) {
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
        if (generation != g_generation.load()) {
            return;
        }
        answer = Call(request, error);
    }
    if (!ReadAnswer(answer, nonce, status)) {
        status.state = State::Offline;
        status.error = answer.empty() ? error : "old answer";
    }
    Publish(status, generation);
    if (status.state == State::Approved) {
        SendLogs(key, generation);
    }

    // Beats, for as long as this boot lasts. A beat that fails changes nothing (a short loss of
    // the line must not take the rights away); an answer always replaces the state.
    while (status.state == State::Approved || status.state == State::Pending) {
        for (int second = 0; second < kBeatSeconds; second++) {
            if (second % kPingSeconds == 0) {
                const int ping = TcpPing(kHost, static_cast<u16>(kPort));
                if (generation == g_generation.load()) {
                    g_ping = ping;
                }
            }
            std::this_thread::sleep_for(std::chrono::seconds(1));
            if (generation != g_generation.load()) {
                return;
            }
        }
        nonce = NewNonce();
        const std::string beat =
            fmt::format(R"({{"op":"beat","key":"{}","nonce":"{}"}})", key, nonce);
        answer = Call(beat, error);
        if (generation != g_generation.load()) {
            return;
        }
        Status next = status;
        if (ReadAnswer(answer, nonce, next) && next.state != State::Offline) {
            if (next.state != status.state || next.limited != status.limited ||
                next.ta != status.ta || next.menu != status.menu) {
                Publish(next, generation);
            }
            status = next;
        }
        if (status.state == State::Approved) {
            SendLogs(key, generation);
        }
    }
}

// The content (machine code the plugin runs) of the last "content" answer. It is kept only in
// memory, for the build of the plugin that asked for it.
std::mutex g_content_mutex;
std::string g_content_build;
std::vector<u8> g_content_parts[4]; // base, limited, TA (machine code), the cheats text

std::vector<u8> Base64(const std::string& text) {
    std::string out;
    try {
        CryptoPP::StringSource source(text, true,
                                      new CryptoPP::Base64Decoder(new CryptoPP::StringSink(out)));
    } catch (const CryptoPP::Exception&) {
        return {};
    }
    return std::vector<u8>(out.begin(), out.end());
}

} // Anonymous namespace

namespace {

// The fetch runs on its own thread: the plg:ldr command is answered on the emulation thread, and
// waiting for the server there stopped the game for the whole round trip.
std::string g_content_busy; // build being fetched ("" = none)
int g_content_code = 0;     // result of the last finished fetch (for g_content_build)

// sha256 of the plugin file as hex ("" if it cannot be read). The server hands out content only
// for the plugin files it knows, so a changed plugin gets nothing.
std::string FileSha256(const std::string& path) {
    FileUtil::IOFile file(path, "rb");
    if (!file.IsOpen()) {
        return {};
    }
    std::vector<u8> data(file.GetSize());
    if (data.empty() || file.ReadBytes(data.data(), data.size()) != data.size()) {
        return {};
    }
    u8 digest[CryptoPP::SHA256::DIGESTSIZE];
    CryptoPP::SHA256().CalculateDigest(digest, data.data(), data.size());
    std::string out;
    for (const u8 b : digest) {
        out += fmt::format("{:02x}", b);
    }
    return out;
}

// The plugin keeps itself up to date: the server has the latest plugin of this install's channel;
// when its sha256 differs from the loaded file, it is fetched in parts into <plugin>.new, checked,
// and put in place of the plugin (the old one renamed to .old first). The game uses it from the
// next start. Approved installs only.
void UpdatePlugin(const std::string& plugin_path, const std::string& shell) {
    static std::atomic<bool> done{false};
    if (plugin_path.empty() || shell.empty() || done.exchange(true)) {
        return;
    }
    std::string nonce = NewNonce();
    std::string error;
    std::string answer = Call(
        fmt::format(R"({{"op":"update","key":"{}","kind":"azahar","shell":"{}","nonce":"{}"}})",
                    InstallKey(), shell, nonce),
        error);
    if (answer.empty() || JsonField(answer, "ok") != "true" ||
        JsonField(answer, "nonce") != nonce) {
        LOG_WARNING(Frontend, "MH4G online: update check failed: {}",
                    answer.empty() ? error : JsonField(answer, "error"));
        return;
    }
    const std::string latest = JsonField(answer, "latest");
    const long long size = std::atoll(JsonField(answer, "size").c_str());
    if (latest.empty() || latest == shell) {
        LOG_INFO(Frontend, "MH4G online: the plugin is up to date");
        return;
    }
    if (size <= 0 || size > 8 * 1024 * 1024) {
        return;
    }
    LOG_INFO(Frontend, "MH4G online: a new plugin ({} bytes), fetching", size);
    std::vector<u8> data;
    data.reserve(static_cast<std::size_t>(size));
    while (static_cast<long long>(data.size()) < size) {
        std::vector<u8> part;
        for (int attempt = 0; attempt < 3 && part.empty(); attempt++) {
            if (attempt > 0) {
                std::this_thread::sleep_for(std::chrono::seconds(1));
            }
            nonce = NewNonce();
            answer = Call(
                fmt::format(
                    R"({{"op":"update","key":"{}","kind":"azahar","sha":"{}","offset":{},"nonce":"{}"}})",
                    InstallKey(), latest, data.size(), nonce),
                error, 512 * 1024);
            if (!answer.empty() && JsonField(answer, "ok") == "true" &&
                JsonField(answer, "nonce") == nonce) {
                part = Base64(JsonField(answer, "data"));
            }
        }
        if (part.empty()) {
            LOG_WARNING(Frontend, "MH4G online: the new plugin could not be fetched");
            return;
        }
        data.insert(data.end(), part.begin(), part.end());
    }
    u8 digest[CryptoPP::SHA256::DIGESTSIZE];
    CryptoPP::SHA256().CalculateDigest(digest, data.data(), data.size());
    std::string got;
    for (const u8 b : digest) {
        got += fmt::format("{:02x}", b);
    }
    if (static_cast<long long>(data.size()) != size || got != latest) {
        LOG_WARNING(Frontend, "MH4G online: the new plugin does not match, kept the old one");
        return;
    }
    const std::string tmp = plugin_path + ".new";
    const std::string old = plugin_path + ".old";
    {
        FileUtil::IOFile file(tmp, "wb");
        if (!file.IsOpen() || file.WriteBytes(data.data(), data.size()) != data.size()) {
            LOG_WARNING(Frontend, "MH4G online: could not write {}", tmp);
            return;
        }
    }
    FileUtil::Delete(old);
    if (!FileUtil::Rename(plugin_path, old)) {
        FileUtil::Delete(tmp);
        return;
    }
    if (!FileUtil::Rename(tmp, plugin_path)) {
        FileUtil::Rename(old, plugin_path);
        return;
    }
    FileUtil::Delete(old);
    LOG_INFO(Frontend, "MH4G online: the plugin was updated, used from the next start");
}

void FetchContent(std::string build, std::string plugin_path, u32 generation) {
    const std::string nonce = NewNonce();
    const std::string shell = FileSha256(plugin_path);
    const std::string request =
        fmt::format(R"({{"op":"content","key":"{}","build":"{}","shell":"{}","nonce":"{}"}})",
                    InstallKey(), build, shell, nonce);
    std::string error;
    const std::string answer = Call(request, error, 4 * 1024 * 1024);
    int code = 0;
    bool refused_update = false; // the server wants a newer plugin first
    std::vector<u8> got[4];
    if (answer.empty()) {
        LOG_WARNING(Frontend, "MH4G online: content for build {} failed: {}", build, error);
        code = 4;
    } else if (JsonField(answer, "ok") != "true" || JsonField(answer, "nonce") != nonce) {
        LOG_WARNING(Frontend, "MH4G online: content for build {} refused: {}", build,
                    JsonField(answer, "error"));
        const std::string why = JsonField(answer, "error");
        code = why == "no build" ? 3 : why == "bad shell" ? 6 : 2;
        refused_update = why == "update";
    } else {
        // Only the "parts" object: the answer also has top-level "limited" / "ta" (the rights).
        std::string parts;
        const auto at = answer.find("\"parts\"");
        if (at != std::string::npos) {
            const auto open = answer.find('{', at);
            const auto close = answer.find('}', open);
            if (close != std::string::npos) {
                parts = answer.substr(open, close - open + 1);
            }
        }
        static constexpr const char* kNames[3] = {"base", "limited", "ta"};
        for (int i = 0; i < 3; i++) {
            got[i] = parts.empty() ? std::vector<u8>{} : Base64(JsonField(parts, kNames[i]));
        }
        // The cheats of the plugin (the ActionReplay text the overlay shows): zlib, then base64.
        const std::vector<u8> packed = Base64(JsonField(answer, "cheats"));
        if (!packed.empty()) {
            try {
                std::string text;
                CryptoPP::StringSource source(
                    packed.data(), packed.size(), true,
                    new CryptoPP::ZlibDecompressor(new CryptoPP::StringSink(text)));
                got[3].assign(text.begin(), text.end());
            } catch (const CryptoPP::Exception& e) {
                LOG_WARNING(Frontend, "MH4G online: the cheats could not be unpacked: {}",
                            e.what());
            }
        }
        LOG_INFO(Frontend,
                 "MH4G online: content for build {}: base {} limited {} ta {} cheats {} bytes",
                 build, got[0].size(), got[1].size(), got[2].size(), got[3].size());
    }
    {
        std::scoped_lock lock{g_content_mutex};
        if (generation == g_generation.load() && g_content_busy == build) {
            g_content_busy.clear();
            g_content_build = build;
            g_content_code = code;
            for (int i = 0; i < 4; i++) {
                g_content_parts[i] = std::move(got[i]);
            }
        }
    }
    // The server refuses the content to an outdated plugin ("update"): the new plugin is fetched
    // all the same, and the game gets its content after a restart.
    if (code == 0 || refused_update) {
        UpdatePlugin(plugin_path, shell);
    }
}

} // Anonymous namespace

int GetContent(const std::string& build, int part, const std::string& plugin_path,
               std::vector<u8>& out) {
    out.clear();
    if (part < 0 || part > 3) {
        return 3;
    }
    const Status status = Get();
    if (status.state == State::Idle || status.state == State::Connecting) {
        return 1;
    }
    if (status.state != State::Approved) {
        return 2;
    }
    std::scoped_lock lock{g_content_mutex};
    if (g_content_build != build) {
        if (g_content_busy != build) {
            g_content_busy = build;
            std::thread(FetchContent, build, plugin_path, g_generation.load()).detach();
        }
        return 1; // ask again later
    }
    if (g_content_code != 0) {
        return g_content_code;
    }
    if (g_content_parts[part].empty()) {
        return 3;
    }
    out = g_content_parts[part];
    return 0;
}

/// Joins to the Ver3.0 room use the registered name and the room's password (the server hands both
/// to approved installs). Called on the joining thread: waits (at most 10 s) while the check at
/// boot is still running, since the frontends join their last room right at boot.
static void JoinOverride(const std::string& host, u16 port, std::string& nickname,
                         std::string& password) {
    for (int i = 0; i < 100 && Get().state == State::Connecting; i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    const Status status = Get();
    if (status.state != State::Approved || status.room_host.empty() || status.room_host != host ||
        status.room_port != port) {
        return;
    }
    if (!status.base.empty()) {
        nickname = status.name;
    }
    if (!status.room_password.empty()) {
        password = status.room_password;
    }
    LOG_INFO(Frontend, "MH4G online: joining the Ver3.0 room as {}", nickname);
}

namespace {
std::mutex g_room_mutex;
std::string g_room_target;         // "host:port" checked last
std::atomic<u32> g_room_check{0};  // generation of the check
std::atomic<int> g_room_public{0}; // answer for g_room_target

void CheckRoom(std::string host, u16 port, u32 check) {
    std::string error;
    std::string answer;
    const std::string nonce = NewNonce();
    const std::string request =
        fmt::format(R"({{"op":"room","key":"{}","host":"{}","port":{},"nonce":"{}"}})",
                    InstallKey(), JsonEscape(host), port, nonce);
    for (int attempt = 0; attempt < 3 && answer.empty(); attempt++) {
        if (attempt > 0) {
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
        if (check != g_room_check.load()) {
            return;
        }
        answer = Call(request, error);
    }
    if (check != g_room_check.load()) {
        return;
    }
    const bool usable =
        !answer.empty() && JsonField(answer, "ok") == "true" && JsonField(answer, "nonce") == nonce;
    const bool is_public = usable && JsonField(answer, "public") == "true";
    const bool is_ours = usable && JsonField(answer, "ours") == "true";
    g_room_public = is_public ? 1 : is_ours ? 2 : 0;
    LOG_INFO(Frontend, "MH4G online: room {}:{} public={} ver3={} ({})", host, port, is_public,
             is_ours,
             usable ? "lobby " + JsonField(answer, "lobby") : (answer.empty() ? error : "refused"));
}
} // namespace

int RoomPublic() {
    const auto member = Network::GetRoomMember().lock();
    if (!member || !member->IsConnected()) {
        return 0;
    }
    const auto [host, port] = Network::RoomMember::LastJoinTarget();
    const std::string target = fmt::format("{}:{}", host, port);
    {
        std::scoped_lock lock{g_room_mutex};
        if (target != g_room_target) {
            g_room_target = target;
            g_room_public = 0;
            std::thread(CheckRoom, host, port, ++g_room_check).detach();
        }
    }
    return g_room_public.load();
}

std::string RegisteredName() {
    const Status status = Get();
    return status.state == State::Approved ? status.base : std::string();
}

void Start(const std::string& username) {
    Network::RoomMember::SetJoinOverride(JoinOverride);
    const u32 generation = ++g_generation;
    {
        std::scoped_lock lock{g_mutex};
        g_status = {};
        g_status.state = State::Connecting;
    }
    g_ping = -1;
    std::thread(Worker, username, generation).detach();
}

u32 Rights() {
    const Status status = Get();
    if (status.state == State::Idle || status.state == State::Connecting) {
        return 0xFFFFFFFF;
    }
    if (status.state != State::Approved) {
        return 0;
    }
    return 1u | (status.limited ? 2u : 0u) | (status.ta ? 4u : 0u) | (status.menu ? 8u : 0u);
}

void SetMachineId(const std::string& id) {
    std::scoped_lock lock{g_android_id_mutex};
    g_android_id = id;
}

void Reset() {
    ++g_generation;
    {
        std::scoped_lock lock{g_content_mutex};
        g_content_build.clear();
        g_content_busy.clear();
        g_content_code = 0;
        for (auto& part : g_content_parts) {
            part.clear();
            part.shrink_to_fit();
        }
    }
    std::scoped_lock lock{g_mutex};
    g_status = {};
}

Status Get() {
    std::scoped_lock lock{g_mutex};
    return g_status;
}

int Ping() {
    return g_ping.load();
}

} // namespace Mh4gOnline
