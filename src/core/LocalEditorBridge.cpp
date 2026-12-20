#include "core/LocalEditorBridge.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <random>
#include <utility>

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
#  include <sys/time.h>
#endif

namespace rpge::core {
namespace {
#ifdef _WIN32
using Socket=SOCKET;
constexpr Socket InvalidSocket=INVALID_SOCKET;
Socket socketOf(std::intptr_t value){return static_cast<Socket>(value);}
std::intptr_t storeSocket(Socket value){return static_cast<std::intptr_t>(value);}
void closeSocket(Socket socket){
    if(socket!=InvalidSocket){shutdown(socket,SD_BOTH);closesocket(socket);}
}
#else
using Socket=int;
constexpr Socket InvalidSocket=-1;
Socket socketOf(std::intptr_t value){return static_cast<Socket>(value);}
std::intptr_t storeSocket(Socket value){return static_cast<std::intptr_t>(value);}
void closeSocket(Socket socket){
    if(socket>=0){shutdown(socket,SHUT_RDWR);close(socket);}
}
#endif
constexpr std::uint32_t ProtocolVersion=1;
constexpr std::size_t MaxClients=4;
constexpr std::uint32_t MaxReceiveChunk=1u<<20;

bool sendAll(Socket socket,const void* source,std::size_t bytes){
    const auto* data=static_cast<const char*>(source);
    std::size_t sent=0;
    while(sent<bytes){
        const std::size_t chunk=std::min(bytes-sent,static_cast<std::size_t>(MaxReceiveChunk));
#ifdef _WIN32
        const int n=::send(socket,data+sent,static_cast<int>(chunk),0);
#else
        const ssize_t n=::send(socket,data+sent,chunk,MSG_NOSIGNAL);
#endif
        if(n<=0)return false;
        sent+=static_cast<std::size_t>(n);
    }
    return true;
}
bool receiveAll(Socket socket,void* destination,std::size_t bytes){
    auto* data=static_cast<char*>(destination);
    std::size_t received=0;
    while(received<bytes){
        const std::size_t chunk=std::min(bytes-received,static_cast<std::size_t>(MaxReceiveChunk));
#ifdef _WIN32
        const int n=::recv(socket,data+received,static_cast<int>(chunk),0);
#else
        const ssize_t n=::recv(socket,data+received,chunk,0);
#endif
        if(n<=0)return false;
        received+=static_cast<std::size_t>(n);
    }
    return true;
}
bool sendJson(Socket socket,const json::Value& value){
    const std::string body=value.dump();
    if(body.empty()||body.size()>LocalEditorBridge::MaxMessageBytes)return false;
    const auto size=static_cast<std::uint32_t>(body.size());
    const std::array<unsigned char,4> prefix={
        static_cast<unsigned char>((size>>24)&255),
        static_cast<unsigned char>((size>>16)&255),
        static_cast<unsigned char>((size>>8)&255),
        static_cast<unsigned char>(size&255)};
    return sendAll(socket,prefix.data(),prefix.size())&&sendAll(socket,body.data(),body.size());
}
bool receiveJson(Socket socket,json::Value& value){
    std::array<unsigned char,4> prefix{};
    if(!receiveAll(socket,prefix.data(),prefix.size()))return false;
    const std::uint32_t size=(static_cast<std::uint32_t>(prefix[0])<<24)|
        (static_cast<std::uint32_t>(prefix[1])<<16)|
        (static_cast<std::uint32_t>(prefix[2])<<8)|prefix[3];
    if(size==0||size>LocalEditorBridge::MaxMessageBytes)return false;
    std::string body(size,'\0');
    if(!receiveAll(socket,&body[0],size))return false;
    std::string error;
    return json::Value::parse(body,value,&error);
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
    for(auto& byte:bytes)byte=static_cast<unsigned char>(random());
    static constexpr char hex[]="0123456789abcdef";
    std::string token;token.reserve(bytes.size()*2);
    for(const auto byte:bytes){token+=hex[byte>>4];token+=hex[byte&15];}
    return token;
}
std::string socketError(const char* operation){
#ifdef _WIN32
    return std::string(operation)+" failed with WSA error "+std::to_string(WSAGetLastError());
#else
    return std::string(operation)+" failed";
#endif
}
void setSocketSendTimeout(Socket socket){
#ifdef _WIN32
    const DWORD timeoutMs=1000;
    setsockopt(socket,SOL_SOCKET,SO_SNDTIMEO,
        reinterpret_cast<const char*>(&timeoutMs),sizeof(timeoutMs));
#else
    timeval timeout{};timeout.tv_sec=1;timeout.tv_usec=0;
    setsockopt(socket,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof(timeout));
#endif
}
}

struct LocalEditorBridge::Client {
    std::uint64_t id=0;
    std::atomic<Socket> socket{InvalidSocket};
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
    if(WSAStartup(MAKEWORD(2,2),&data)!=0){
        if(error)*error="WSAStartup failed";
        return false;
    }
#endif
    const Socket server=::socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    if(server==InvalidSocket){
        if(error)*error=socketError("socket");
#ifdef _WIN32
        WSACleanup();
#endif
        return false;
    }
    int reuse=1;
#ifdef _WIN32
    setsockopt(server,SOL_SOCKET,SO_REUSEADDR,
        reinterpret_cast<const char*>(&reuse),sizeof(reuse));
#else
    setsockopt(server,SOL_SOCKET,SO_REUSEADDR,&reuse,sizeof(reuse));
#endif
    sockaddr_in address{};address.sin_family=AF_INET;
    address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    address.sin_port=htons(requestedPort);
    if(::bind(server,reinterpret_cast<sockaddr*>(&address),sizeof(address))!=0||
       ::listen(server,static_cast<int>(MaxClients))!=0){
        if(error)*error=socketError("bind/listen");
        closeSocket(server);
#ifdef _WIN32
        WSACleanup();
#endif
        return false;
    }
#ifdef _WIN32
    int addressLength=sizeof(address);
#else
    socklen_t addressLength=sizeof(address);
#endif
    if(getsockname(server,reinterpret_cast<sockaddr*>(&address),&addressLength)!=0){
        if(error)*error=socketError("getsockname");
        closeSocket(server);
#ifdef _WIN32
        WSACleanup();
#endif
        return false;
    }
    const std::uint16_t boundPort=ntohs(address.sin_port);
    std::string token;
    try{token=makeToken();}
    catch(...){
        if(error)*error="Could not generate runtime bridge authentication token";
        closeSocket(server);
#ifdef _WIN32
        WSACleanup();
#endif
        return false;
    }
    std::ofstream endpoint(endpointFile,std::ios::binary|std::ios::trunc);
    if(!endpoint){
        if(error)*error="Could not create editor bridge endpoint file: "+endpointFile;
        closeSocket(server);
#ifdef _WIN32
        WSACleanup();
#endif
        return false;
    }
    endpoint<<"RePhoGE-Bridge 1\n127.0.0.1\n"<<boundPort<<"\n"<<token<<"\n";
    endpoint.close();
    if(!endpoint){
        std::remove(endpointFile.c_str());
        if(error)*error="Could not finish writing editor bridge endpoint file";
        closeSocket(server);
#ifdef _WIN32
        WSACleanup();
#endif
        return false;
    }
#ifndef _WIN32
    chmod(endpointFile.c_str(),S_IRUSR|S_IWUSR);
#endif
    endpointFile_=endpointFile;
    token_=std::move(token);
    port_=boundPort;
    listenSocket_=storeSocket(server);
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        queue_.clear();
    }
    droppedMessages_.store(0,std::memory_order_relaxed);
    running_.store(true,std::memory_order_release);
    try{
        acceptThread_=std::thread([this]{acceptLoop();});
    }catch(...){
        running_.store(false,std::memory_order_release);
        closeSocket(server);listenSocket_=-1;
        std::remove(endpointFile_.c_str());endpointFile_.clear();
        token_.clear();port_=0;
#ifdef _WIN32
        WSACleanup();
#endif
        if(error)*error="Could not start bridge accept thread";
        return false;
    }
    return true;
}

