#include <Geode/Geode.hpp>
#include <Geode/modify/LevelEditorLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <winsock.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <chrono>
#include <utility>
using namespace geode::prelude;

namespace {
// Transport state is deliberately isolated from Cocos objects: the socket worker
// only exchanges strings. All game layer access stays on Geometry Dash's thread.
class LanLink {
public:
    static LanLink& get() { static LanLink link; return link; }

    void publish(std::string snapshot) {
        std::lock_guard lock(m_mutex);
        m_outgoing = std::move(snapshot);
    }

    std::string takeLatest() {
        std::lock_guard lock(m_mutex);
        return std::exchange(m_incoming, {});
    }

    void start() {
        if (m_running.exchange(true)) return;
        std::thread([this] { run(); }).detach();
    }

private:
    std::atomic_bool m_running{false};
    std::mutex m_mutex;
    std::string m_outgoing;
    std::string m_incoming;
    std::string m_lastSent;

    static bool sendAll(SOCKET s, const char* data, int size) {
        while (size > 0) {
            int n = ::send(s, data, size, 0);
            if (n <= 0) return false;
            data += n; size -= n;
        }
        return true;
    }

    static bool receiveAll(SOCKET s, char* data, int size) {
        while (size > 0) {
            int n = ::recv(s, data, size, 0);
            if (n <= 0) return false;
            data += n; size -= n;
        }
        return true;
    }

    bool exchange(SOCKET client) {
        // Builder sends one complete snapshot every ten seconds. Length framing
        // keeps arbitrary Geometry Dash level strings safe over TCP.
        if (Mod::get()->getSettingValue<std::string>("role") == "builder") {
            std::string packet;
            {
                std::lock_guard lock(m_mutex);
                packet = m_outgoing;
            }
            if (packet.empty() || packet == m_lastSent) return true;
            uint32_t size = htonl(static_cast<uint32_t>(packet.size()));
            if (!sendAll(client, reinterpret_cast<char*>(&size), sizeof(size)) ||
                !sendAll(client, packet.data(), static_cast<int>(packet.size()))) return false;
            log::info("LAN Live Builder: sent level snapshot ({} bytes)", packet.size());
            m_lastSent = std::move(packet);
            return true;
        }

        u_long available = 0;
        ioctlsocket(client, FIONREAD, &available);
        if (available < sizeof(uint32_t)) return true;
        uint32_t wireSize = 0;
        if (!receiveAll(client, reinterpret_cast<char*>(&wireSize), sizeof(wireSize))) return false;
        uint32_t size = ntohl(wireSize);
        if (size == 0 || size > 8 * 1024 * 1024) return false;
        std::string packet(size, '\0');
        if (!receiveAll(client, packet.data(), static_cast<int>(size))) return false;
        log::info("LAN Live Builder: received level snapshot ({} bytes)", packet.size());
        std::lock_guard lock(m_mutex);
        m_incoming = std::move(packet);
        return true;
    }

