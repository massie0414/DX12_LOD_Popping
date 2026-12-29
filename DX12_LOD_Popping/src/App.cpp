#include "App.h"

#include "Screenshot.h"

// ビルド時に FXC が生成するシェーダーのバイトコード
#include "GroundPS.h"
#include "GroundVS.h"
#include "HudPS.h"
#include "HudVS.h"
#include "ObjectPS.h"
#include "ObjectVS.h"
#include "ShadowPS.h"
#include "SkyPS.h"
#include "SkyVS.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <random>

using namespace DirectX;

namespace
{
constexpr float kFovY = XMConvertToRadians(45.0f);
constexpr float kNearZ = 0.1f;
constexpr float kFarZ = 600.0f;
constexpr float kNearestDistance = 6.5f; // 自動カメラが注目する木に近づく / 離れる範囲 (m)
constexpr float kFarthestDistance = 66.0f;
constexpr float kAutoPeriod = 26.0f; // 自動カメラが 1 往復する秒数
constexpr float kFlashSeconds = 0.4f;
constexpr UINT kConstantSlot = 256; // 定数バッファの 1 スロット (ビュー 2 つ + HUD)

// ルートパラメーターの番号
enum RootSlot : UINT
{
    kRootDraw,
    kRootConstants,
    kRootInstances,
    kRootHudTexture,
    kRootCount
};
enum DrawFlags : UINT
{
    kDrawNormal = 0,
    kDrawShadow = 1,
    kDrawWireframe = 2
};

const XMFLOAT3 kLodColors[kLodCount] = {
    { 0.85f, 0.10f, 0.10f }, { 0.90f, 0.45f, 0.05f }, { 0.80f, 0.75f, 0.08f }, { 0.12f, 0.65f, 0.20f }, { 0.12f, 0.35f, 0.90f }
};
const COLORREF kLodUiColors[kLodCount] = { RGB(255, 105, 105), RGB(255, 170, 80), RGB(240, 225, 90), RGB(110, 220, 130),
                                           RGB(115, 170, 255) };

constexpr COLORREF kTextColor = RGB(235, 238, 242);
constexpr COLORREF kDimColor = RGB(165, 175, 188);
constexpr COLORREF kAccentColor = RGB(255, 205, 90);

const wchar_t* const kMethodNames[kLodMethodCount] = { L"1. ポッピング (対策なし)", L"2. ヒステリシス", L"3. ディザ クロスフェード",
                                                       L"4. ジオモーフィング" };
const wchar_t* const kMethodNotes[kLodMethodCount] = {
    L"境界を越えた瞬間にメッシュを差し替える", L"境界に ±8% の遊びを持たせ、往復切り替えだけを防ぐ",
    L"2 つの LOD を画素単位で混ぜながら入れ替える", L"頂点を動かし、粗い LOD の形にしてから差し替える"
};

template <typename... Args>
std::wstring Format(const wchar_t* format, Args... args)
{
    wchar_t buffer[256];
    swprintf_s(buffer, format, args...);
    return buffer;
}

std::wstring WithCommas(uint64_t value)
{
    std::wstring s = std::to_wstring(value);
    for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3)
    {
        s.insert(static_cast<size_t>(i), 1, L',');
    }
    return s;
}

D3D12_CPU_DESCRIPTOR_HANDLE CpuHandle(ID3D12DescriptorHeap* heap, UINT index, UINT size)
{
    D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += static_cast<SIZE_T>(index) * size;
    return h;
}

float Lerp(float a, float b, float t)
{
    return a + (b - a) * t;
}
} // namespace

int App::View::PopsPerSecond() const
{
    int total = 0;
    for (const auto& entry : popHistory)
    {
        total += entry.second;
    }
    return total;
}

App::App(const Options& options) : m_opt(options)
{
}

App::~App()
{
    if (m_queue && m_fence && m_fenceEvent)
    {
        try
        {
            WaitForGpu();
        }
        catch (const std::exception&)
        {
            // デバイスが失われている場合など。終了処理なので無視する
        }
    }
    if (m_fenceEvent)
    {
        CloseHandle(m_fenceEvent);
    }
}

// =====================================================================================
//  初期化
// =====================================================================================
void App::Initialize(HWND hwnd)
{
    m_hwnd = hwnd;
    RECT rc = {};
    GetClientRect(hwnd, &rc);
    m_width = std::max<int>(1, rc.right);
    m_height = std::max<int>(1, rc.bottom);

    CreateDevice();
    CreatePipelines();
    CreateMeshBuffers();
    CreateSizeDependentResources();
    BuildScene();

    QueryPerformanceFrequency(&m_tickFrequency);
    QueryPerformanceCounter(&m_lastTick);
}

void App::CreateDevice()
{
    UINT factoryFlags = 0;
#ifdef _DEBUG
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
    {
        debug->EnableDebugLayer();
        factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
    }
#endif
    if (FAILED(CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&m_factory))))
    {
        ThrowIfFailed(CreateDXGIFactory2(0, IID_PPV_ARGS(&m_factory)));
    }

    // 高性能な GPU から順に試し、見つからなければ WARP (ソフトウェア描画) を使う
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; !m_opt.warp && !m_device &&
                     SUCCEEDED(m_factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                                     IID_PPV_ARGS(&adapter)));
         ++i)
    {
        DXGI_ADAPTER_DESC1 desc = {};
        adapter->GetDesc1(&desc);
        if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
        {
            D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device));
        }
    }
    if (!m_device)
    {
        ThrowIfFailed(m_factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
        ThrowIfFailed(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device)));
    }

    D3D12_COMMAND_QUEUE_DESC queueDesc = {};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ThrowIfFailed(m_device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&m_queue)));

    DXGI_SWAP_CHAIN_DESC1 sc = {};
    sc.Width = static_cast<UINT>(m_width);
    sc.Height = static_cast<UINT>(m_height);
    sc.Format = kColorFormat;
    sc.SampleDesc.Count = 1;
    sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sc.BufferCount = kFrameCount;
    sc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ComPtr<IDXGISwapChain1> swapChain;
    ThrowIfFailed(m_factory->CreateSwapChainForHwnd(m_queue.Get(), m_hwnd, &sc, nullptr, nullptr, &swapChain));
    ThrowIfFailed(m_factory->MakeWindowAssociation(m_hwnd, DXGI_MWA_NO_ALT_ENTER));
    ThrowIfFailed(swapChain.As(&m_swapChain));

    D3D12_DESCRIPTOR_HEAP_DESC heap = {};
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap.NumDescriptors = kFrameCount + 1;
    ThrowIfFailed(m_device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&m_rtvHeap)));
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    heap.NumDescriptors = 1;
    ThrowIfFailed(m_device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&m_dsvHeap)));
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ThrowIfFailed(m_device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&m_srvHeap)));
    m_rtvSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    // フレームごとのリソース。CPU が書くバッファは、GPU が使い終わるまで上書きできないので 2 組持つ
    const D3D12_RANGE noRead = { 0, 0 };
    for (Frame& f : m_frames)
    {
        ThrowIfFailed(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&f.allocator)));
        f.instanceBuffer = CreateBuffer(sizeof(InstanceData) * kMaxInstances, D3D12_HEAP_TYPE_UPLOAD,
                                        D3D12_RESOURCE_STATE_GENERIC_READ);
        ThrowIfFailed(f.instanceBuffer->Map(0, &noRead, reinterpret_cast<void**>(&f.instances)));
        f.constantBuffer = CreateBuffer(kConstantSlot * 3, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        ThrowIfFailed(f.constantBuffer->Map(0, &noRead, reinterpret_cast<void**>(&f.constants)));
    }
    ThrowIfFailed(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_frames[0].allocator.Get(), nullptr,
                                              IID_PPV_ARGS(&m_commandList)));
    ThrowIfFailed(m_commandList->Close());

    ThrowIfFailed(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)));
    m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!m_fenceEvent)
    {
        ThrowIfFailed(HRESULT_FROM_WIN32(GetLastError()));
    }
}

