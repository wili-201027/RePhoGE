#pragma once

#include "core/JsonValue.h"

#include <atomic>
#include <cstddef>
#include <deque>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace rpge::core {

struct BridgeMessage {
    std::uint64_t clientId=0;
    std::string role;
    json::Value payload;
};

// Loopback-only authenticated TCP bridge. A length-prefixed JSON protocol
// isolates the WPF editor, widget-host process and external AI tools from
// engine pointers. poll() and message handlers run on the calling thread.
class LocalEditorBridge {
    struct Client;
public:
    static constexpr std::size_t MaxMessageBytes=16u*1024u*1024u;
    static constexpr std::size_t MaxQueuedMessages=512;

    LocalEditorBridge()=default;
    ~LocalEditorBridge();
    LocalEditorBridge(const LocalEditorBridge&)=delete;
    LocalEditorBridge& operator=(const LocalEditorBridge&)=delete;

    bool start(std::uint16_t port,const std::string& endpointFile,
               std::string* error=nullptr);
    void stop()noexcept;
    bool running()const noexcept{return running_.load(std::memory_order_acquire);}
    std::uint16_t port()const noexcept{return port_;}
    const std::string& token()const noexcept{return token_;}
    const std::string& endpointFile()const noexcept{return endpointFile_;}

    bool poll(BridgeMessage& message);
    bool send(std::uint64_t clientId,const json::Value& payload);
    std::size_t broadcast(const std::string& role,const json::Value& payload);
    std::size_t connectedClients()const;
    std::size_t queuedMessages()const;
    std::uint64_t droppedMessages()const noexcept {
        return droppedMessages_.load(std::memory_order_relaxed);
    }

private:
    void acceptLoop();
    void clientLoop(const std::shared_ptr<Client>& client);
    void closeClientSocket(const std::shared_ptr<Client>& client) noexcept;
    void reapFinishedThreads();
    bool sendClient(const std::shared_ptr<Client>& client,
                    const json::Value& payload);
    std::shared_ptr<Client> findClient(std::uint64_t id)const;
    void removeClient(std::uint64_t id)noexcept;

    std::atomic<bool> running_{false};
    std::atomic<std::uint64_t> nextClientId_{1};
    std::atomic<std::uint64_t> droppedMessages_{0};
    std::uint16_t port_=0;
    std::string token_;
    std::string endpointFile_;
    std::intptr_t listenSocket_=-1;
    std::thread acceptThread_;
    std::vector<std::thread> clientThreads_;
    std::mutex finishedThreadsMutex_;
    std::unordered_set<std::thread::id> finishedThreadIds_;
    mutable std::mutex clientsMutex_;
    std::vector<std::shared_ptr<Client>> clients_;
    mutable std::mutex queueMutex_;
    std::deque<BridgeMessage> queue_;
};

} // namespace rpge::core
