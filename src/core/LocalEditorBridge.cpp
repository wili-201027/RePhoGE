#include "core/LocalEditorBridge.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <random>
#include <sstream>
#include <cstdio>
#include <utility>
#include <deque>

#ifdef _WIN32
#  define NOMINMAX
#  include <winsock2.h>
#  include <ws2tcpip.h>
#else
#  include <arpa/inet.h>
#  include <netinet/in.h>
#  include <sys/socket.h>
#  include <sys/types.h>
#  include <sys/stat.h>
#  include <unistd.h>
#  include <sys/stat.h>
#endif

namespace rpge::core {
namespace {
#ifdef _WIN32
using Socket=SOCKET;
constexpr Socket InvalidSocket=INVALID_SOCKET;
Socket socketOf(std::intptr_t value){return static_cast<Socket>(value);}
std::intptr_t storeSocket(Socket value){return static_cast<std::intptr_t>(value);}
void closeSocket(Socket s){if(s!=InvalidSocket){shutdown(s,SD_BOTH);closesocket(s);}}
#else
using Socket=int;
constexpr Socket InvalidSocket=-1;
Socket socketOf(std::intptr_t value){return static_cast<Socket>(value);}
std::intptr_t storeSocket(Socket value){return static_cast<std::intptr_t>(value);}
void closeSocket(Socket s){if(s>=0){shutdown(s,SHUT_RDWR);close(s);}}
#endif
constexpr std::uint32_t ProtocolVersion=1;
constexpr std::size_t MaxClients=4;

bool sendAll(Socket socket,const void* source,std::size_t bytes){
    const auto* data=static_cast<const char*>(source);
    std::size_t sent=0;
    while(sent<bytes){
#ifdef _WIN32
        const int n=::send(socket,data+sent,static_cast<int>(std::min<std::size_t>(bytes-sent,1u<<20)),0);
#else
        const ssize_t n=::send(socket,data+sent,bytes-sent,MSG_NOSIGNAL);
#endif
        if(n<=0)return false;sent+=static_cast<std::size_t>(n);
    }
    return true;
}
bool receiveAll(Socket socket,void* destination,std::size_t bytes){
    auto* data=static_cast<char*>(destination);std::size_t received=0;
    while(received<bytes){
#ifdef _WIN32
        const int n=::recv(socket,data+received,static_cast<int>(std::min<std::size_t>(bytes-received,1u<<20)),0);
#else
        const ssize_t n=::recv(socket,data+received,bytes-received,0);
#endif
        if(n<=0)return false;received+=static_cast<std::size_t>(n);
    }
    return true;
}
bool sendJson(Socket socket,const json::Value& value){
    const std::string body=value.dump();
    if(body.empty()||body.size()>LocalEditorBridge::MaxMessageBytes)return false;
    const std::uint32_t n=static_cast<std::uint32_t>(body.size());
    const std::array<unsigned char,4> prefix={
        static_cast<unsigned char>((n>>24)&255),static_cast<unsigned char>((n>>16)&255),
        static_cast<unsigned char>((n>>8)&255),static_cast<unsigned char>(n&255)};
    return sendAll(socket,prefix.data(),prefix.size())&&sendAll(socket,body.data(),body.size());
}
bool receiveJson(Socket socket,json::Value& value){
    std::array<unsigned char,4> prefix{};
    if(!receiveAll(socket,prefix.data(),prefix.size()))return false;
    const std::uint32_t n=(static_cast<std::uint32_t>(prefix[0])<<24)|
        (static_cast<std::uint32_t>(prefix[1])<<16)|
        (static_cast<std::uint32_t>(prefix[2])<<8)|prefix[3];
    if(n==0||n>LocalEditorBridge::MaxMessageBytes)return false;
    std::string body(n,'\0');
    if(!receiveAll(socket,&body[0],n))return false;
    std::string error;return json::Value::parse(body,value,&error);
}
bool constantTimeEqual(const std::string& a,const std::string& b)noexcept{
    if(a.size()!=b.size())return false;
    unsigned char difference=0;
    for(std::size_t i=0;i<a.size();++i)
        difference|=static_cast<unsigned char>(a[i]^b[i]);
    return difference==0;
}
std::string makeToken(){
    std::random_device random;
    std::array<unsigned char,32> bytes{};
    for(auto& b:bytes)b=static_cast<unsigned char>(random());
    static constexpr char hex[]="0123456789abcdef";
    std::string out;out.reserve(bytes.size()*2);
    for(auto b:bytes){out+=hex[b>>4];out+=hex[b&15];}
    return out;
}
std::string socketError(const char* operation){
#ifdef _WIN32
    return std::string(operation)+" failed with WSA error "+std::to_string(WSAGetLastError());
#else
    return std::string(operation)+" failed";
#endif
}
}

struct LocalEditorBridge::Client {
    std::uint64_t id=0;
    Socket socket=InvalidSocket;
    std::string role;
    std::atomic<bool> authenticated{false};
    std::mutex sendMutex;
};

LocalEditorBridge::~LocalEditorBridge(){stop();}

bool LocalEditorBridge::start(std::uint16_t requestedPort,
                              const std::string& endpointFile,
                              std::string* error){
    if(running())return true;
#ifdef _WIN32
    WSADATA data{};
    if(WSAStartup(MAKEWORD(2,2),&data)!=0){if(error)*error="WSAStartup failed";return false;}
#endif
    const Socket server=::socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    if(server==InvalidSocket){if(error)*error=socketError("socket");return false;}
    int reuse=1;
    setsockopt(server,SOL_SOCKET,SO_REUSEADDR,
#ifdef _WIN32
        reinterpret_cast<const char*>(&reuse),
#else
        &reuse,
#endif
        sizeof(reuse));
    sockaddr_in address{};address.sin_family=AF_INET;
    address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    address.sin_port=htons(requestedPort);
    if(::bind(server,reinterpret_cast<sockaddr*>(&address),sizeof(address))!=0||
       ::listen(server,static_cast<int>(MaxClients))!=0){
        if(error)*error=socketError("bind/listen");closeSocket(server);
#ifdef _WIN32
        WSACleanup();
#endif
        return false;
    }
#ifdef _WIN32
    int length=sizeof(address);
#else
    socklen_t length=sizeof(address);
#endif
    if(getsockname(server,reinterpret_cast<sockaddr*>(&address),&length)!=0){
        if(error)*error=socketError("getsockname");closeSocket(server);
#ifdef _WIN32
        WSACleanup();
#endif
        return false;
    }
    port_=ntohs(address.sin_port);
    token_=makeToken();endpointFile_=endpointFile;
    std::ofstream endpoint(endpointFile_,std::ios::binary|std::ios::trunc);
    if(!endpoint){
        if(error)*error="Could not create editor bridge endpoint file: "+endpointFile_;
        closeSocket(server);
#ifdef _WIN32
        WSACleanup();
#endif
        return false;
    }
    endpoint<<"RePhoGE-Bridge 1\n127.0.0.1\n"<<port_<<"\n"<<token_<<"\n";
    endpoint.close();
#ifndef _WIN32
    chmod(endpointFile_.c_str(),S_IRUSR|S_IWUSR);
#endif
    listenSocket_=storeSocket(server);
    running_.store(true,std::memory_order_release);
    queue_.reserve(MaxQueuedMessages);
    acceptThread_=std::thread([this]{acceptLoop();});
    return true;
}

void LocalEditorBridge::stop()noexcept{
    if(!running_.exchange(false,std::memory_order_acq_rel))return;
    closeSocket(socketOf(listenSocket_));listenSocket_=-1;
    {
        std::lock_guard<std::mutex> lock(clientsMutex_);
        for(const auto& client:clients_)closeSocket(client->socket);
    }
    if(acceptThread_.joinable())acceptThread_.join();
    for(auto& thread:clientThreads_)if(thread.joinable())thread.join();
    clientThreads_.clear();
    {std::lock_guard<std::mutex> lock(clientsMutex_);clients_.clear();}
    {std::lock_guard<std::mutex> lock(queueMutex_);queue_.clear();}
#ifdef _WIN32
    WSACleanup();
#endif
    if (!endpointFile_.empty()) std::remove(endpointFile_.c_str());
    endpointFile_.clear();
    token_.clear();port_=0;
}

void LocalEditorBridge::acceptLoop(){
    while(running()){
        sockaddr_in remote{};
#ifdef _WIN32
        int length=sizeof(remote);
#else
        socklen_t length=sizeof(remote);
#endif
        const Socket accepted=::accept(socketOf(listenSocket_),
            reinterpret_cast<sockaddr*>(&remote),&length);
        if(accepted==InvalidSocket){if(!running())break;continue;}
        if(remote.sin_addr.s_addr!=htonl(INADDR_LOOPBACK)){
            closeSocket(accepted);continue;
        }
        auto client=std::make_shared<Client>();
        client->id=nextClientId_.fetch_add(1,std::memory_order_relaxed);
        client->socket=accepted;
        {
            std::lock_guard<std::mutex> lock(clientsMutex_);
            if(clients_.size()>=MaxClients){closeSocket(accepted);continue;}
            clients_.push_back(client);
            clientThreads_.emplace_back([this,client]{clientLoop(client);});
        }
    }
}

void LocalEditorBridge::clientLoop(const std::shared_ptr<Client>& client){
    json::Value hello;
    if(!receiveJson(client->socket,hello)||!hello.isObject()||
       hello["type"].string()!="auth"||
       !constantTimeEqual(hello["token"].string(),token_)||
       static_cast<std::uint32_t>(hello["protocol"].number())!=ProtocolVersion){
        json::Value::Object failure{{"type","auth.result"},{"ok",false},{"error","authentication failed"}};
        sendJson(client->socket,json::Value(std::move(failure)));
        removeClient(client->id);return;
    }
    const std::string role=hello["role"].string();
    if(role!="editor"&&role!="widget-host"&&role!="ai"){
        json::Value::Object failure{{"type","auth.result"},{"ok",false},{"error","unsupported role"}};
        sendJson(client->socket,json::Value(std::move(failure)));
        removeClient(client->id);return;
    }
    client->role=role;client->authenticated.store(true,std::memory_order_release);
    sendJson(client->socket,json::Value::Object{
        {"type","auth.result"},{"ok",true},{"clientId",static_cast<double>(client->id)},
        {"protocol",static_cast<double>(ProtocolVersion)}});

    while(running()&&client->authenticated.load(std::memory_order_acquire)){
        json::Value message;if(!receiveJson(client->socket,message))break;
        if(!message.isObject())continue;
        bool queued=false;
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            if(queue_.size()<MaxQueuedMessages){
                queue_.push_back({client->id,client->role,std::move(message)});queued=true;
            }
        }
        if(!queued){
            droppedMessages_.fetch_add(1,std::memory_order_relaxed);
            sendJson(client->socket,json::Value::Object{
                {"type","error"},{"error","engine message queue full"}});
        }
    }
    removeClient(client->id);
}