ComPtr<ID3D12Resource> App::CreateBuffer(UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state)
{
    const D3D12_HEAP_PROPERTIES props = d3d::HeapProperties(heap);
    const D3D12_RESOURCE_DESC desc = d3d::BufferDesc(size);
    ComPtr<ID3D12Resource> buffer;
    ThrowIfFailed(m_device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
                                                    IID_PPV_ARGS(&buffer)));
    return buffer;
}

void App::CreatePipelines()
{
    D3D12_DESCRIPTOR_RANGE range = {};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range.NumDescriptors = 1;
    range.BaseShaderRegister = 1; // t1

    D3D12_ROOT_PARAMETER params[kRootCount] = {};
    params[kRootDraw].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[kRootDraw].Constants = { 0, 0, 2 }; // b0: baseInstance, drawFlags
    params[kRootConstants].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[kRootConstants].Descriptor = { 1, 0 }; // b1
    params[kRootInstances].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[kRootInstances].Descriptor = { 0, 0 }; // t0
    params[kRootHudTexture].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[kRootHudTexture].DescriptorTable = { 1, &range };

    D3D12_ROOT_SIGNATURE_DESC desc = {};
    desc.NumParameters = kRootCount;
    desc.pParameters = params;
    desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ComPtr<ID3DBlob> blob, error;
    ThrowIfFailed(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error));
    ThrowIfFailed(m_device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                IID_PPV_ARGS(&m_rootSignature)));

    const D3D12_SHADER_BYTECODE objectVs = { g_ObjectVS, sizeof(g_ObjectVS) };
    const D3D12_SHADER_BYTECODE objectPs = { g_ObjectPS, sizeof(g_ObjectPS) };
    m_skyPso = CreatePipeline({ g_SkyVS, sizeof(g_SkyVS) }, { g_SkyPS, sizeof(g_SkyPS) }, false, false, false,
                              D3D12_CULL_MODE_NONE, false);
    m_groundPso = CreatePipeline({ g_GroundVS, sizeof(g_GroundVS) }, { g_GroundPS, sizeof(g_GroundPS) }, false, true,
                                 false, D3D12_CULL_MODE_NONE, false);
    m_shadowPso = CreatePipeline(objectVs, { g_ShadowPS, sizeof(g_ShadowPS) }, true, true, false,
                                 D3D12_CULL_MODE_NONE, false);
    // 葉は 1 枚の板なので、裏側も描く
    m_objectPso = CreatePipeline(objectVs, objectPs, true, true, false, D3D12_CULL_MODE_NONE, false);
    m_wirePso = CreatePipeline(objectVs, objectPs, true, true, true, D3D12_CULL_MODE_NONE, false);
    m_hudPso = CreatePipeline({ g_HudVS, sizeof(g_HudVS) }, { g_HudPS, sizeof(g_HudPS) }, false, false, false,
                              D3D12_CULL_MODE_NONE, true);
}

ComPtr<ID3D12PipelineState> App::CreatePipeline(const D3D12_SHADER_BYTECODE& vs, const D3D12_SHADER_BYTECODE& ps,
                                                bool meshInput, bool depth, bool wireframe, D3D12_CULL_MODE cull,
                                                bool hudBlend)
{
    const D3D12_INPUT_ELEMENT_DESC layout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, position),
          D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, normal),
          D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, color),
          D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "MORPHPOSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, morphPosition),
          D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "MORPHNORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, morphNormal),
          D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "MORPHCOLOR", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, morphColor),
          D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };

    D3D12_GRAPHICS_PIPELINE_STATE_DESC d = {};
    d.pRootSignature = m_rootSignature.Get();
    d.VS = vs;
    d.PS = ps;
    if (meshInput)
    {
        d.InputLayout = { layout, static_cast<UINT>(std::size(layout)) };
    }
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.SampleMask = UINT_MAX;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = kColorFormat;
    d.SampleDesc.Count = hudBlend ? 1 : kSampleCount; // HUD だけは MSAA 解決後のバックバッファに描く
    d.DSVFormat = hudBlend ? DXGI_FORMAT_UNKNOWN : kDepthFormat;
    d.RasterizerState.FillMode = wireframe ? D3D12_FILL_MODE_WIREFRAME : D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = cull;
    d.RasterizerState.DepthClipEnable = TRUE;
    d.DepthStencilState.DepthEnable = depth;
    d.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER_EQUAL; // Reversed-Z
    D3D12_RENDER_TARGET_BLEND_DESC& blend = d.BlendState.RenderTarget[0];
    blend.BlendEnable = hudBlend;
    blend.SrcBlend = D3D12_BLEND_ONE; // 乗算済みアルファ
    blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    blend.BlendOp = D3D12_BLEND_OP_ADD;
    blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

    ComPtr<ID3D12PipelineState> pso;
    ThrowIfFailed(m_device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso)));
    return pso;
}

