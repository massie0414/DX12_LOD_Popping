#pragma once
// =====================================================================================
//  LOD ポッピング デモの本体: D3D12 の初期化、更新、描画、入力、HUD
// =====================================================================================

#include "D3DUtil.h"
#include "HudCanvas.h"
#include "LodMesh.h"
#include "LodSelector.h"

#include <DirectXMath.h>
#include <deque>
#include <string>
#include <vector>

enum class Motion
{
    Auto,   // 注目物体へ近づいたり離れたりする
    Jitter, // LOD1 と LOD2 の境界で小刻みに揺れる
    Free,   // キーとマウスで操作
    Fixed,  // --dist で指定した距離に固定
};

struct Options
{
    int width = 1600;
    int height = 900;
    bool sizeSpecified = false; // --size で指定された
    LodMethod method = LodMethod::GeoMorph;    // 右側 (比較しないときは全体)
    LodMethod leftMethod = LodMethod::Popping; // 左側
    bool split = true;
    bool crowd = true;
    Motion motion = Motion::Auto;
    float fixedDistance = 0.0f; // Motion::Fixed の距離 (LOD 判定用の距離)
    LodSettings lod;
    bool lodColor = false;
    bool wireframe = false;
    bool flash = false;
    bool hud = true;
    bool warp = false;
    std::wstring capturePath; // 空でなければ captureFrame 枚目を保存して終了
    int captureFrame = 60;
    std::wstring debugLogPath;
};

class App
{
public:
    explicit App(const Options& options);
    ~App();

    void Initialize(HWND hwnd);
    void Tick(); // 1 フレーム分の更新と描画
    void OnResize(int width, int height);
    void OnKeyDown(WPARAM key);
    void OnMouseDrag(int dx, int dy);
    bool ShouldQuit() const { return m_quit; }

private:
    static constexpr UINT kFrameCount = 2;
    static constexpr UINT kMaxInstances = 4096;
    static constexpr UINT kSampleCount = 4;
    static constexpr DXGI_FORMAT kColorFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    static constexpr DXGI_FORMAT kDepthFormat = DXGI_FORMAT_D32_FLOAT;

    struct Object
    {
        DirectX::XMFLOAT3 position; // 根元
        float scale;
        float yaw;
        DirectX::XMFLOAT3 tint;
        int shape;

        DirectX::XMVECTOR Center() const
        {
            return DirectX::XMVectorSet(position.x, position.y + kTreeCenterHeight * scale, position.z, 0.0f);
        }
    };

    // ---- HLSL (Common.hlsli / HudPS.hlsl) と同じ並びにする ----
    struct ViewConstants
    {
        DirectX::XMFLOAT4X4 viewProj;
        DirectX::XMFLOAT4X4 invViewProj;
        DirectX::XMFLOAT3 cameraPos;
        float showLodColor;
        DirectX::XMFLOAT3 sunDir;
        float fogDensity;
    };
    struct InstanceData
    {
        DirectX::XMFLOAT3 position;
        float scale;
        float yaw;
        float morph;
        float fade;
        float fadeMode;
        DirectX::XMFLOAT3 tint;
        float flash;
        DirectX::XMFLOAT3 lodColor;
        uint32_t shape;
    };
    static_assert(sizeof(InstanceData) == 64);
    struct HudConstants
    {
        DirectX::XMFLOAT4 panels[4];
        uint32_t panelCount;
        float uiScale;
        float splitX;
    };

    struct Batch
    {
        MeshRange mesh;
        UINT firstInstance;
        UINT instanceCount;
    };

    // 画面 1 つ分 (比較表示では左右に 1 つずつ)
    struct View
    {
        std::vector<LodState> states;
        std::vector<Batch> batches;
        std::deque<std::pair<double, int>> popHistory; // (時刻, ポップした数)
        uint64_t triangles = 0;
        int lodCounts[kLodCount] = {};
        LodResult focus; // 注目物体の LOD
        int PopsPerSecond() const;
    };