void LocalEditorBridge::closeClientSocket(const std::shared_ptr<Client>& client)noexcept{
    if(!client)return;
    std::lock_guard<std::mutex> sendLock(client->sendMutex);
    const Socket socket=client->socket.exchange(InvalidSocket,std::memory_order_acq_rel);
    closeSocket(socket);
}

void LocalEditorBridge::stop()noexcept{
    if(!running_.exchange(false,std::memory_order_acq_rel))return;
    // Leave listenSocket_ unchanged until acceptLoop has left; only then may a
    // restart assign a new descriptor to the same bridge object.
    closeSocket(socketOf(listenSocket_));
    {
        std::lock_guard<std::mutex> clientsLock(clientsMutex_);
        for(const auto& client:clients_)closeClientSocket(client);
    }
    if(acceptThread_.joinable())acceptThread_.join();
    for(auto& thread:clientThreads_)if(thread.joinable())thread.join();
    clientThreads_.clear();
    {
        std::lock_guard<std::mutex> finishedLock(finishedThreadsMutex_);
        finishedThreadIds_.clear();
    }
    {
        std::lock_guard<std::mutex> clientsLock(clientsMutex_);
        clients_.clear();
    }
    {
        std::lock_guard<std::mutex> queueLock(queueMutex_);
        queue_.clear();
    }
    listenSocket_=-1;
#ifdef _WIN32
    WSACleanup();
#endif
    if(!endpointFile_.empty())std::remove(endpointFile_.c_str());
    endpointFile_.clear();token_.clear();port_=0;
}

void LocalEditorBridge::reapFinishedThreads(){
    std::vector<std::thread> completed;
    {
        std::lock_guard<std::mutex> lock(finishedThreadsMutex_);
        for(auto it=clientThreads_.begin();it!=clientThreads_.end();){
            if(finishedThreadIds_.erase(it->get_id())!=0){
                completed.push_back(std::move(*it));
                it=clientThreads_.erase(it);
            }else ++it;
        }
    }
    for(auto& thread:completed)if(thread.joinable())thread.join();
}