void App::CreateMeshBuffers()
{
    m_meshes = BuildLodMeshes();
    const UINT64 vbSize = m_meshes.vertices.size() * sizeof(Vertex);
    const UINT64 ibSize = m_meshes.indices.size() * sizeof(uint32_t);

    // 描画のたびに読むデータなので、GPU 専用メモリ (DEFAULT ヒープ) へコピーしておく
    ComPtr<ID3D12Resource> upload =
        CreateBuffer(vbSize + ibSize, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    uint8_t* mapped = nullptr;
    const D3D12_RANGE noRead = { 0, 0 };
    ThrowIfFailed(upload->Map(0, &noRead, reinterpret_cast<void**>(&mapped)));
    std::memcpy(mapped, m_meshes.vertices.data(), static_cast<size_t>(vbSize));
    std::memcpy(mapped + vbSize, m_meshes.indices.data(), static_cast<size_t>(ibSize));
    upload->Unmap(0, nullptr);

    m_vertexBuffer = CreateBuffer(vbSize, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON);
    m_indexBuffer = CreateBuffer(ibSize, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON);

    ThrowIfFailed(m_frames[0].allocator->Reset());
    ThrowIfFailed(m_commandList->Reset(m_frames[0].allocator.Get(), nullptr));
    m_commandList->CopyBufferRegion(m_vertexBuffer.Get(), 0, upload.Get(), 0, vbSize);
    m_commandList->CopyBufferRegion(m_indexBuffer.Get(), 0, upload.Get(), vbSize, ibSize);
    const D3D12_RESOURCE_BARRIER barriers[] = {
        d3d::TransitionBarrier(m_vertexBuffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                               D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER),
        d3d::TransitionBarrier(m_indexBuffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_INDEX_BUFFER),
    };
    m_commandList->ResourceBarrier(static_cast<UINT>(std::size(barriers)), barriers);
    ThrowIfFailed(m_commandList->Close());
    ID3D12CommandList* lists[] = { m_commandList.Get() };
    m_queue->ExecuteCommandLists(1, lists);
    WaitForGpu(); // upload を破棄する前にコピーの完了を待つ

    m_vbv = { m_vertexBuffer->GetGPUVirtualAddress(), static_cast<UINT>(vbSize), sizeof(Vertex) };
    m_ibv = { m_indexBuffer->GetGPUVirtualAddress(), static_cast<UINT>(ibSize), DXGI_FORMAT_R32_UINT };
}

void App::CreateSizeDependentResources()
{
    const D3D12_HEAP_PROPERTIES defaultHeap = d3d::HeapProperties(D3D12_HEAP_TYPE_DEFAULT);
    const UINT width = static_cast<UINT>(m_width);
    const UINT height = static_cast<UINT>(m_height);

    for (UINT i = 0; i < kFrameCount; ++i)
    {
        ThrowIfFailed(m_swapChain->GetBuffer(i, IID_PPV_ARGS(&m_backBuffers[i].resource)));
        m_backBuffers[i].state = D3D12_RESOURCE_STATE_PRESENT;
        m_device->CreateRenderTargetView(m_backBuffers[i].Get(), nullptr, CpuHandle(m_rtvHeap.Get(), i, m_rtvSize));
    }

    D3D12_CLEAR_VALUE clear = {};
    clear.Format = kColorFormat;
    D3D12_RESOURCE_DESC desc =
        d3d::Texture2DDesc(kColorFormat, width, height, kSampleCount, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    m_msaaColor.state = D3D12_RESOURCE_STATE_RENDER_TARGET;
    ThrowIfFailed(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc, m_msaaColor.state,
                                                    &clear, IID_PPV_ARGS(&m_msaaColor.resource)));
    m_device->CreateRenderTargetView(m_msaaColor.Get(), nullptr, CpuHandle(m_rtvHeap.Get(), kFrameCount, m_rtvSize));

    clear.Format = kDepthFormat;
    clear.DepthStencil = { 0.0f, 0 };
    desc = d3d::Texture2DDesc(kDepthFormat, width, height, kSampleCount, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    m_depth.state = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    ThrowIfFailed(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc, m_depth.state, &clear,
                                                    IID_PPV_ARGS(&m_depth.resource)));
    m_device->CreateDepthStencilView(m_depth.Get(), nullptr, m_dsvHeap->GetCPUDescriptorHandleForHeapStart());

    // HUD (GDI の DIB は BGRA)
    m_hud.Resize(m_width, m_height);
    desc = d3d::Texture2DDesc(DXGI_FORMAT_B8G8R8A8_UNORM, width, height);
    m_hudTexture.state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    ThrowIfFailed(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc, m_hudTexture.state,
                                                    nullptr, IID_PPV_ARGS(&m_hudTexture.resource)));
    m_device->CreateShaderResourceView(m_hudTexture.Get(), nullptr, m_srvHeap->GetCPUDescriptorHandleForHeapStart());
    m_hudRowPitch = static_cast<UINT>(d3d::AlignUp(width * 4ull, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT));
    const D3D12_RANGE noRead = { 0, 0 };
    for (Frame& f : m_frames)
    {
        f.hudUpload = CreateBuffer(static_cast<UINT64>(m_hudRowPitch) * height, D3D12_HEAP_TYPE_UPLOAD,
                                   D3D12_RESOURCE_STATE_GENERIC_READ);
        ThrowIfFailed(f.hudUpload->Map(0, &noRead, reinterpret_cast<void**>(&f.hudPixels)));
    }
}

void App::OnResize(int width, int height)
{
    if (!m_swapChain || width <= 0 || height <= 0 || (width == m_width && height == m_height))
    {
        return;
    }
    WaitForGpu();
    m_width = width;
    m_height = height;
    for (GpuResource& b : m_backBuffers)
    {
        b.Reset();
    }
    m_msaaColor.Reset();
    m_depth.Reset();
    m_hudTexture.Reset();
    ThrowIfFailed(m_swapChain->ResizeBuffers(0, static_cast<UINT>(width), static_cast<UINT>(height),
                                             DXGI_FORMAT_UNKNOWN, 0));
    CreateSizeDependentResources();
}

