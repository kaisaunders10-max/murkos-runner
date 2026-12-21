// mk_server.cpp
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS   // silence C4996 for the classic CRT file calls
#endif

#include "mk_server.h"

#include <windows.h>
#include <d3dcompiler.h>
#include <sodium.h>
#include <MinHook.h>
#include <nlohmann/json.hpp>

#include <cstring>
#include <random>
#include <array>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

using json = nlohmann::json;
namespace fs = std::filesystem;

namespace mk {

// ===================== wire (de)serialization =====================
namespace {
void putU16(std::vector<uint8_t>& b, uint16_t v){ b.push_back(uint8_t(v)); b.push_back(uint8_t(v>>8)); }
void putU32(std::vector<uint8_t>& b, uint32_t v){ for(int i=0;i<4;++i) b.push_back(uint8_t(v>>(8*i))); }
void putU64(std::vector<uint8_t>& b, uint64_t v){ for(int i=0;i<8;++i) b.push_back(uint8_t(v>>(8*i))); }
void putStr(std::vector<uint8_t>& b, const std::string& s){
    putU16(b, uint16_t(s.size())); b.insert(b.end(), s.begin(), s.end());
}

struct Reader {                              // bounds-checked - parse network data defensively
    const uint8_t* p; size_t n, o = 0;
    bool u16(uint16_t& v){ if(o+2>n) return false; v=uint16_t(p[o] | (p[o+1]<<8)); o+=2; return true; }
    bool u32(uint32_t& v){ if(o+4>n) return false; v=0; for(int i=0;i<4;++i) v|=uint32_t(p[o+i])<<(8*i); o+=4; return true; }
    bool u64(uint64_t& v){ if(o+8>n) return false; v=0; for(int i=0;i<8;++i) v|=uint64_t(p[o+i])<<(8*i); o+=8; return true; }
    bool str(std::string& s){ uint16_t l; if(!u16(l)) return false; if(o+l>n) return false; s.assign((const char*)p+o,l); o+=l; return true; }
    bool byte(uint8_t& v){ if(o+1>n) return false; v=p[o++]; return true; }
};
} // namespace

// ===================== MK_ConfigStore =====================
bool MK_ConfigStore::Init() {
    if (sodium_init() < 0) return false;
    return crypto_aead_aes256gcm_is_available(); // AESNI required; else swap to xchacha20poly1305
}

bool MK_ConfigStore::loadOrCreateKey(const fs::path& keyFile, unsigned char key[32]) {
    // NOTE: a flat keyfile is the portable option; on Windows wrap it with DPAPI
    // (CryptProtectData) so the key is bound to the user profile.
    if (fs::exists(keyFile)) {
        FILE* f = _wfopen(keyFile.c_str(), L"rb"); if(!f) return false;
        bool ok = fread(key, 1, 32, f) == 32; fclose(f); return ok;
    }
    randombytes_buf(key, 32);
    FILE* f = _wfopen(keyFile.c_str(), L"wb"); if(!f) return false;
    bool ok = fwrite(key, 1, 32, f) == 32; fclose(f); return ok;
}

bool MK_ConfigStore::Save(const MK_HostConfig& cfg, const fs::path& file) {
    unsigned char key[32];
    if (!loadOrCreateKey(file.parent_path() / L"server_key.bin", key)) return false;

    unsigned char nonce[crypto_aead_aes256gcm_NPUBBYTES];
    randombytes_buf(nonce, sizeof nonce);

    std::vector<unsigned char> ct(cfg.password.size() + crypto_aead_aes256gcm_ABYTES);
    unsigned long long ctLen = 0;
    crypto_aead_aes256gcm_encrypt(
        ct.data(), &ctLen,
        (const unsigned char*)cfg.password.data(), cfg.password.size(),
        nullptr, 0, nullptr, nonce, key);
    ct.resize(ctLen);
    sodium_memzero(key, sizeof key);

    auto b64 = [](const unsigned char* d, size_t n){
        std::string s(sodium_base64_encoded_len(n, sodium_base64_VARIANT_ORIGINAL), '\0');
        sodium_bin2base64(s.data(), s.size(), d, n, sodium_base64_VARIANT_ORIGINAL);
        if(!s.empty() && s.back()=='\0') s.pop_back();
        return s;
    };

    json j = {
        {"port", cfg.port}, {"maxPlayers", cfg.maxPlayers},
        {"map", cfg.mapName}, {"name", cfg.serverName},
        {"pw_nonce", b64(nonce, sizeof nonce)},
        {"pw_cipher", b64(ct.data(), ct.size())}
    };
    FILE* f = _wfopen(file.c_str(), L"wb"); if(!f) return false;
    auto s = j.dump(2); fwrite(s.data(), 1, s.size(), f); fclose(f);
    return true;
}

bool MK_ConfigStore::Load(MK_HostConfig& cfg, const fs::path& file) {
    FILE* f = _wfopen(file.c_str(), L"rb"); if(!f) return false;
    std::string buf; fseek(f,0,SEEK_END); buf.resize(ftell(f)); fseek(f,0,SEEK_SET);
    fread(buf.data(),1,buf.size(),f); fclose(f);

    json j = json::parse(buf, nullptr, false);
    if (j.is_discarded()) return false;

    cfg.port = static_cast<uint16_t>(j.value("port", 30120));
    cfg.maxPlayers = j.value("maxPlayers", 32u);
    cfg.mapName = j.value("map", "default");
    cfg.serverName = j.value("name", "MK Server");

    unsigned char key[32];
    if (!loadOrCreateKey(file.parent_path() / L"server_key.bin", key)) return false;

    auto unb64 = [](const std::string& s){
        std::vector<unsigned char> out(s.size());
        size_t n = 0;
        sodium_base642bin(out.data(), out.size(), s.data(), s.size(),
                          nullptr, &n, nullptr, sodium_base64_VARIANT_ORIGINAL);
        out.resize(n); return out;
    };
    auto nonce = unb64(j.value("pw_nonce", ""));
    auto ct    = unb64(j.value("pw_cipher", ""));
    if (nonce.size() != crypto_aead_aes256gcm_NPUBBYTES) { sodium_memzero(key,32); return false; }

    std::vector<unsigned char> pt(ct.size());
    unsigned long long ptLen = 0;
    int rc = crypto_aead_aes256gcm_decrypt(
        pt.data(), &ptLen, nullptr,
        ct.data(), ct.size(), nullptr, 0, nonce.data(), key);
    sodium_memzero(key, sizeof key);
    if (rc != 0) return false;                       // auth failure / tamper
    cfg.password.assign((char*)pt.data(), ptLen);
    sodium_memzero(pt.data(), pt.size());
    return true;
}

// ===================== MK_MasterClient =====================
MK_MasterClient::MK_MasterClient() {
    WSADATA w; WSAStartup(MAKEWORD(2,2), &w);
    std::random_device rd; localId_ = (uint64_t(rd()) << 32) | rd();
}
MK_MasterClient::~MK_MasterClient() { Close(); WSACleanup(); }

bool MK_MasterClient::Connect(const std::string& host, uint16_t port) {
    sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock_ == INVALID_SOCKET) return false;
    DWORD to = 200; setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO, (char*)&to, sizeof to);

    master_.sin_family = AF_INET;
    master_.sin_port = htons(port);
    if (inet_pton(AF_INET, host.c_str(), &master_.sin_addr) != 1) { Close(); return false; }

    recvThread_ = std::jthread([this](std::stop_token st){ recvLoop(st); });
    return true;
}