    struct Frame
    {
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12Resource> instanceBuffer;
        ComPtr<ID3D12Resource> constantBuffer;
        ComPtr<ID3D12Resource> hudUpload;
        InstanceData* instances = nullptr;
        uint8_t* constants = nullptr;
        uint8_t* hudPixels = nullptr;
        UINT64 fenceValue = 0;
    };

    // 初期化
    void CreateDevice();
    void CreatePipelines();
    void CreateMeshBuffers();
    void CreateSizeDependentResources();
    ComPtr<ID3D12Resource> CreateBuffer(UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state);
    ComPtr<ID3D12PipelineState> CreatePipeline(const D3D12_SHADER_BYTECODE& vs, const D3D12_SHADER_BYTECODE& ps,
                                               bool meshInput, bool depth, bool wireframe, D3D12_CULL_MODE cull,
                                               bool hudBlend);

    // シーンと更新
    void BuildScene();
    void ResetLodStates();
    void Update(float dt);
    void PlaceCameraAtFocusDistance(float lodDistance);
    float FocusLodDistance() const;
    LodMethod ViewMethod(int view) const { return (m_opt.split && view == 0) ? m_opt.leftMethod : m_opt.method; }
    int ViewCount() const { return m_opt.split ? 2 : 1; }
    void SwitchToFreeCamera();

    // 描画
    void Render();
    DirectX::XMMATRIX ViewProjection() const;
    void PrepareView(int view, Frame& frame, UINT& instanceCursor, float dt);
    void DrawView(int view, Frame& frame);
    void BuildHud(HudConstants& constants);
    void DrawLodBar(int x, int y, int width, int height);
    void SaveBackBuffer(ID3D12Resource* readback, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint,
                        const std::wstring& path);
    void WaitForGpu();
    void WriteDebugLog();

    Options m_opt;
    HWND m_hwnd = nullptr;
    int m_width = 0;
    int m_height = 0;
    bool m_quit = false;
    bool m_paused = false;
    bool m_screenshotRequested = false;
    int m_frameNumber = 0;
    LARGE_INTEGER m_lastTick = {};
    LARGE_INTEGER m_tickFrequency = {};
    double m_time = 0.0;
    float m_fps = 60.0f;
    float m_dt = 0.0f;

    // カメラ
    DirectX::XMFLOAT3 m_cameraPos = { 0, 2, -20 };
    float m_cameraYaw = 0.0f;
    float m_cameraPitch = 0.0f;
    float m_motionPhase = 0.0f;
    float m_speed = 1.0f;

    std::vector<Object> m_objects; // 先頭が注目する木
    View m_views[2];

    // D3D12
    ComPtr<IDXGIFactory6> m_factory;
    ComPtr<ID3D12Device> m_device;
    ComPtr<ID3D12CommandQueue> m_queue;
    ComPtr<IDXGISwapChain3> m_swapChain;
    ComPtr<ID3D12GraphicsCommandList> m_commandList;
    ComPtr<ID3D12Fence> m_fence;
    HANDLE m_fenceEvent = nullptr;
    UINT64 m_fenceValue = 0;
    Frame m_frames[kFrameCount];

    ComPtr<ID3D12DescriptorHeap> m_rtvHeap; // [0..1] = バックバッファ, [2] = MSAA カラー
    ComPtr<ID3D12DescriptorHeap> m_dsvHeap;
    ComPtr<ID3D12DescriptorHeap> m_srvHeap; // [0] = HUD
    UINT m_rtvSize = 0;
    GpuResource m_backBuffers[kFrameCount];
    GpuResource m_msaaColor;
    GpuResource m_depth;
    GpuResource m_hudTexture;
    HudCanvas m_hud;
    UINT m_hudRowPitch = 0;

    ComPtr<ID3D12RootSignature> m_rootSignature;
    ComPtr<ID3D12PipelineState> m_skyPso, m_groundPso, m_shadowPso, m_objectPso, m_wirePso, m_hudPso;

    LodMeshes m_meshes;
    ComPtr<ID3D12Resource> m_vertexBuffer;
    ComPtr<ID3D12Resource> m_indexBuffer;
    D3D12_VERTEX_BUFFER_VIEW m_vbv = {};
    D3D12_INDEX_BUFFER_VIEW m_ibv = {};
};