// =====================================================================================
//  シーンと更新
// =====================================================================================
void App::BuildScene()
{
    m_objects.clear();
    auto add = [&](float x, float z, float scale, float yaw, int shape, const XMFLOAT3& tint) {
        m_objects.push_back({ { x, 0.0f, z }, scale, yaw, tint, shape });
    };
    const XMFLOAT3 white = { 1.0f, 1.0f, 1.0f };

    // 先頭は注目する木。自動カメラはこの木に向かって動く
    add(0.0f, 0.0f, 1.6f, 0.0f, 0, white);
    if (m_opt.crowd)
    {
        std::mt19937 rng(20240607u);
        // 標準ライブラリの実装に左右されないよう、乱数は自前で 0..1 に変換する
        auto random = [&](float a, float b) { return Lerp(a, b, static_cast<float>(rng() % 10000u) / 10000.0f); };
        for (int iz = 0; iz < 20; ++iz)
        {
            for (int ix = -7; ix <= 7; ++ix)
            {
                const float x = static_cast<float>(ix) * 7.0f + random(-1.6f, 1.6f);
                const float z = -60.0f + static_cast<float>(iz) * 7.0f + random(-1.6f, 1.6f);
                const float scale = random(1.0f, 1.8f);
                const float yaw = random(0.0f, XM_2PI);
                const int shape = static_cast<int>(rng() % kShapeCount);
                const float light = random(0.8f, 1.15f);
                const XMFLOAT3 tint = { light * random(0.8f, 1.2f), light, light * random(0.8f, 1.2f) };
                if (ix != 0) // 中央はカメラの通り道
                {
                    add(x, z, scale, yaw, shape, tint);
                }
            }
        }
    }
    else
    {
        add(-6.2f, 0.0f, 1.6f, 0.0f, 1, white);
        add(6.2f, 0.0f, 1.6f, 0.0f, 2, white);
    }
    ResetLodStates();
}

// 設定を変えたときに呼ぶ。設定変更による LOD の変化をポップとして数えないため
void App::ResetLodStates()
{
    for (View& v : m_views)
    {
        v.states.assign(m_objects.size(), LodState());
        v.popHistory.clear();
    }
}

float App::FocusLodDistance() const
{
    const Object& o = m_objects[0];
    return XMVectorGetX(XMVector3Length(o.Center() - XMLoadFloat3(&m_cameraPos))) / o.scale;
}

// 注目する木までの「LOD 判定用の距離」が lodDistance になる位置へカメラを置く
void App::PlaceCameraAtFocusDistance(float lodDistance)
{
    const Object& o = m_objects[0];
    const float cameraHeight = 2.1f;
    const float d = lodDistance * o.scale;
    const float dy = cameraHeight - XMVectorGetY(o.Center());
    const float dz = std::sqrt(std::max(0.01f, d * d - dy * dy));
    m_cameraPos = { o.position.x, cameraHeight, o.position.z - dz };
    m_cameraYaw = 0.0f;
    m_cameraPitch = -std::atan2(dy, dz);
}

void App::Update(float dt)
{
    m_dt = m_paused ? 0.0f : dt;
    m_time += m_dt;

    switch (m_opt.motion)
    {
    case Motion::Auto:
    {
        m_motionPhase += m_dt * m_speed * XM_2PI / kAutoPeriod;
        const float t = 0.5f + 0.5f * std::cos(m_motionPhase);
        PlaceCameraAtFocusDistance(Lerp(kNearestDistance, kFarthestDistance, t) / m_objects[0].scale);
        break;
    }
    case Motion::Jitter:
        // 境界距離の ±2% を往復する。手持ちカメラや、立ち止まったキャラクターの揺れに相当する
        m_motionPhase += m_dt * m_speed * XM_2PI * 1.5f;
        PlaceCameraAtFocusDistance(m_opt.lod.Boundary(1) * (1.0f + 0.02f * std::sin(m_motionPhase)));
        break;
    case Motion::Fixed:
        PlaceCameraAtFocusDistance(m_opt.fixedDistance);
        break;
    case Motion::Free:
        if (GetForegroundWindow() == m_hwnd)
        {
            auto axis = [](int plus, int minus) {
                return ((GetAsyncKeyState(plus) & 0x8000) ? 1.0f : 0.0f) -
                       ((GetAsyncKeyState(minus) & 0x8000) ? 1.0f : 0.0f);
            };
            // 自由カメラは一時停止中も動かせる
            const float step = dt * ((GetAsyncKeyState(VK_SHIFT) & 0x8000) ? 24.0f : 8.0f);
            const XMVECTOR move = XMVectorSet(axis('D', 'A') * step, 0.0f, axis('W', 'S') * step, 0.0f);
            const XMVECTOR world =
                XMVector3TransformNormal(move, XMMatrixRotationRollPitchYaw(-m_cameraPitch, m_cameraYaw, 0.0f));
            XMStoreFloat3(&m_cameraPos, XMLoadFloat3(&m_cameraPos) + world);
            m_cameraPos.y = std::clamp(m_cameraPos.y + axis('E', 'Q') * step, 0.3f, 60.0f);
        }
        break;
    }
}

void App::SwitchToFreeCamera()
{
    m_opt.motion = Motion::Free;
}

void App::OnMouseDrag(int dx, int dy)
{
    SwitchToFreeCamera();
    m_cameraYaw += static_cast<float>(dx) * 0.003f;
    m_cameraPitch = std::clamp(m_cameraPitch - static_cast<float>(dy) * 0.003f, -1.5f, 1.5f);
}