void MK_MasterClient::Close() {
    beatThread_.request_stop();
    recvThread_.request_stop();
    if (sock_ != INVALID_SOCKET) { closesocket(sock_); sock_ = INVALID_SOCKET; }
}

bool MK_MasterClient::sendPacket(MK_MsgType t, uint32_t reqId, const std::vector<uint8_t>& payload) {
    MK_PacketHeader h{ MK_MAGIC, MK_PROTO_VER, uint16_t(t), reqId, uint32_t(payload.size()) };
    std::vector<uint8_t> dg(sizeof h + payload.size());
    std::memcpy(dg.data(), &h, sizeof h);
    if (!payload.empty()) std::memcpy(dg.data()+sizeof h, payload.data(), payload.size());
    return sendto(sock_, (const char*)dg.data(), (int)dg.size(), 0,
                  (sockaddr*)&master_, sizeof master_) == (int)dg.size();
}

bool MK_MasterClient::RegisterWithMaster(const MK_HostConfig& cfg) {
    lastCfg_ = cfg;
    std::vector<uint8_t> p;
    putU64(p, localId_);
    putStr(p, cfg.serverName);
    putU16(p, cfg.port);
    putU32(p, cfg.maxPlayers);
    putStr(p, cfg.mapName);
    p.push_back(cfg.password.empty() ? 0 : 1);
    return sendPacket(MK_MsgType::Register, 0, p);
}

