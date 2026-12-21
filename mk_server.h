#pragma once
// mk_server.h — master-server client + DX11 in-swapchain overlay.
// C++20 / Windows. Deps: libsodium, nlohmann/json, MinHook.

#include <cstdint>
#include <string>
#include <vector>
#include <unordered_map>
#include <mutex>
#include <atomic>
#include <thread>
#include <stop_token>
#include <coroutine>
#include <functional>
#include <filesystem>
#include <chrono>
#include <new>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <d3d11.h>
#include <dxgi.h>

namespace mk {

// ---------------- protocol ----------------
inline constexpr uint32_t MK_MAGIC     = 0x4D4B4E53; // 'MKNS' — distinguishes our datagrams
inline constexpr uint16_t MK_PROTO_VER = 1;

enum class MK_MsgType : uint16_t {
    Register = 1, Heartbeat = 2, Query = 3, QueryResponse = 4, Deregister = 5
};

#pragma pack(push, 1)
struct MK_PacketHeader {
    uint32_t magic;       // MK_MAGIC
    uint16_t version;     // MK_PROTO_VER
    uint16_t type;        // MK_MsgType
    uint32_t reqId;       // correlates Query -> QueryResponse
    uint32_t payloadLen;  // bytes following the header
};
#pragma pack(pop)

struct MK_ServerEntry {
    uint64_t    id = 0;
    std::string name;
    std::string host;
    uint16_t    port = 0;
    uint32_t    players = 0;
    uint32_t    maxPlayers = 0;
    std::string map;
    bool        hasPassword = false;
    std::chrono::steady_clock::time_point lastSeen{};
};

struct MK_HostConfig {
    uint16_t    port       = 30120;
    uint32_t    maxPlayers = 32;
    std::string mapName    = "default";
    std::string password;              // plaintext only in memory; encrypted at rest
    std::string serverName = "MK Server";
};

// ------------- fixed-block pool (entry churn) -------------
template <typename T>
class MK_PoolAllocator {
public:
    explicit MK_PoolAllocator(std::size_t capacity) : slots_(capacity) {
        for (std::size_t i = capacity; i-- > 0;) { slots_[i].next = free_; free_ = &slots_[i]; }
    }
    template <typename... A> T* alloc(A&&... a) {
        std::scoped_lock lk(mtx_);
        if (!free_) return nullptr;                       // exhausted — caller falls back
        Node* n = free_; free_ = n->next;
        return new (n->storage) T(std::forward<A>(a)...);
    }
    void free(T* p) {
        if (!p) return;
        p->~T();
        std::scoped_lock lk(mtx_);
        Node* n = reinterpret_cast<Node*>(p);
        n->next = free_; free_ = n;
    }
private:
    union Node { Node* next; alignas(T) unsigned char storage[sizeof(T)]; };
    std::vector<Node> slots_;
    Node* free_ = nullptr;
    std::mutex mtx_;
};

// ------------- encrypted config (AES-256-GCM / libsodium) -------------
class MK_ConfigStore {
public:
    static bool Init();  // sodium_init + AES-GCM hw availability check
    bool Save(const MK_HostConfig& cfg, const std::filesystem::path& file);
    bool Load(MK_HostConfig& cfg, const std::filesystem::path& file);
private:
    bool loadOrCreateKey(const std::filesystem::path& keyFile, unsigned char key[32]);
};

// ------------- master-server client -------------
class MK_MasterClient;

struct MK_QueryAwaitable {
    MK_MasterClient* self;
    uint32_t reqId;
    bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<> h) noexcept;
    std::vector<MK_ServerEntry> await_resume() noexcept;
};

struct MK_Task {                               // fire-and-forget async op
    struct promise_type {
        MK_Task get_return_object() noexcept { return {}; }
        std::suspend_never initial_suspend() noexcept { return {}; }
        std::suspend_never final_suspend()   noexcept { return {}; }
        void return_void() noexcept {}
        void unhandled_exception() { std::terminate(); }
    };
};

class MK_MasterClient {
public:
    MK_MasterClient();
    ~MK_MasterClient();

    bool Connect(const std::string& masterHost, uint16_t masterPort);
    void Close();

    bool RegisterWithMaster(const MK_HostConfig& cfg);
    bool Heartbeat();                                   // single beat
    void StartHeartbeat(std::chrono::seconds interval); // background jthread
    void SetPlayerCount(uint32_t n) { players_.store(n); }

    // completion runs on the recv thread — marshal to your render thread.
    MK_Task QueryServerList(std::function<void(std::vector<MK_ServerEntry>)> onDone);

private:
    friend struct MK_QueryAwaitable;
    void recvLoop(std::stop_token st);
    bool sendPacket(MK_MsgType t, uint32_t reqId, const std::vector<uint8_t>& payload);

    SOCKET        sock_ = INVALID_SOCKET;
    sockaddr_in   master_{};
    uint64_t      localId_ = 0;
    std::atomic<uint32_t> players_{0};
    std::atomic<uint32_t> nextReq_{1};
    MK_HostConfig lastCfg_;

    std::jthread  recvThread_;
    std::jthread  beatThread_;

    struct Pending {
        std::coroutine_handle<> h{};
        std::vector<MK_ServerEntry> result;
        std::chrono::steady_clock::time_point deadline;
    };
    std::mutex pendMtx_;
    std::unordered_map<uint32_t, Pending> pending_;
};

// ------------- DX11 in-swapchain overlay -------------
class MK_Overlay {
public:
    static MK_Overlay& Get();
    bool Install();   // vtable-hook IDXGISwapChain::Present via MinHook
    void Remove();

    void OnPresent(IDXGISwapChain* sc);               // called from the hook
    void SetServerList(std::vector<MK_ServerEntry> l);
    void ToggleVisible() { visible_ = !visible_; }

private:
    void initPipeline(IDXGISwapChain* sc);
    void pushQuad(float x, float y, float w, float h, uint32_t rgba);
    void flush();
    void drawServerList();
    void drawCreateTab();

    ID3D11Device*           dev_ = nullptr;
    ID3D11DeviceContext*    ctx_ = nullptr;
    ID3D11RenderTargetView* rtv_ = nullptr;
    ID3D11VertexShader*     vs_  = nullptr;
    ID3D11PixelShader*      ps_  = nullptr;
    ID3D11InputLayout*      il_  = nullptr;
    ID3D11Buffer*           vb_  = nullptr;
    ID3D11BlendState*       blend_ = nullptr;
    UINT vpW_ = 0, vpH_ = 0;

    struct Vtx { float x, y; uint32_t c; };
    std::vector<Vtx> verts_;

    std::mutex listMtx_;
    std::vector<MK_ServerEntry> list_;
    MK_HostConfig draft_;            // create-server tab working state
    bool initialized_ = false;
    std::atomic<bool> visible_{true};
    int activeTab_ = 0;              // 0 = browse, 1 = create
};

} // namespace mk