void App::OnKeyDown(WPARAM key)
{
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    if (key >= '1' && key < '1' + kLodMethodCount)
    {
        const LodMethod method = static_cast<LodMethod>(key - '1');
        (shift && m_opt.split ? m_opt.leftMethod : m_opt.method) = method;
        ResetLodStates();
        return;
    }

    switch (key)
    {
    case VK_ESCAPE: m_quit = true; break;
    case 'C':
        m_opt.split = !m_opt.split;
        ResetLodStates();
        break;
    case 'T':
        m_opt.crowd = !m_opt.crowd;
        BuildScene();
        break;
    case 'J':
        m_opt.motion = (m_opt.motion == Motion::Auto) ? Motion::Jitter : Motion::Auto;
        m_motionPhase = 0.0f;
        ResetLodStates();
        break;
    case 'W': case 'A': case 'S': case 'D': case 'Q': case 'E':
        SwitchToFreeCamera();
        break;
    case VK_SPACE: m_paused = !m_paused; break;
    case VK_LEFT: m_speed = std::max(0.125f, m_speed * 0.5f); break;
    case VK_RIGHT: m_speed = std::min(8.0f, m_speed * 2.0f); break;
    case VK_UP:
    case VK_DOWN:
        m_opt.lod.distanceScale =
            std::clamp(m_opt.lod.distanceScale + (key == VK_UP ? 0.1f : -0.1f), 0.1f, 3.0f);
        ResetLodStates();
        break;
    case VK_OEM_PERIOD:
    case VK_OEM_COMMA:
        // 境界距離は 2 倍ずつ離れているので、50% 未満なら隣の移行区間と重ならない
        m_opt.lod.blendBand =
            std::clamp(m_opt.lod.blendBand + (key == VK_OEM_PERIOD ? 0.05f : -0.05f), 0.05f, 0.45f);
        break;
    case 'L': m_opt.lodColor = !m_opt.lodColor; break;
    case 'V': m_opt.wireframe = !m_opt.wireframe; break;
    case 'F': m_opt.flash = !m_opt.flash; break;
    case 'H': m_opt.hud = !m_opt.hud; break;
    case 'R':
    {
        const Options defaults;
        m_opt.method = defaults.method;
        m_opt.leftMethod = defaults.leftMethod;
        m_opt.split = defaults.split;
        m_opt.crowd = defaults.crowd;
        m_opt.motion = defaults.motion;
        m_opt.lod = defaults.lod;
        m_opt.lodColor = defaults.lodColor;
        m_opt.wireframe = defaults.wireframe;
        m_opt.flash = defaults.flash;
        m_opt.hud = defaults.hud;
        m_speed = 1.0f;
        m_motionPhase = 0.0f;
        m_paused = false;
        BuildScene();
        break;
    }
    case VK_F2: m_screenshotRequested = true; break;
    default: break;
    }
}

// =====================================================================================
//  描画
// =====================================================================================
XMMATRIX App::ViewProjection() const
{
    const XMVECTOR forward = XMVectorSet(std::sin(m_cameraYaw) * std::cos(m_cameraPitch), std::sin(m_cameraPitch),
                                         std::cos(m_cameraYaw) * std::cos(m_cameraPitch), 0.0f);
    const XMMATRIX view = XMMatrixLookToLH(XMLoadFloat3(&m_cameraPos), forward, XMVectorSet(0, 1, 0, 0));
    const float aspect = static_cast<float>(m_width) / static_cast<float>(ViewCount() * m_height);
    // near と far を入れ替えて Reversed-Z にする (遠くでも深度の精度が落ちにくい)
    return view * XMMatrixPerspectiveFovLH(kFovY, aspect, kFarZ, kNearZ);
}

// LOD を選び、(形, LOD) ごとにまとめてインスタンスバッファへ書き込む
void App::PrepareView(int viewIndex, Frame& frame, UINT& cursor, float dt)
{
    View& view = m_views[viewIndex];
    const LodMethod method = ViewMethod(viewIndex);
    std::vector<InstanceData> buckets[kShapeCount][kLodCount];

    // 視錐台の 4 側面 (内側が正)。行ベクトル形式なので、行列の列の和と差から求まる
    const XMMATRIX m = XMMatrixTranspose(ViewProjection());
    const XMVECTOR planes[4] = { XMPlaneNormalize(m.r[3] + m.r[0]), XMPlaneNormalize(m.r[3] - m.r[0]),
                                 XMPlaneNormalize(m.r[3] + m.r[1]), XMPlaneNormalize(m.r[3] - m.r[1]) };

    view.triangles = 0;
    std::fill(std::begin(view.lodCounts), std::end(view.lodCounts), 0);
    int pops = 0;

    for (size_t i = 0; i < m_objects.size(); ++i)
    {
        const Object& o = m_objects[i];
        LodState& state = view.states[i];
        const XMVECTOR position = o.Center();
        const float distance = XMVectorGetX(XMVector3Length(position - XMLoadFloat3(&m_cameraPos))) / o.scale;

        // 画面外の物体も状態は更新する (画面に入った瞬間に古い LOD が見えないように)
        const LodResult lod = SelectLod(method, m_opt.lod, distance, state);
        if (i == 0)
        {
            view.focus = lod;
        }
        state.flash = lod.popped ? 1.0f : std::max(0.0f, state.flash - dt / kFlashSeconds);

        bool visible = true;
        for (const XMVECTOR& plane : planes)
        {
            // 影の長さも含めた、余裕のある半径で判定する
            visible = visible && XMVectorGetX(XMPlaneDotCoord(plane, position)) > -o.scale * 4.2f;
        }
        if (!visible)
        {
            continue;
        }
        pops += lod.popped ? 1 : 0;
        ++view.lodCounts[lod.lod];

        InstanceData data = {};
        data.position = o.position;
        data.scale = o.scale;
        data.yaw = o.yaw;
        data.tint = o.tint;
        data.flash = m_opt.flash ? state.flash : 0.0f;
        data.lodColor = kLodColors[lod.lod];
        data.shape = static_cast<uint32_t>(o.shape);

        if (method == LodMethod::GeoMorph && lod.blend > 0.0f)
        {
            data.morph = lod.blend;
            XMStoreFloat3(&data.lodColor, XMVectorLerp(XMLoadFloat3(&kLodColors[lod.lod]),
                                                       XMLoadFloat3(&kLodColors[lod.lod + 1]), lod.blend));
        }
        else if (method == LodMethod::CrossFade && lod.blend > 0.0f)
        {
            // 移行中は両方の LOD を描く。その分、三角形の数は増える
            InstanceData incoming = data;
            incoming.fade = lod.blend;
            incoming.fadeMode = 2.0f;
            incoming.lodColor = kLodColors[lod.lod + 1];
            buckets[o.shape][lod.lod + 1].push_back(incoming);
            data.fade = lod.blend;
            data.fadeMode = 1.0f;
        }
        buckets[o.shape][lod.lod].push_back(data);
    }

    if (pops > 0)
    {
        view.popHistory.emplace_back(m_time, pops);
    }
    while (!view.popHistory.empty() && view.popHistory.front().first < m_time - 1.0)
    {
        view.popHistory.pop_front();
    }

    view.batches.clear();
    for (int shape = 0; shape < kShapeCount; ++shape)
    {
        for (int lod = 0; lod < kLodCount; ++lod)
        {
            const std::vector<InstanceData>& bucket = buckets[shape][lod];
            const UINT count = std::min(static_cast<UINT>(bucket.size()), kMaxInstances - cursor);
            if (count == 0)
            {
                continue;
            }
            std::memcpy(frame.instances + cursor, bucket.data(), count * sizeof(InstanceData));
            const MeshRange& mesh = m_meshes.ranges[shape][lod];
            view.batches.push_back({ mesh, cursor, count });
            view.triangles += static_cast<uint64_t>(mesh.indexCount / 3) * count;
            cursor += count;
        }
    }

    ViewConstants constants = {};
    const XMMATRIX viewProj = ViewProjection();
    XMStoreFloat4x4(&constants.viewProj, viewProj);
    XMStoreFloat4x4(&constants.invViewProj, XMMatrixInverse(nullptr, viewProj));
    constants.cameraPos = m_cameraPos;
    constants.showLodColor = m_opt.lodColor ? 1.0f : 0.0f;
    XMStoreFloat3(&constants.sunDir, XMVector3Normalize(XMVectorSet(-0.55f, 0.75f, -0.45f, 0.0f)));
    constants.fogDensity = 0.006f;
    std::memcpy(frame.constants + kConstantSlot * viewIndex, &constants, sizeof(constants));
}