bool MK_MasterClient::Heartbeat() {
    std::vector<uint8_t> p;
    putU64(p, localId_);
    putU32(p, players_.load());
    return sendPacket(MK_MsgType::Heartbeat, 0, p);
}

void MK_MasterClient::StartHeartbeat(std::chrono::seconds interval) {
    beatThread_ = std::jthread([this, interval](std::stop_token st){
        while (!st.stop_requested()) {
            Heartbeat();
            for (auto end = std::chrono::steady_clock::now()+interval;
                 !st.stop_requested() && std::chrono::steady_clock::now() < end;)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    });
}

MK_Task MK_MasterClient::QueryServerList(std::function<void(std::vector<MK_ServerEntry>)> onDone) {
    uint32_t id = nextReq_++;
    auto results = co_await MK_QueryAwaitable{ this, id };
    if (onDone) onDone(std::move(results));
    co_return;
}

void MK_QueryAwaitable::await_suspend(std::coroutine_handle<> h) noexcept {
    {
        std::scoped_lock lk(self->pendMtx_);
        auto& p = self->pending_[reqId];
        p.h = h;
        p.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    }
    self->sendPacket(MK_MsgType::Query, reqId, {});
}
std::vector<MK_ServerEntry> MK_QueryAwaitable::await_resume() noexcept {
    std::scoped_lock lk(self->pendMtx_);
    std::vector<MK_ServerEntry> out;
    if (auto it = self->pending_.find(reqId); it != self->pending_.end()) {
        out = std::move(it->second.result);
        self->pending_.erase(it);
    }
    return out;
}

void MK_MasterClient::recvLoop(std::stop_token st) {
    std::array<uint8_t, 64*1024> buf;
    while (!st.stop_requested()) {
        sockaddr_in from{}; int fl = sizeof from;
        int n = recvfrom(sock_, (char*)buf.data(), (int)buf.size(), 0, (sockaddr*)&from, &fl);

        if (n >= (int)sizeof(MK_PacketHeader)) {
            MK_PacketHeader h; std::memcpy(&h, buf.data(), sizeof h);
            if (h.magic == MK_MAGIC && h.version == MK_PROTO_VER &&
                MK_MsgType(h.type) == MK_MsgType::QueryResponse &&
                sizeof h + h.payloadLen <= size_t(n)) {

                Reader r{ buf.data()+sizeof h, h.payloadLen };
                uint32_t count = 0; r.u32(count);
                std::vector<MK_ServerEntry> list;
                for (uint32_t i = 0; i < count; ++i) {
                    MK_ServerEntry e; uint16_t port; uint8_t pw;
                    if (!(r.u64(e.id) && r.str(e.name) && r.str(e.host) && r.u16(port) &&
                          r.u32(e.players) && r.u32(e.maxPlayers) && r.str(e.map) && r.byte(pw)))
                        break;
                    e.port = port; e.hasPassword = pw != 0;
                    e.lastSeen = std::chrono::steady_clock::now();
                    list.push_back(std::move(e));
                }
                std::coroutine_handle<> resume{};
                {
                    std::scoped_lock lk(pendMtx_);
                    if (auto it = pending_.find(h.reqId); it != pending_.end() && it->second.h) {
                        it->second.result = std::move(list);
                        resume = it->second.h; it->second.h = {};   // prevent double-resume
                    }
                }
                if (resume) resume.resume();
            }
        }

        // timeout sweep - resume stale queries with an empty result
        std::vector<std::coroutine_handle<>> dead;
        {
            auto now = std::chrono::steady_clock::now();
            std::scoped_lock lk(pendMtx_);
            for (auto& [id, p] : pending_)
                if (p.h && now > p.deadline) { dead.push_back(p.h); p.h = {}; }
        }
        for (auto h : dead) h.resume();
    }
}

// ===================== MK_Overlay =====================
namespace {
using PresentFn = HRESULT (STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
PresentFn g_origPresent = nullptr;

HRESULT STDMETHODCALLTYPE HookedPresent(IDXGISwapChain* sc, UINT si, UINT flags) {
    MK_Overlay::Get().OnPresent(sc);
    return g_origPresent(sc, si, flags);
}

const char* kHLSL = R"(
struct VIn  { float2 p : POSITION; float4 c : COLOR; };
struct VOut { float4 p : SV_POSITION; float4 c : COLOR; };
cbuffer CB : register(b0) { float2 vp; };          // viewport px
VOut VSMain(VIn i){ VOut o;
    float2 ndc = float2(i.p.x/vp.x*2-1, 1-i.p.y/vp.y*2);
    o.p = float4(ndc,0,1); o.c = i.c; return o; }
float4 PSMain(VOut i) : SV_TARGET { return i.c; }
)";

ID3D11Buffer* g_cb = nullptr;
} // namespace

MK_Overlay& MK_Overlay::Get() { static MK_Overlay s; return s; }

bool MK_Overlay::Install() {
    if (MH_Initialize() != MH_OK) return false;

    // Spin a throwaway device+swapchain to read Present from the vtable.
    WNDCLASSEXW wc{ sizeof wc }; wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"mk_probe";
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0,0,16,16,
                              nullptr,nullptr,wc.hInstance,nullptr);

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1; sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    IDXGISwapChain* sc = nullptr; ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        &fl, 1, D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx);
    if (FAILED(hr)) { DestroyWindow(hwnd); UnregisterClassW(wc.lpszClassName, wc.hInstance); return false; }

    void** vtbl = *reinterpret_cast<void***>(sc);     // IDXGISwapChain vtable; [8] = Present
    MH_CreateHook(vtbl[8], &HookedPresent, reinterpret_cast<void**>(&g_origPresent));
    MH_EnableHook(vtbl[8]);

    sc->Release(); ctx->Release(); dev->Release();
    DestroyWindow(hwnd); UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return true;
}