    void run() {
        WSADATA data{};
        int startupResult = WSAStartup(MAKEWORD(2, 2), &data);
        if (startupResult != 0) {
            log::error("LAN Live Builder: WSAStartup failed ({})", startupResult);
            return;
        }
        const auto port = static_cast<unsigned short>(Mod::get()->getSettingValue<int64_t>("port"));
        const bool builder = Mod::get()->getSettingValue<std::string>("role") == "builder";
        SOCKET listener = INVALID_SOCKET;
        SOCKET client = INVALID_SOCKET;
        if (builder) {
            listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_addr.s_addr = htonl(INADDR_ANY);
            address.sin_port = htons(port);
            if (listener == INVALID_SOCKET) {
                log::error("LAN Live Builder: socket creation failed ({})", WSAGetLastError());
                goto done;
            }
            if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR) {
                log::error("LAN Live Builder: bind on port {} failed ({})", port, WSAGetLastError());
                goto done;
            }
            if (listen(listener, 1) == SOCKET_ERROR) {
                log::error("LAN Live Builder: listen failed ({})", WSAGetLastError());
                goto done;
            }
            log::info("LAN Live Builder: waiting for player on TCP port {}", port);
            u_long nonblocking = 1;
            ioctlsocket(listener, FIONBIO, &nonblocking);
        }
        while (m_running) {
            if (client == INVALID_SOCKET) {
                if (builder) {
                    sockaddr_in peer{}; int peerSize = sizeof(peer);
                    SOCKET accepted = accept(listener, reinterpret_cast<sockaddr*>(&peer), &peerSize);
                    if (accepted != INVALID_SOCKET) {
                        u_long blocking = 0;
                        ioctlsocket(accepted, FIONBIO, &blocking);
                        client = accepted;
                        log::info("LAN Live Builder: player connected");
                    }
                } else {
                    client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                    sockaddr_in address{};
                    address.sin_family = AF_INET;
                    address.sin_port = htons(port);
                    auto ip = Mod::get()->getSettingValue<std::string>("host-ip");
                    if (client == INVALID_SOCKET || (address.sin_addr.s_addr = inet_addr(ip.c_str())) == INADDR_NONE ||
                        connect(client, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR) {
                        auto error = WSAGetLastError();
                        if (client != INVALID_SOCKET) closesocket(client);
                        client = INVALID_SOCKET;
                        log::warn("LAN Live Builder: cannot connect to {}:{} ({})", ip, port, error);
                        std::this_thread::sleep_for(std::chrono::seconds(2));
                        continue;
                    }
                    log::info("LAN Live Builder: connected to builder at {}:{}", ip, port);
                }
            }
            if (client != INVALID_SOCKET && !exchange(client)) {
                log::warn("LAN Live Builder: connection closed ({})", WSAGetLastError());
                closesocket(client); client = INVALID_SOCKET; m_lastSent.clear();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    done:
        if (client != INVALID_SOCKET) closesocket(client);
        if (listener != INVALID_SOCKET) closesocket(listener);
        WSACleanup();
    }
};

std::string s_lastApplied;
float s_captureTimer = 0.f;
}

class $modify(LiveBuilderEditor, LevelEditorLayer) {
    bool init(GJGameLevel* level, bool noUI) {
        if (!LevelEditorLayer::init(level, noUI)) return false;
        if (Mod::get()->getSettingValue<std::string>("role") == "builder") LanLink::get().start();
        return true;
    }

    void update(float dt) {
        LevelEditorLayer::update(dt);
        if (Mod::get()->getSettingValue<std::string>("role") != "builder") return;
        s_captureTimer += dt;
        if (s_captureTimer >= 10.f) {
            s_captureTimer = 0.f;
            LanLink::get().publish(this->getLevelString());
        }
    }
};

class $modify(LiveBuilderPlay, PlayLayer) {
    bool init(GJGameLevel* level, bool dontCreateObjects) {
        if (!PlayLayer::init(level, dontCreateObjects)) return false;
        if (Mod::get()->getSettingValue<std::string>("role") == "player") {
            s_lastApplied = level ? level->m_levelString : std::string{};
            LanLink::get().start();
        }
        return true;
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        if (Mod::get()->getSettingValue<std::string>("role") != "player") return;
        auto snapshot = LanLink::get().takeLatest();
        if (snapshot.empty() || snapshot == s_lastApplied) return;
        // Replace the level objects in-place, keeping this PlayLayer, players,
        // camera, and attempt alive. Using the complete snapshot also carries
        // object moves, edits, and deletions instead of appending duplicates.
        this->removeAllObjects();
        this->prepareCreateObjectsFromSetup(snapshot);
        this->processCreateObjectsFromSetup();
        this->createObjectsFromSetupFinished();
        if (m_level) m_level->m_levelString = snapshot;
        s_lastApplied = std::move(snapshot);
        log::info("LAN Live Builder: applied level snapshot in current PlayLayer");
    }
};