void LocalEditorBridge::removeClient(std::uint64_t id)noexcept{
    std::shared_ptr<Client> removed;
    {
        std::lock_guard<std::mutex> lock(clientsMutex_);
        auto it=std::find_if(clients_.begin(),clients_.end(),
            [id](const auto& client){return client->id==id;});
        if(it!=clients_.end()){removed=*it;clients_.erase(it);}
    }
    if(removed){removed->authenticated.store(false,std::memory_order_release);closeSocket(removed->socket);}
}

bool LocalEditorBridge::poll(BridgeMessage& message){
    std::lock_guard<std::mutex> lock(queueMutex_);
    if(queue_.empty())return false;
    message=std::move(queue_.front());queue_.erase(queue_.begin());return true;
}
std::shared_ptr<LocalEditorBridge::Client> LocalEditorBridge::findClient(std::uint64_t id)const{
    std::lock_guard<std::mutex> lock(clientsMutex_);
    auto it=std::find_if(clients_.begin(),clients_.end(),
        [id](const auto& client){return client->id==id;});
    return it==clients_.end()?nullptr:*it;
}
bool LocalEditorBridge::sendClient(const std::shared_ptr<Client>& client,
                                   const json::Value& payload){
    if(!client||!client->authenticated.load(std::memory_order_acquire))return false;
    std::lock_guard<std::mutex> lock(client->sendMutex);
    return sendJson(client->socket,payload);
}
bool LocalEditorBridge::send(std::uint64_t id,const json::Value& payload){
    return sendClient(findClient(id),payload);
}
std::size_t LocalEditorBridge::broadcast(const std::string& role,
                                         const json::Value& payload){
    std::vector<std::shared_ptr<Client>> clients;
    {std::lock_guard<std::mutex> lock(clientsMutex_);clients=clients_;}
    std::size_t sent=0;
    for(const auto& client:clients)if(client->role==role&&sendClient(client,payload))++sent;
    return sent;
}
std::size_t LocalEditorBridge::connectedClients()const{
    std::lock_guard<std::mutex> lock(clientsMutex_);return clients_.size();
}
std::size_t LocalEditorBridge::queuedMessages()const{
    std::lock_guard<std::mutex> lock(queueMutex_);return queue_.size();
}

} // namespace rpge::core