void App::DrawView(int viewIndex, Frame& frame)
{
    ID3D12GraphicsCommandList* cl = m_commandList.Get();
    const View& view = m_views[viewIndex];
    const int x0 = m_width * viewIndex / ViewCount();
    const int x1 = m_width * (viewIndex + 1) / ViewCount();
    const D3D12_VIEWPORT viewport = { static_cast<float>(x0), 0.0f, static_cast<float>(x1 - x0),
                                      static_cast<float>(m_height), 0.0f, 1.0f };
    const D3D12_RECT scissor = { x0, 0, x1, m_height };
    cl->RSSetViewports(1, &viewport);
    cl->RSSetScissorRects(1, &scissor);
    cl->SetGraphicsRootConstantBufferView(kRootConstants,
                                          frame.constantBuffer->GetGPUVirtualAddress() + kConstantSlot * viewIndex);

    cl->SetPipelineState(m_skyPso.Get());
    cl->DrawInstanced(3, 1, 0, 0);
    cl->SetPipelineState(m_groundPso.Get());
    cl->DrawInstanced(6, 1, 0, 0);

    auto drawBatches = [&](ID3D12PipelineState* pso, UINT flags) {
        cl->SetPipelineState(pso);
        for (const Batch& b : view.batches)
        {
            const UINT constants[2] = { b.firstInstance, flags };
            cl->SetGraphicsRoot32BitConstants(kRootDraw, 2, constants, 0);
            cl->DrawIndexedInstanced(b.mesh.indexCount, b.instanceCount, b.mesh.firstIndex, b.mesh.baseVertex, 0);
        }
    };
    drawBatches(m_shadowPso.Get(), kDrawShadow);
    drawBatches(m_objectPso.Get(), kDrawNormal);
    if (m_opt.wireframe)
    {
        drawBatches(m_wirePso.Get(), kDrawWireframe);
    }
}

void App::Tick()
{
    LARGE_INTEGER now = {};
    QueryPerformanceCounter(&now);
    float dt = static_cast<float>(now.QuadPart - m_lastTick.QuadPart) / static_cast<float>(m_tickFrequency.QuadPart);
    m_lastTick = now;
    if (dt > 0.0f)
    {
        m_fps = Lerp(m_fps, 1.0f / dt, 0.05f);
    }
    // キャプチャ時は、毎回同じ結果になるように固定の時間刻みを使う
    dt = m_opt.capturePath.empty() ? std::min(dt, 0.1f) : 1.0f / 60.0f;

    Update(dt);
    Render();
    ++m_frameNumber;
}