void MK_Overlay::Remove() { MH_DisableHook(MH_ALL_HOOKS); MH_Uninitialize(); }

void MK_Overlay::initPipeline(IDXGISwapChain* sc) {
    sc->GetDevice(__uuidof(ID3D11Device), (void**)&dev_);
    dev_->GetImmediateContext(&ctx_);

    ID3D11Texture2D* bb = nullptr;
    sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb);
    dev_->CreateRenderTargetView(bb, nullptr, &rtv_);
    D3D11_TEXTURE2D_DESC td{}; bb->GetDesc(&td); vpW_ = td.Width; vpH_ = td.Height;
    bb->Release();

    ID3DBlob *vsb=nullptr, *psb=nullptr, *err=nullptr;
    D3DCompile(kHLSL, strlen(kHLSL), nullptr,nullptr,nullptr, "VSMain","vs_5_0",0,0,&vsb,&err);
    D3DCompile(kHLSL, strlen(kHLSL), nullptr,nullptr,nullptr, "PSMain","ps_5_0",0,0,&psb,&err);
    dev_->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs_);
    dev_->CreatePixelShader (psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps_);

    D3D11_INPUT_ELEMENT_DESC le[] = {
        {"POSITION",0,DXGI_FORMAT_R32G32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0},
        {"COLOR",0,DXGI_FORMAT_R8G8B8A8_UNORM,0,8,D3D11_INPUT_PER_VERTEX_DATA,0},
    };
    dev_->CreateInputLayout(le, 2, vsb->GetBufferPointer(), vsb->GetBufferSize(), &il_);
    vsb->Release(); psb->Release();

    D3D11_BUFFER_DESC vbd{}; vbd.ByteWidth = sizeof(Vtx)*6*512;
    vbd.Usage=D3D11_USAGE_DYNAMIC; vbd.BindFlags=D3D11_BIND_VERTEX_BUFFER;
    vbd.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE; dev_->CreateBuffer(&vbd,nullptr,&vb_);

    float cb[4] = { (float)vpW_, (float)vpH_, 0, 0 };
    D3D11_BUFFER_DESC cbd{}; cbd.ByteWidth=sizeof cb; cbd.Usage=D3D11_USAGE_DEFAULT;
    cbd.BindFlags=D3D11_BIND_CONSTANT_BUFFER; D3D11_SUBRESOURCE_DATA cd{cb};
    dev_->CreateBuffer(&cbd,&cd,&g_cb);

    D3D11_BLEND_DESC bd{}; bd.RenderTarget[0].BlendEnable=TRUE;
    bd.RenderTarget[0].SrcBlend=D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend=D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp=D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha=D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha=D3D11_BLEND_ZERO;
    bd.RenderTarget[0].BlendOpAlpha=D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_ALL;
    dev_->CreateBlendState(&bd,&blend_);
    initialized_ = true;
}