void LocalEditorBridge::acceptLoop(){
    while(running()){
        reapFinishedThreads();
        sockaddr_in remote{};
#ifdef _WIN32
        int addressLength=sizeof(remote);
#else
        socklen_t addressLength=sizeof(remote);
#endif
        const Socket accepted=::accept(socketOf(listenSocket_),
            reinterpret_cast<sockaddr*>(&remote),&addressLength);
        if(accepted==InvalidSocket){
            if(!running())break;
            continue;
        }
        if(remote.sin_addr.s_addr!=htonl(INADDR_LOOPBACK)||!running()){
            closeSocket(accepted);continue;
        }
        setSocketSendTimeout(accepted);
        auto client=std::make_shared<Client>();
        client->id=nextClientId_.fetch_add(1,std::memory_order_relaxed);
        client->socket.store(accepted,std::memory_order_release);
        {
            std::lock_guard<std::mutex> clientsLock(clientsMutex_);
            if(!running()||clients_.size()>=MaxClients){
                closeClientSocket(client);continue;
            }
            clients_.push_back(client);
        }
        try{
            clientThreads_.emplace_back([this,client]{
                clientLoop(client);
                std::lock_guard<std::mutex> lock(finishedThreadsMutex_);
                finishedThreadIds_.insert(std::this_thread::get_id());
            });
        }catch(...){
            removeClient(client->id);
        }
    }
}

void LocalEditorBridge::clientLoop(const std::shared_ptr<Client>& client){
    json::Value hello;
    const Socket socket=client->socket.load(std::memory_order_acquire);
    if(socket==InvalidSocket||!receiveJson(socket,hello)||!hello.isObject()||
       hello["type"].string()!="auth"||
       !constantTimeEqual(hello["token"].string(),token_)||
       static_cast<std::uint32_t>(hello["protocol"].number())!=ProtocolVersion){
        sendJson(socket,json::Value::Object{
            {"type","auth.result"},{"ok",false},{"error","authentication failed"}});
        removeClient(client->id);return;
    }
    const std::string role=hello["role"].string();
    if(role!="editor"&&role!="widget-host"&&role!="ai"){
        sendJson(socket,json::Value::Object{
            {"type","auth.result"},{"ok",false},{"error","unsupported role"}});
        removeClient(client->id);return;
    }
    client->role=role;
    client->authenticated.store(true,std::memory_order_release);
    sendClient(client,json::Value::Object{
        {"type","auth.result"},{"ok",true},
        {"clientId",static_cast<double>(client->id)},
        {"protocol",static_cast<double>(ProtocolVersion)}});

    while(running()&&client->authenticated.load(std::memory_order_acquire)){
        const Socket liveSocket=client->socket.load(std::memory_order_acquire);
        if(liveSocket==InvalidSocket)break;
        json::Value message;
        if(!receiveJson(liveSocket,message))break;
        if(!message.isObject())continue;
        bool queued=false;
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            if(queue_.size()<MaxQueuedMessages){
                queue_.push_back({client->id,client->role,std::move(message)});
                queued=true;
            }
        }
        if(!queued){
            droppedMessages_.fetch_add(1,std::memory_order_relaxed);
            sendClient(client,json::Value::Object{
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
    if(removed){
        removed->authenticated.store(false,std::memory_order_release);
        closeClientSocket(removed);
    }
}

bool LocalEditorBridge::poll(BridgeMessage& message){
    std::lock_guard<std::mutex> lock(queueMutex_);
    if(queue_.empty())return false;
    message=std::move(queue_.front());queue_.pop_front();return true;
}

std::shared_ptr<LocalEditorBridge::Client>
LocalEditorBridge::findClient(std::uint64_t id)const{
    std::lock_guard<std::mutex> lock(clientsMutex_);
    auto it=std::find_if(clients_.begin(),clients_.end(),
        [id](const auto& client){return client->id==id;});
    return it==clients_.end()?nullptr:*it;
}

bool LocalEditorBridge::sendClient(const std::shared_ptr<Client>& client,
                                   const json::Value& payload){
    if(!client||!client->authenticated.load(std::memory_order_acquire))return false;
    std::lock_guard<std::mutex> sendLock(client->sendMutex);
    const Socket socket=client->socket.load(std::memory_order_acquire);
    return socket!=InvalidSocket&&sendJson(socket,payload);
}

bool LocalEditorBridge::send(std::uint64_t id,const json::Value& payload){
    return sendClient(findClient(id),payload);
}

std::size_t LocalEditorBridge::broadcast(const std::string& role,
                                         const json::Value& payload){
    std::vector<std::shared_ptr<Client>> clients;
    {std::lock_guard<std::mutex> lock(clientsMutex_);clients=clients_;}
    std::size_t sent=0;
    for(const auto& client:clients)
        if(client->role==role&&sendClient(client,payload))++sent;
    return sent;
}

std::size_t LocalEditorBridge::connectedClients()const{
    std::lock_guard<std::mutex> lock(clientsMutex_);return clients_.size();
}
std::size_t LocalEditorBridge::queuedMessages()const{
    std::lock_guard<std::mutex> lock(queueMutex_);return queue_.size();
}

} // namespace rpge::core