void App::Render()
{
    const UINT index = m_swapChain->GetCurrentBackBufferIndex();
    Frame& frame = m_frames[index];
    if (m_fence->GetCompletedValue() < frame.fenceValue)
    {
        ThrowIfFailed(m_fence->SetEventOnCompletion(frame.fenceValue, m_fenceEvent));
        WaitForSingleObject(m_fenceEvent, INFINITE);
    }

    UINT instanceCursor = 0;
    for (int v = 0; v < ViewCount(); ++v)
    {
        PrepareView(v, frame, instanceCursor, m_dt);
    }

    ID3D12GraphicsCommandList* cl = m_commandList.Get();
    ThrowIfFailed(frame.allocator->Reset());
    ThrowIfFailed(cl->Reset(frame.allocator.Get(), nullptr));
    ID3D12DescriptorHeap* heaps[] = { m_srvHeap.Get() };
    cl->SetDescriptorHeaps(1, heaps);
    cl->SetGraphicsRootSignature(m_rootSignature.Get());
    cl->SetGraphicsRootShaderResourceView(kRootInstances, frame.instanceBuffer->GetGPUVirtualAddress());
    cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cl->IASetVertexBuffers(0, 1, &m_vbv);
    cl->IASetIndexBuffer(&m_ibv);

    // ---- 3D シーン (MSAA) ----
    d3d::BarrierBatch barriers;
    barriers.Transition(m_msaaColor, D3D12_RESOURCE_STATE_RENDER_TARGET);
    barriers.Flush(cl);
    const D3D12_CPU_DESCRIPTOR_HANDLE msaaRtv = CpuHandle(m_rtvHeap.Get(), kFrameCount, m_rtvSize);
    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = m_dsvHeap->GetCPUDescriptorHandleForHeapStart();
    cl->OMSetRenderTargets(1, &msaaRtv, FALSE, &dsv);
    const float black[4] = {};
    cl->ClearRenderTargetView(msaaRtv, black, 0, nullptr);
    cl->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);
    for (int v = 0; v < ViewCount(); ++v)
    {
        DrawView(v, frame);
    }

    // ---- MSAA 解決 ----
    GpuResource& backBuffer = m_backBuffers[index];
    barriers.Transition(m_msaaColor, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
    barriers.Transition(backBuffer, D3D12_RESOURCE_STATE_RESOLVE_DEST);
    barriers.Flush(cl);
    cl->ResolveSubresource(backBuffer.Get(), 0, m_msaaColor.Get(), 0, kColorFormat);

    // ---- HUD ----
    if (m_opt.hud)
    {
        HudConstants hudConstants = {};
        BuildHud(hudConstants);
        std::memcpy(frame.constants + kConstantSlot * 2, &hudConstants, sizeof(hudConstants));
        for (int y = 0; y < m_height; ++y)
        {
            std::memcpy(frame.hudPixels + static_cast<size_t>(y) * m_hudRowPitch,
                        m_hud.Pixels() + static_cast<size_t>(y) * m_hud.Pitch(), static_cast<size_t>(m_hud.Pitch()));
        }

        barriers.Transition(m_hudTexture, D3D12_RESOURCE_STATE_COPY_DEST);
        barriers.Transition(backBuffer, D3D12_RESOURCE_STATE_RENDER_TARGET);
        barriers.Flush(cl);
        D3D12_TEXTURE_COPY_LOCATION dst = {};
        dst.pResource = m_hudTexture.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        D3D12_TEXTURE_COPY_LOCATION src = {};
        src.pResource = frame.hudUpload.Get();
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint.Footprint = { DXGI_FORMAT_B8G8R8A8_UNORM, static_cast<UINT>(m_width),
                                          static_cast<UINT>(m_height), 1, m_hudRowPitch };
        cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        barriers.Transition(m_hudTexture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        barriers.Flush(cl);

        const D3D12_CPU_DESCRIPTOR_HANDLE rtv = CpuHandle(m_rtvHeap.Get(), index, m_rtvSize);
        cl->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        const D3D12_VIEWPORT viewport = { 0, 0, static_cast<float>(m_width), static_cast<float>(m_height), 0, 1 };
        const D3D12_RECT scissor = { 0, 0, m_width, m_height };
        cl->RSSetViewports(1, &viewport);
        cl->RSSetScissorRects(1, &scissor);
        cl->SetPipelineState(m_hudPso.Get());
        cl->SetGraphicsRootConstantBufferView(kRootConstants,
                                              frame.constantBuffer->GetGPUVirtualAddress() + kConstantSlot * 2);
        cl->SetGraphicsRootDescriptorTable(kRootHudTexture, m_srvHeap->GetGPUDescriptorHandleForHeapStart());
        cl->DrawInstanced(3, 1, 0, 0);
    }

    // ---- スクリーンショット ----
    const bool autoCapture = !m_opt.capturePath.empty() && m_frameNumber >= m_opt.captureFrame;
    const bool capture = m_screenshotRequested || autoCapture;
    ComPtr<ID3D12Resource> readback;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
    if (capture)
    {
        footprint.Footprint = { kColorFormat, static_cast<UINT>(m_width), static_cast<UINT>(m_height), 1,
                                m_hudRowPitch };
        readback = CreateBuffer(static_cast<UINT64>(m_hudRowPitch) * m_height, D3D12_HEAP_TYPE_READBACK,
                                D3D12_RESOURCE_STATE_COPY_DEST);
        barriers.Transition(backBuffer, D3D12_RESOURCE_STATE_COPY_SOURCE);
        barriers.Flush(cl);
        D3D12_TEXTURE_COPY_LOCATION dst = {};
        dst.pResource = readback.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = footprint;
        D3D12_TEXTURE_COPY_LOCATION src = {};
        src.pResource = backBuffer.Get();
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }

    barriers.Transition(backBuffer, D3D12_RESOURCE_STATE_PRESENT);
    barriers.Flush(cl);
    ThrowIfFailed(cl->Close());
    ID3D12CommandList* lists[] = { cl };
    m_queue->ExecuteCommandLists(1, lists);
    ThrowIfFailed(m_swapChain->Present(1, 0));
    frame.fenceValue = ++m_fenceValue;
    ThrowIfFailed(m_queue->Signal(m_fence.Get(), frame.fenceValue));

    if (capture)
    {
        WaitForGpu();
        std::wstring path = m_opt.capturePath;
        if (!autoCapture)
        {
            wchar_t exe[MAX_PATH] = {};
            GetModuleFileNameW(nullptr, exe, MAX_PATH);
            std::wstring folder(exe);
            folder = folder.substr(0, folder.find_last_of(L'\\')) + L"\\Screenshots";
            CreateDirectoryW(folder.c_str(), nullptr);
            SYSTEMTIME st = {};
            GetLocalTime(&st);
            path = folder + Format(L"\\LOD_%04d%02d%02d_%02d%02d%02d_%03d.png", st.wYear, st.wMonth, st.wDay, st.wHour,
                                   st.wMinute, st.wSecond, st.wMilliseconds);
        }
        m_screenshotRequested = false;
        SaveBackBuffer(readback.Get(), footprint, path);
        if (autoCapture)
        {
            WriteDebugLog();
            m_quit = true;
        }
    }
}

void App::SaveBackBuffer(ID3D12Resource* readback, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint,
                         const std::wstring& path)
{
    uint8_t* pixels = nullptr;
    ThrowIfFailed(readback->Map(0, nullptr, reinterpret_cast<void**>(&pixels)));
    const bool saved = SavePngFromRgba8(path, pixels, footprint.Footprint.Width, footprint.Footprint.Height,
                                        footprint.Footprint.RowPitch);
    const D3D12_RANGE noWrite = { 0, 0 };
    readback->Unmap(0, &noWrite);
    if (!saved)
    {
        throw std::runtime_error("PNG の保存に失敗しました");
    }
}

void App::WaitForGpu()
{
    const UINT64 value = ++m_fenceValue;
    ThrowIfFailed(m_queue->Signal(m_fence.Get(), value));
    if (m_fence->GetCompletedValue() < value)
    {
        ThrowIfFailed(m_fence->SetEventOnCompletion(value, m_fenceEvent));
        WaitForSingleObject(m_fenceEvent, INFINITE);
    }
}

// Debug ビルドで、デバッグレイヤーのメッセージをファイルへ書き出す
void App::WriteDebugLog()
{
    if (m_opt.debugLogPath.empty())
    {
        return;
    }
    FILE* file = nullptr;
    if (_wfopen_s(&file, m_opt.debugLogPath.c_str(), L"wb") != 0 || !file)
    {
        return;
    }
    ComPtr<ID3D12InfoQueue> queue;
    if (FAILED(m_device.As(&queue)))
    {
        std::fputs("debug layer is not enabled\n", file);
    }
    else
    {
        const UINT64 count = queue->GetNumStoredMessages();
        std::fprintf(file, "messages: %llu\n", static_cast<unsigned long long>(count));
        for (UINT64 i = 0; i < count; ++i)
        {
            SIZE_T size = 0;
            if (FAILED(queue->GetMessage(i, nullptr, &size)))
            {
                continue;
            }
            std::vector<uint8_t> storage(size);
            auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            if (SUCCEEDED(queue->GetMessage(i, message, &size)))
            {
                std::fprintf(file, "[%d] %s\n", static_cast<int>(message->Severity), message->pDescription);
            }
        }
    }
    std::fclose(file);
}

// =====================================================================================
//  HUD
// =====================================================================================
void App::BuildHud(HudConstants& constants)
{
    const float s = std::max(0.6f, std::min(static_cast<float>(m_height) / 900.0f, static_cast<float>(m_width) / 1600.0f));
    auto px = [s](float v) { return static_cast<int>(std::lround(v * s)); };
    auto panel = [&constants](int x0, int y0, int x1, int y1) {
        constants.panels[constants.panelCount++] = { static_cast<float>(x0), static_cast<float>(y0),
                                                     static_cast<float>(x1), static_cast<float>(y1) };
    };
    constants.uiScale = s;
    constants.splitX = m_opt.split ? static_cast<float>(m_width / 2) : 0.0f;
    m_hud.Clear();

    // ---- 画面ごとの情報 ----
    for (int v = 0; v < ViewCount(); ++v)
    {
        const View& view = m_views[v];
        const int method = static_cast<int>(ViewMethod(v));
        const int x = m_width * v / ViewCount() + px(14);
        const int y = px(14);
        panel(x, y, x + px(400), y + px(116));
        m_hud.SetFont(px(20), true);
        m_hud.DrawText(x + px(12), y + px(8), kMethodNames[method], kAccentColor);
        m_hud.SetFont(px(14), false);
        m_hud.DrawText(x + px(12), y + px(36), kMethodNotes[method], kDimColor);

        const int pops = view.PopsPerSecond();
        m_hud.SetFont(px(15), true);
        m_hud.DrawText(x + px(12), y + px(60), Format(L"ポップ: %d 回/秒", pops),
                       pops > 0 ? RGB(255, 110, 90) : RGB(120, 225, 140));
        m_hud.DrawText(x + px(170), y + px(60), L"三角形: " + WithCommas(view.triangles), kTextColor);
        m_hud.SetFont(px(14), false);
        for (int i = 0; i < kLodCount; ++i)
        {
            m_hud.DrawText(x + px(12.0f + 76.0f * static_cast<float>(i)), y + px(87),
                           Format(L"LOD%d:%d", i, view.lodCounts[i]), kLodUiColors[i]);
        }
    }

    // ---- 下部: 距離バーと操作説明 ----
    const int x = px(14);
    const int right = m_width - px(14);
    const int y = m_height - px(162);
    panel(x, y, right, m_height - px(14));
    DrawLodBar(x + px(14), y + px(30), right - x - px(28), px(16));

    static const wchar_t* const motionNames[] = { L"自動往復", L"境界で揺らす", L"自由カメラ", L"距離固定" };
    m_hud.SetFont(px(15), true);
    m_hud.DrawText(x + px(14), y + px(78),
                   Format(L"カメラ: %s%s  速度 ×%g    LOD 距離 ×%.1f    移行区間 %d%%    %.0f fps",
                          motionNames[static_cast<int>(m_opt.motion)], m_paused ? L" (一時停止)" : L"", m_speed,
                          m_opt.lod.distanceScale, static_cast<int>(std::lround(m_opt.lod.blendBand * 100.0f)), m_fps),
                   kTextColor);
    m_hud.SetFont(px(14), false);
    m_hud.DrawText(x + px(14), y + px(102),
                   L"[1-4] 方式   [Shift+1-4] 左側の方式   [C] 左右比較   [T] 群れ/単体   [J] 自動往復/境界で揺らす   "
                   L"[Space] 一時停止   [←→] 速度   [↑↓] LOD 距離   [,][.] 移行区間",
                   kDimColor);
    m_hud.DrawText(x + px(14), y + px(122),
                   L"[L] LOD の色分け   [V] ワイヤーフレーム   [F] ポップを赤く表示   [WASD/QE/ドラッグ] 自由カメラ   "
                   L"[R] リセット   [H] HUD   [F2] スクリーンショット   [Esc] 終了",
                   kDimColor);
    m_hud.Flush();
}

// 注目する木 (中央) の距離と LOD の境界を帯グラフで示す
void App::DrawLodBar(int x, int y, int width, int height)
{
    const float maxDistance = std::max(kFarthestDistance / m_objects[0].scale, m_opt.lod.Boundary(kLodCount - 2) * 1.15f);
    const float current = FocusLodDistance();
    auto toX = [&](float d) { return x + static_cast<int>(std::clamp(d / maxDistance, 0.0f, 1.0f) * static_cast<float>(width)); };

    bool usesBand = false;
    for (int v = 0; v < ViewCount(); ++v)
    {
        usesBand = usesBand || ViewMethod(v) == LodMethod::CrossFade || ViewMethod(v) == LodMethod::GeoMorph;
    }

    const int fontSize = std::max(9, height * 14 / 16);
    m_hud.SetFont(fontSize, false);
    m_hud.DrawText(x, y - height * 22 / 16,
                   Format(L"中央の木までの距離 (距離 ÷ 大きさ): %.1f    LOD%d", current, m_views[0].focus.lod), kTextColor);
    if (usesBand)
    {
        const std::wstring note = L"明るい部分 = 移行区間 (クロスフェード / モーフィング)";
        m_hud.DrawText(x + width - m_hud.Measure(note).cx, y - height * 22 / 16, note, kDimColor);
    }

    for (int i = 0; i < kLodCount; ++i)
    {
        const float begin = i == 0 ? 0.0f : m_opt.lod.Boundary(i - 1);
        const float end = i == kLodCount - 1 ? maxDistance : m_opt.lod.Boundary(i);
        const COLORREF c = kLodUiColors[i];
        m_hud.FillRect(toX(begin), y, toX(end), y + height, RGB(GetRValue(c) / 2, GetGValue(c) / 2, GetBValue(c) / 2));
        if (usesBand && i < kLodCount - 1)
        {
            m_hud.FillRect(toX(end * (1.0f - m_opt.lod.blendBand)), y, toX(end), y + height, c);
        }
        const std::wstring label = Format(L"LOD%d", i);
        if (toX(end) - toX(begin) > m_hud.Measure(label).cx)
        {
            m_hud.DrawText(toX(begin) + 2, y + height + 1, label, c);
        }
    }
    const int marker = toX(current);
    const int half = std::max(1, height / 8);
    m_hud.FillRect(marker - half, y - height / 4, marker + half + 1, y + height + height / 4, RGB(255, 255, 255));
}