void MK_Overlay::pushQuad(float x,float y,float w,float h,uint32_t c){
    verts_.push_back({x,   y,   c}); verts_.push_back({x+w, y,   c}); verts_.push_back({x, y+h, c});
    verts_.push_back({x+w, y,   c}); verts_.push_back({x+w, y+h, c}); verts_.push_back({x, y+h, c});
}

void MK_Overlay::flush(){
    if (verts_.empty()) return;
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ctx_->Map(vb_,0,D3D11_MAP_WRITE_DISCARD,0,&m))) {
        size_t cnt = std::min<size_t>(verts_.size(), 6*512);
        std::memcpy(m.pData, verts_.data(), cnt*sizeof(Vtx));
        ctx_->Unmap(vb_,0);
        UINT stride=sizeof(Vtx), off=0;
        ctx_->OMSetRenderTargets(1,&rtv_,nullptr);
        float bf[4]={0,0,0,0}; ctx_->OMSetBlendState(blend_,bf,0xffffffff);
        ctx_->IASetInputLayout(il_);
        ctx_->IASetVertexBuffers(0,1,&vb_,&stride,&off);
        ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx_->VSSetShader(vs_,nullptr,0); ctx_->VSSetConstantBuffers(0,1,&g_cb);
        ctx_->PSSetShader(ps_,nullptr,0);
        D3D11_VIEWPORT vp{0,0,(float)vpW_,(float)vpH_,0,1}; ctx_->RSSetViewports(1,&vp);
        ctx_->Draw((UINT)cnt,0);
    }
    verts_.clear();
}

void MK_Overlay::drawServerList(){
    // panel + one row rect per entry. [text] layer a bitmap-font atlas over these rects,
    // or drop in ImGui-DX11 here (renders in-swapchain, no Win32 controls).
    pushQuad(80,80,760,520, 0xC0141414);
    pushQuad(80,80,760,40,  0xFF2A2A2A);          // header
    std::scoped_lock lk(listMtx_);
    float y = 132;
    for (size_t i=0; i<list_.size() && y<560; ++i, y+=36) {
        pushQuad(90, y, 740, 30, (i&1)?0xFF1E1E1E:0xFF242424);
        if (list_[i].hasPassword) pushQuad(800,y+8,14,14, 0xFFCFA030); // lock marker
    }
}

void MK_Overlay::drawCreateTab(){
    pushQuad(80,80,760,520, 0xC0141414);
    const char* fields[] = {"Port","Max Players","Map","Password"};
    float y = 140;
    for (int i=0;i<4;++i, y+=70) {
        pushQuad(110, y, 300, 40, 0xFF202020);     // label slot
        pushQuad(430, y, 320, 40, 0xFF2C2C2C);     // input box -> bind to draft_ fields
    }
    pushQuad(430, y, 150, 44, 0xFF2E7D32);         // "Create" button
    // [input] route keystrokes via a WndProc detour into draft_.{port,maxPlayers,mapName,password};
    // on Create: MK_ConfigStore::Save(draft_, "server_config.json") then RegisterWithMaster(draft_).
}

void MK_Overlay::OnPresent(IDXGISwapChain* sc){
    if (!initialized_) initPipeline(sc);
    if (GetAsyncKeyState(VK_INSERT) & 1) ToggleVisible();   // crude toggle; replace w/ your bind
    if (!visible_.load()) return;
    (activeTab_==0) ? drawServerList() : drawCreateTab();
    flush();
}

void MK_Overlay::SetServerList(std::vector<MK_ServerEntry> l){
    std::scoped_lock lk(listMtx_); list_ = std::move(l);
}

} // namespace mk

// ===================== DLL entry =====================
static void BootstrapThread() {
    mk::MK_ConfigStore::Init();
    mk::MK_Overlay::Get().Install();
    // Net client lifecycle (Connect / RegisterWithMaster / StartHeartbeat / QueryServerList)
    // is owned by the host mod - wire it to the overlay's Create/Browse actions.
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(h);
        std::thread(BootstrapThread).detach();   // never block the loader lock
    }
    return TRUE;
}
