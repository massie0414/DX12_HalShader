// =============================================================================
// TerrainApp.cpp
//   テッセレーション地形の描画。
//
//   描画の流れ (1 パッチ = 地形グリッドの 1 マス = 制御点 4 つ):
//     IA  : 4 制御点のパッチリスト (D3D_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST)
//     VS  : 制御点のワールド座標を求める                         (Shaders/TerrainVS.hlsl)
//     HS  : パッチごとに分割の細かさ (テッセレーション係数) を決める (Shaders/TerrainHS.hlsl)
//     テッセレーター (固定機能) : 係数に従ってパッチを分割し、分割点の (u, v) を生成する
//     DS  : 各分割点の頂点座標を求め、高さマップで起伏を付ける      (Shaders/TerrainDS.hlsl)
//     PS  : ライティングとフォグ                                  (Shaders/TerrainPS.hlsl)
// =============================================================================
#include "TerrainApp.h"

#include "ImageIO.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

using namespace DirectX;

namespace
{
    // -------------------------------------------------------------------------
    // 地形・描画の設定値
    // -------------------------------------------------------------------------
    constexpr UINT kGridSize = 64;                                   // 1 辺あたりのパッチ数 (64 x 64 = 4096 パッチ)
    constexpr float kPatchWorldSize = 32.0f;                         // パッチ 1 枚の大きさ (ワールド単位)
    constexpr float kTerrainWorldSize = kGridSize * kPatchWorldSize; // 地形全体の大きさ (2048)
    constexpr UINT kProceduralMapSize = 1024;                        // 自動生成する高さマップの解像度
    constexpr uint32_t kProceduralSeed = 20261219u;
    constexpr float kSeaLevel = 0.2f;                                // 海面の高さ (高さマップの値 0～1 で指定)
    constexpr float kMaxTessFactor = 64.0f;                          // D3D11/12 のテッセレーション係数の上限
    constexpr float kFovY = XM_PI / 3.0f;                            // 垂直画角 60 度
    constexpr float kNearZ = 1.0f;
    constexpr float kFarZ = 10000.0f;
    constexpr float kFogDensity = 0.00028f;

    constexpr DXGI_FORMAT kBackBufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    constexpr DXGI_FORMAT kRenderTargetFormat = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;  // シェーダーはリニアで出力し、書き込み時に sRGB へ変換
    constexpr DXGI_FORMAT kDepthFormat = DXGI_FORMAT_D32_FLOAT;

    // ハルシェーダーの [partitioning(...)] 属性に渡す名前
    constexpr const char* kPartitioningNames[] = { "integer", "fractional_even", "fractional_odd", "pow2" };
    constexpr const wchar_t* kPartitioningLabels[] = { L"integer", L"fractional_even", L"fractional_odd", L"pow2" };

    // 色はリニア空間の値
    constexpr float kSkyColor[4] = { 0.40f, 0.58f, 0.80f, 1.0f };
    constexpr float kWireBackground[4] = { 0.004f, 0.006f, 0.016f, 1.0f };

    // HLSL の cbuffer FrameConstants (Shaders/Common.hlsli) と同じレイアウトにすること。
    // HLSL の定数バッファは 16 バイト (float4) 単位で詰められるので、4 要素ずつ並べている。
    struct FrameConstants
    {
        XMFLOAT4X4 viewProj;
        XMFLOAT4 frustumPlanes[6];
        XMFLOAT3 cameraPos;        float heightScale;
        XMFLOAT3 lodCameraPos;     float projScale;
        XMFLOAT2 terrainOrigin;    float patchSize;          float gridSize;
        uint32_t tessMode;         float uniformTessFactor;  float targetEdgePixels;  float maxTessFactor;
        uint32_t cullEnabled;      uint32_t colorMode;       uint32_t displayMode;    float seaLevel;
        XMFLOAT3 sunDirection;     float time;
        XMFLOAT2 heightTexelSize;  XMFLOAT2 worldPerTexel;
        XMFLOAT4 wireColor;
        XMFLOAT4 fogColor;
    };
    static_assert(sizeof(FrameConstants) % 16 == 0, "cbuffer のサイズは 16 バイトの倍数");

    // ビュー射影行列から視錐台の 6 平面を取り出す (平面の内側が正)
    void ExtractFrustumPlanes(FXMMATRIX viewProj, XMFLOAT4 planes[6])
    {
        // DirectXMath は行ベクトル (clip = pos * viewProj) なので、viewProj の「列」を使う
        const XMMATRIX m = XMMatrixTranspose(viewProj);
        const XMVECTOR rawPlanes[6] = {
            XMVectorAdd(m.r[3], m.r[0]),       // 左   : x >= -w
            XMVectorSubtract(m.r[3], m.r[0]),  // 右   : x <=  w
            XMVectorAdd(m.r[3], m.r[1]),       // 下   : y >= -w
            XMVectorSubtract(m.r[3], m.r[1]),  // 上   : y <=  w
            m.r[2],                            // 手前 : z >= 0
            XMVectorSubtract(m.r[3], m.r[2]),  // 奥   : z <=  w
        };
        for (int i = 0; i < 6; ++i)
        {
            XMStoreFloat4(&planes[i], XMPlaneNormalize(rawPlanes[i]));
        }
    }

    // HLSL ファイルを実行時にコンパイルする (R キーでシェーダーを再読み込みできるようにするため)
    ComPtr<ID3DBlob> CompileShader(const std::filesystem::path& file, const char* entryPoint, const char* target,
                                   const D3D_SHADER_MACRO* defines)
    {
        UINT flags = D3DCOMPILE_ENABLE_STRICTNESS;
#if defined(_DEBUG)
        flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
        flags |= D3DCOMPILE_OPTIMIZATION_LEVEL3;
#endif
        ComPtr<ID3DBlob> code;
        ComPtr<ID3DBlob> errors;
        const HRESULT hr = D3DCompileFromFile(file.c_str(), defines, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                              entryPoint, target, flags, 0, &code, &errors);

        std::string compilerOutput;
        if (errors && errors->GetBufferSize() > 0)
        {
            // コンパイラーのメッセージはシステムのコードページで返ってくる
            const std::string ansi(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize() - 1);
            compilerOutput = WideToUtf8(MultiByteToWide(ansi, CP_ACP));
            OutputDebugStringW(MultiByteToWide(ansi, CP_ACP).c_str());  // VS の出力ウィンドウにも表示
        }
        if (FAILED(hr))
        {
            char hrText[32];
            std::snprintf(hrText, sizeof(hrText), "HRESULT 0x%08X", static_cast<unsigned>(hr));
            throw std::runtime_error("シェーダーのコンパイルに失敗しました: " + WideToUtf8(file.filename().wstring()) +
                                     " (" + entryPoint + ")\n\n" + (compilerOutput.empty() ? hrText : compilerOutput));
        }
        return code;
    }

    std::filesystem::path GetExecutableDirectory()
    {
        std::wstring buffer(MAX_PATH, L'\0');
        for (;;)
        {
            const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
            if (length < buffer.size())
            {
                buffer.resize(length);
                break;
            }
            buffer.resize(buffer.size() * 2);
        }
        return std::filesystem::path(buffer).parent_path();
    }

    // シェーダーフォルダーを探す。
    //   1. カレントディレクトリの Shaders (VS からデバッグ実行するとプロジェクトフォルダーになる → ソースを直接編集して R キーで再読み込みできる)
    //   2. exe と同じ場所の Shaders (ビルド時にコピーされる)
    std::filesystem::path FindShaderDirectory()
    {
        std::error_code ec;
        const std::filesystem::path candidates[] = {
            std::filesystem::current_path(ec) / L"Shaders",
            GetExecutableDirectory() / L"Shaders",
        };
        for (const std::filesystem::path& dir : candidates)
        {
            if (std::filesystem::exists(dir / L"TerrainHS.hlsl", ec))
            {
                return dir;
            }
        }
        throw std::runtime_error("シェーダーファイル (Shaders\\TerrainHS.hlsl) が見つかりません。");
    }

    std::wstring FormatCount(UINT64 value)
    {
        wchar_t buffer[32];
        if (value >= 1000000)
        {
            swprintf_s(buffer, L"%.2fM", static_cast<double>(value) / 1e6);
        }
        else if (value >= 1000)
        {
            swprintf_s(buffer, L"%.1fK", static_cast<double>(value) / 1e3);
        }
        else
        {
            swprintf_s(buffer, L"%llu", value);
        }
        return buffer;
    }

    float WrapAngle(float angle)
    {
        while (angle > XM_PI)
        {
            angle -= XM_2PI;
        }
        while (angle < -XM_PI)
        {
            angle += XM_2PI;
        }
        return angle;
    }
}

// =============================================================================
// 構築・破棄
// =============================================================================
TerrainApp::TerrainApp(HWND hwnd, std::wstring heightMapPath)
    : m_hwnd(hwnd), m_heightMapPath(std::move(heightMapPath))
{
}

TerrainApp::~TerrainApp()
{
    // GPU が使用中のリソースを解放しないよう、完了を待ってから破棄する
    if (m_commandQueue && m_fence && m_fenceEvent)
    {
        try
        {
            WaitForGpu();
        }
        catch (...)
        {
        }
    }
    if (m_fenceEvent)
    {
        CloseHandle(m_fenceEvent);
    }
}

void TerrainApp::Initialize(UINT width, UINT height)
{
    m_width = std::max(width, 1u);
    m_height = std::max(height, 1u);

    LoadHeightMap();
    CreateDevice();
    CreateCommandObjects();
    CreateSwapChain();
    CreateDescriptorHeaps();
    CreateSizeDependentResources();
    CreateConstantBuffer();
    CreateQueryObjects();
    CreateRootSignature();
    m_shaderDirectory = FindShaderDirectory();
    CreatePipelineStates();
    UploadTerrainResources();

    UpdateAutoFly(0.0f, true);  // カメラを自動飛行ルートの初期位置へ
}

// =============================================================================
// 初期化
// =============================================================================
void TerrainApp::LoadHeightMap()
{
    if (!m_heightMapPath.empty())
    {
        m_heightMap = HeightMap::LoadFromImage(m_heightMapPath);
        m_heightMapLabel = std::filesystem::path(m_heightMapPath).filename().wstring();
    }
    else
    {
        m_heightMap = HeightMap::GenerateProcedural(kProceduralMapSize, kProceduralSeed);
        m_heightMapLabel = L"procedural";
    }
}

void TerrainApp::CreateDevice()
{
    UINT factoryFlags = 0;
#if defined(_DEBUG)
    // デバッグビルドでは D3D12 デバッグレイヤーを有効にする (API の誤用を出力ウィンドウに報告してくれる)
    {
        ComPtr<ID3D12Debug> debug;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
        {
            debug->EnableDebugLayer();
            factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
        }
    }
#endif
    THROW_IF_FAILED(CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&m_factory)));

    // 高性能な GPU から順に、Direct3D 12 (機能レベル 11_0 以上) のデバイスを作れるものを選ぶ。
    // テッセレーション (HS/DS) は機能レベル 11_0 から使える。
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0;
         m_factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)) != DXGI_ERROR_NOT_FOUND;
         ++i)
    {
        DXGI_ADAPTER_DESC1 desc = {};
        adapter->GetDesc1(&desc);
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
        {
            continue;
        }
        if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device))))
        {
            m_adapterName = desc.Description;
            break;
        }
    }

    if (!m_device)
    {
        // ハードウェアが使えない場合はソフトウェアラスタライザー (WARP) を使う
        ComPtr<IDXGIAdapter> warp;
        THROW_IF_FAILED(m_factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)));
        THROW_IF_FAILED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device)));
        m_adapterName = L"WARP";
    }

#if defined(_DEBUG)
    ComPtr<ID3D12InfoQueue> infoQueue;
    if (IsDebuggerPresent() && SUCCEEDED(m_device.As(&infoQueue)))
    {
        // デバッガーで実行中は、エラーが出たらその場でブレークする (原因を追いやすくするため)。
        // デバッガーなしで実行したときは、メッセージを出力するだけにしてアプリを止めない。
        infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, TRUE);
        infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, TRUE);
    }
#endif
}

void TerrainApp::CreateCommandObjects()
{
    D3D12_COMMAND_QUEUE_DESC queueDesc = {};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    THROW_IF_FAILED(m_device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&m_commandQueue)));
    m_commandQueue->SetName(L"Direct Queue");

    for (FrameResource& frame : m_frames)
    {
        THROW_IF_FAILED(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frame.commandAllocator)));
    }

    THROW_IF_FAILED(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_frames[0].commandAllocator.Get(), nullptr,
                                                IID_PPV_ARGS(&m_commandList)));
    THROW_IF_FAILED(m_commandList->Close());

    THROW_IF_FAILED(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)));
    m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!m_fenceEvent)
    {
        THROW_IF_FAILED(HRESULT_FROM_WIN32(GetLastError()));
    }
}

void TerrainApp::CreateSwapChain()
{
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = m_width;
    desc.Height = m_height;
    desc.Format = kBackBufferFormat;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = FrameCount;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;

    ComPtr<IDXGISwapChain1> swapChain;
    THROW_IF_FAILED(m_factory->CreateSwapChainForHwnd(m_commandQueue.Get(), m_hwnd, &desc, nullptr, nullptr, &swapChain));
    THROW_IF_FAILED(m_factory->MakeWindowAssociation(m_hwnd, DXGI_MWA_NO_ALT_ENTER));  // Alt+Enter の全画面切り替えは使わない
    THROW_IF_FAILED(swapChain.As(&m_swapChain));
    m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
}

void TerrainApp::CreateDescriptorHeaps()
{
    D3D12_DESCRIPTOR_HEAP_DESC desc = {};
    desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    desc.NumDescriptors = FrameCount;
    THROW_IF_FAILED(m_device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&m_rtvHeap)));
    m_rtvDescriptorSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    desc.NumDescriptors = 1;
    THROW_IF_FAILED(m_device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&m_dsvHeap)));

    // シェーダーから見える SRV ヒープ (高さマップ用に 1 つ)
    desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    desc.NumDescriptors = 1;
    desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    THROW_IF_FAILED(m_device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&m_srvHeap)));
}

void TerrainApp::CreateSizeDependentResources()
{
    // バックバッファの RTV (sRGB フォーマットのビューを作る)
    D3D12_RENDER_TARGET_VIEW_DESC rtvDesc = {};
    rtvDesc.Format = kRenderTargetFormat;
    rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < FrameCount; ++i)
    {
        THROW_IF_FAILED(m_swapChain->GetBuffer(i, IID_PPV_ARGS(&m_renderTargets[i])));
        m_device->CreateRenderTargetView(m_renderTargets[i].Get(), &rtvDesc, rtvHandle);
        wchar_t name[32];
        swprintf_s(name, L"Back Buffer %u", i);
        m_renderTargets[i]->SetName(name);
        rtvHandle.ptr += m_rtvDescriptorSize;
    }

    // 深度バッファ
    const D3D12_HEAP_PROPERTIES heap = d3d::HeapProperties(D3D12_HEAP_TYPE_DEFAULT);
    const D3D12_RESOURCE_DESC depthDesc = d3d::Texture2DDesc(kDepthFormat, m_width, m_height, 1,
                                                             D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE);
    D3D12_CLEAR_VALUE clearValue = {};
    clearValue.Format = kDepthFormat;
    clearValue.DepthStencil.Depth = 1.0f;
    THROW_IF_FAILED(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &depthDesc, D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                                      &clearValue, IID_PPV_ARGS(&m_depthBuffer)));
    m_depthBuffer->SetName(L"Depth Buffer");

    D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};
    dsvDesc.Format = kDepthFormat;
    dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    m_device->CreateDepthStencilView(m_depthBuffer.Get(), &dsvDesc, m_dsvHeap->GetCPUDescriptorHandleForHeapStart());

    m_viewport = { 0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f };
    m_scissorRect = { 0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height) };
}

void TerrainApp::CreateConstantBuffer()
{
    // 定数バッファビューは 256 バイト境界に置く必要がある
    m_constantBufferStride = d3d::AlignUp(sizeof(FrameConstants), D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);

    const D3D12_HEAP_PROPERTIES heap = d3d::HeapProperties(D3D12_HEAP_TYPE_UPLOAD);
    const D3D12_RESOURCE_DESC desc = d3d::BufferDesc(m_constantBufferStride * FrameCount);
    THROW_IF_FAILED(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                      IID_PPV_ARGS(&m_constantBuffer)));
    m_constantBuffer->SetName(L"Frame Constants");

    // アップロードヒープは Map したままで構わない (CPU からは書き込むだけ)
    const D3D12_RANGE noRead = { 0, 0 };
    void* mapped = nullptr;
    THROW_IF_FAILED(m_constantBuffer->Map(0, &noRead, &mapped));
    m_constantBufferData = static_cast<uint8_t*>(mapped);
}

void TerrainApp::CreateQueryObjects()
{
    // パイプライン統計クエリ: HS / DS の起動回数や生成された三角形数を GPU から取得できる
    D3D12_QUERY_HEAP_DESC desc = {};
    desc.Type = D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS;
    desc.Count = FrameCount;
    THROW_IF_FAILED(m_device->CreateQueryHeap(&desc, IID_PPV_ARGS(&m_pipelineStatsHeap)));

    // タイムスタンプクエリ: 地形描画にかかった GPU 時間を計測する
    desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    desc.Count = FrameCount * 2;
    THROW_IF_FAILED(m_device->CreateQueryHeap(&desc, IID_PPV_ARGS(&m_timestampHeap)));

    const D3D12_HEAP_PROPERTIES heap = d3d::HeapProperties(D3D12_HEAP_TYPE_READBACK);
    const D3D12_RESOURCE_DESC bufferDesc = d3d::BufferDesc(TimestampOffset(FrameCount));
    THROW_IF_FAILED(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bufferDesc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                      IID_PPV_ARGS(&m_queryReadbackBuffer)));
    m_queryReadbackBuffer->SetName(L"Query Readback");

    THROW_IF_FAILED(m_commandQueue->GetTimestampFrequency(&m_timestampFrequency));
}

void TerrainApp::CreateRootSignature()
{
    // ルートシグネチャ
    //   [0] b0 : フレーム定数 (ルート CBV)      … VS / HS / DS / PS すべてで使う
    //   [1] t0 : 高さマップ (ディスクリプタテーブル) … VS / DS / PS で使う
    //   s0     : リニアサンプラー (静的サンプラー)
    D3D12_DESCRIPTOR_RANGE srvRange = {};
    srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srvRange.NumDescriptors = 1;
    srvRange.BaseShaderRegister = 0;
    srvRange.RegisterSpace = 0;
    srvRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

    D3D12_ROOT_PARAMETER parameters[2] = {};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    parameters[0].Descriptor.ShaderRegister = 0;
    parameters[0].Descriptor.RegisterSpace = 0;
    parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;  // ハルシェーダーからも参照するので ALL

    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[1].DescriptorTable.NumDescriptorRanges = 1;
    parameters[1].DescriptorTable.pDescriptorRanges = &srvRange;
    parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_STATIC_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MipLODBias = 0.0f;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
    sampler.MinLOD = 0.0f;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderRegister = 0;
    sampler.RegisterSpace = 0;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC desc = {};
    desc.NumParameters = _countof(parameters);
    desc.pParameters = parameters;
    desc.NumStaticSamplers = 1;
    desc.pStaticSamplers = &sampler;
    desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT |
                 D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;  // GS は使わない (HS/DS へのアクセスは許可したまま)

    ComPtr<ID3DBlob> signature;
    ComPtr<ID3DBlob> error;
    const HRESULT hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &signature, &error);
    if (FAILED(hr))
    {
        const std::string message = error ? static_cast<const char*>(error->GetBufferPointer()) : "unknown error";
        throw std::runtime_error("ルートシグネチャのシリアライズに失敗しました: " + message);
    }
    THROW_IF_FAILED(m_device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                                  IID_PPV_ARGS(&m_rootSignature)));
}

void TerrainApp::CreatePipelineStates()
{
    const std::filesystem::path& dir = m_shaderDirectory;
    const ComPtr<ID3DBlob> vs = CompileShader(dir / L"TerrainVS.hlsl", "VSMain", "vs_5_1", nullptr);
    const ComPtr<ID3DBlob> ds = CompileShader(dir / L"TerrainDS.hlsl", "DSMain", "ds_5_1", nullptr);
    const ComPtr<ID3DBlob> ps = CompileShader(dir / L"TerrainPS.hlsl", "PSMain", "ps_5_1", nullptr);
    const ComPtr<ID3DBlob> psWire = CompileShader(dir / L"TerrainPS.hlsl", "PSWireframe", "ps_5_1", nullptr);

    std::array<PipelineSet, PartitioningCount> pipelines;
    for (UINT i = 0; i < PartitioningCount; ++i)
    {
        // 分割モードはハルシェーダーの属性 [partitioning(...)] で決まるコンパイル時の設定なので、
        // モードごとにマクロを変えてハルシェーダーをコンパイルし、別々の PSO を作っておく
        const std::string value = std::string("\"") + kPartitioningNames[i] + "\"";
        const D3D_SHADER_MACRO defines[] = { { "TESS_PARTITIONING", value.c_str() }, { nullptr, nullptr } };
        const ComPtr<ID3DBlob> hs = CompileShader(dir / L"TerrainHS.hlsl", "HSMain", "hs_5_1", defines);

        pipelines[i].solid = CreateTerrainPipeline(vs.Get(), hs.Get(), ds.Get(), ps.Get(), false);
        pipelines[i].wireframe = CreateTerrainPipeline(vs.Get(), hs.Get(), ds.Get(), psWire.Get(), true);
    }

    // すべて成功した場合だけ差し替える (再読み込みに失敗しても古い PSO で描画を続けられる)
    m_pipelines = std::move(pipelines);
}

ComPtr<ID3D12PipelineState> TerrainApp::CreateTerrainPipeline(ID3DBlob* vs, ID3DBlob* hs, ID3DBlob* ds, ID3DBlob* ps, bool wireframe) const
{
    // 頂点 (制御点) はグリッド座標 (x, z) だけ
    static const D3D12_INPUT_ELEMENT_DESC kInputLayout[] = {
        { "GRIDPOS", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };

    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = {};
    desc.pRootSignature = m_rootSignature.Get();
    desc.VS = d3d::Bytecode(vs);
    desc.HS = d3d::Bytecode(hs);  // ハルシェーダー
    desc.DS = d3d::Bytecode(ds);  // ドメインシェーダー
    desc.PS = d3d::Bytecode(ps);

    // ブレンド: ワイヤーフレームは半透明で重ねる
    D3D12_RENDER_TARGET_BLEND_DESC blend = {};
    blend.BlendEnable = wireframe ? TRUE : FALSE;
    blend.LogicOpEnable = FALSE;
    blend.SrcBlend = D3D12_BLEND_SRC_ALPHA;
    blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    blend.BlendOp = D3D12_BLEND_OP_ADD;
    blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlendAlpha = D3D12_BLEND_ZERO;
    blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    blend.LogicOp = D3D12_LOGIC_OP_NOOP;
    blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    desc.BlendState.AlphaToCoverageEnable = FALSE;
    desc.BlendState.IndependentBlendEnable = FALSE;
    for (D3D12_RENDER_TARGET_BLEND_DESC& rt : desc.BlendState.RenderTarget)
    {
        rt = blend;
    }
    desc.SampleMask = UINT_MAX;

    D3D12_RASTERIZER_DESC& raster = desc.RasterizerState;
    raster.FillMode = wireframe ? D3D12_FILL_MODE_WIREFRAME : D3D12_FILL_MODE_SOLID;
    raster.CullMode = wireframe ? D3D12_CULL_MODE_NONE : D3D12_CULL_MODE_BACK;
    raster.FrontCounterClockwise = FALSE;
    raster.DepthBias = wireframe ? -16 : 0;               // 同じ面に重ねるので、ワイヤーフレームを少し手前に出す
    raster.DepthBiasClamp = 0.0f;
    raster.SlopeScaledDepthBias = wireframe ? -1.5f : 0.0f;
    raster.DepthClipEnable = TRUE;
    raster.MultisampleEnable = FALSE;
    raster.AntialiasedLineEnable = FALSE;
    raster.ForcedSampleCount = 0;
    raster.ConservativeRaster = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;

    D3D12_DEPTH_STENCIL_DESC& depth = desc.DepthStencilState;
    depth.DepthEnable = TRUE;
    depth.DepthWriteMask = wireframe ? D3D12_DEPTH_WRITE_MASK_ZERO : D3D12_DEPTH_WRITE_MASK_ALL;
    depth.DepthFunc = wireframe ? D3D12_COMPARISON_FUNC_LESS_EQUAL : D3D12_COMPARISON_FUNC_LESS;
    depth.StencilEnable = FALSE;
    depth.StencilReadMask = D3D12_DEFAULT_STENCIL_READ_MASK;
    depth.StencilWriteMask = D3D12_DEFAULT_STENCIL_WRITE_MASK;
    const D3D12_DEPTH_STENCILOP_DESC stencilOp = { D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP,
                                                   D3D12_COMPARISON_FUNC_ALWAYS };
    depth.FrontFace = stencilOp;
    depth.BackFace = stencilOp;

    desc.InputLayout = { kInputLayout, _countof(kInputLayout) };
    desc.IBStripCutValue = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
    // ★ テッセレーションを使うときは、プリミティブトポロジーの種類を PATCH にする
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = kRenderTargetFormat;
    desc.DSVFormat = kDepthFormat;
    desc.SampleDesc.Count = 1;

    ComPtr<ID3D12PipelineState> pso;
    THROW_IF_FAILED(m_device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pso)));
    return pso;
}

void TerrainApp::ReloadShaders()
{
    try
    {
        WaitForGpu();  // 使用中の PSO を差し替えるので、GPU の処理完了を待つ
        CreatePipelineStates();
        SetNotice(L"シェーダーを再読み込みしました");
    }
    catch (const std::exception& e)
    {
        MessageBoxW(m_hwnd, Utf8ToWide(e.what()).c_str(), L"シェーダーの再読み込みに失敗しました", MB_OK | MB_ICONWARNING);
    }
}

void TerrainApp::UploadTerrainResources()
{
    // ---- 制御点 (グリッドの格子点) ----
    // 頂点にはグリッド座標 (整数値) だけを入れる。ワールド座標はシェーダーで計算する。
    const UINT vertsPerSide = kGridSize + 1;
    std::vector<XMFLOAT2> vertices;
    vertices.reserve(static_cast<size_t>(vertsPerSide) * vertsPerSide);
    for (UINT z = 0; z < vertsPerSide; ++z)
    {
        for (UINT x = 0; x < vertsPerSide; ++x)
        {
            vertices.push_back({ static_cast<float>(x), static_cast<float>(z) });
        }
    }

    // ---- インデックス: 1 パッチ = 制御点 4 つ ----
    //   並び順は (x, z), (x+1, z), (x, z+1), (x+1, z+1)。
    //   HS / DS では、これを uv = (0,0), (1,0), (0,1), (1,1) の角として扱う。
    std::vector<uint32_t> indices;
    indices.reserve(static_cast<size_t>(kGridSize) * kGridSize * 4);
    for (UINT z = 0; z < kGridSize; ++z)
    {
        for (UINT x = 0; x < kGridSize; ++x)
        {
            const uint32_t i0 = z * vertsPerSide + x;
            indices.push_back(i0);
            indices.push_back(i0 + 1);
            indices.push_back(i0 + vertsPerSide);
            indices.push_back(i0 + vertsPerSide + 1);
        }
    }
    m_indexCount = static_cast<UINT>(indices.size());

    // ---- 高さマップテクスチャ (ミップマップ付き, R32_FLOAT) ----
    const std::vector<HeightMap::MipLevel> mips = m_heightMap.BuildMipChain();
    const UINT mipCount = static_cast<UINT>(mips.size());

    const D3D12_HEAP_PROPERTIES defaultHeap = d3d::HeapProperties(D3D12_HEAP_TYPE_DEFAULT);
    const D3D12_HEAP_PROPERTIES uploadHeap = d3d::HeapProperties(D3D12_HEAP_TYPE_UPLOAD);

    const D3D12_RESOURCE_DESC textureDesc = d3d::Texture2DDesc(DXGI_FORMAT_R32_FLOAT, m_heightMap.Width(), m_heightMap.Height(),
                                                               static_cast<UINT16>(mipCount));
    THROW_IF_FAILED(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &textureDesc, D3D12_RESOURCE_STATE_COPY_DEST,
                                                      nullptr, IID_PPV_ARGS(&m_heightTexture)));
    m_heightTexture->SetName(L"Height Map");

    std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints(mipCount);
    std::vector<UINT> rowCounts(mipCount);
    std::vector<UINT64> rowSizes(mipCount);
    UINT64 textureUploadSize = 0;
    m_device->GetCopyableFootprints(&textureDesc, 0, mipCount, 0, footprints.data(), rowCounts.data(), rowSizes.data(), &textureUploadSize);

    // ---- アップロードバッファ (テクスチャ + 頂点 + インデックスをまとめて置く) ----
    const UINT64 vertexBytes = vertices.size() * sizeof(XMFLOAT2);
    const UINT64 indexBytes = indices.size() * sizeof(uint32_t);
    const UINT64 vertexOffset = d3d::AlignUp(textureUploadSize, 256);
    const UINT64 indexOffset = d3d::AlignUp(vertexOffset + vertexBytes, 256);
    const UINT64 uploadSize = indexOffset + indexBytes;

    ComPtr<ID3D12Resource> upload;
    const D3D12_RESOURCE_DESC uploadDesc = d3d::BufferDesc(uploadSize);
    THROW_IF_FAILED(m_device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &uploadDesc, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                      nullptr, IID_PPV_ARGS(&upload)));

    uint8_t* mapped = nullptr;
    const D3D12_RANGE noRead = { 0, 0 };
    THROW_IF_FAILED(upload->Map(0, &noRead, reinterpret_cast<void**>(&mapped)));
    for (UINT m = 0; m < mipCount; ++m)
    {
        const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& fp = footprints[m];
        for (UINT row = 0; row < rowCounts[m]; ++row)
        {
            std::memcpy(mapped + fp.Offset + static_cast<UINT64>(row) * fp.Footprint.RowPitch,
                        mips[m].texels.data() + static_cast<size_t>(row) * mips[m].width,
                        static_cast<size_t>(rowSizes[m]));
        }
    }
    std::memcpy(mapped + vertexOffset, vertices.data(), static_cast<size_t>(vertexBytes));
    std::memcpy(mapped + indexOffset, indices.data(), static_cast<size_t>(indexBytes));
    upload->Unmap(0, nullptr);

    // ---- GPU 側のバッファ ----
    const D3D12_RESOURCE_DESC vertexDesc = d3d::BufferDesc(vertexBytes);
    THROW_IF_FAILED(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &vertexDesc, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                      IID_PPV_ARGS(&m_vertexBuffer)));
    m_vertexBuffer->SetName(L"Control Points");
    const D3D12_RESOURCE_DESC indexDesc = d3d::BufferDesc(indexBytes);
    THROW_IF_FAILED(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &indexDesc, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                      IID_PPV_ARGS(&m_indexBuffer)));
    m_indexBuffer->SetName(L"Patch Indices");

    // ---- コピーコマンドを記録して実行 ----
    FrameResource& frame = m_frames[m_frameIndex];
    THROW_IF_FAILED(frame.commandAllocator->Reset());
    THROW_IF_FAILED(m_commandList->Reset(frame.commandAllocator.Get(), nullptr));

    for (UINT m = 0; m < mipCount; ++m)
    {
        D3D12_TEXTURE_COPY_LOCATION dst = {};
        dst.pResource = m_heightTexture.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst.SubresourceIndex = m;

        D3D12_TEXTURE_COPY_LOCATION src = {};
        src.pResource = upload.Get();
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint = footprints[m];

        m_commandList->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }

    const D3D12_RESOURCE_BARRIER toCopyDest[] = {
        d3d::Transition(m_vertexBuffer.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST),
        d3d::Transition(m_indexBuffer.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST),
    };
    m_commandList->ResourceBarrier(_countof(toCopyDest), toCopyDest);
    m_commandList->CopyBufferRegion(m_vertexBuffer.Get(), 0, upload.Get(), vertexOffset, vertexBytes);
    m_commandList->CopyBufferRegion(m_indexBuffer.Get(), 0, upload.Get(), indexOffset, indexBytes);

    const D3D12_RESOURCE_BARRIER toReadable[] = {
        // 高さマップは VS / DS (非ピクセルシェーダー) と PS の両方から読む
        d3d::Transition(m_heightTexture.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        d3d::Transition(m_vertexBuffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER),
        d3d::Transition(m_indexBuffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_INDEX_BUFFER),
    };
    m_commandList->ResourceBarrier(_countof(toReadable), toReadable);

    THROW_IF_FAILED(m_commandList->Close());
    ID3D12CommandList* lists[] = { m_commandList.Get() };
    m_commandQueue->ExecuteCommandLists(_countof(lists), lists);
    WaitForGpu();  // コピー完了を待ってからアップロードバッファを解放する

    // ---- ビュー ----
    m_vertexBufferView.BufferLocation = m_vertexBuffer->GetGPUVirtualAddress();
    m_vertexBufferView.SizeInBytes = static_cast<UINT>(vertexBytes);
    m_vertexBufferView.StrideInBytes = sizeof(XMFLOAT2);

    m_indexBufferView.BufferLocation = m_indexBuffer->GetGPUVirtualAddress();
    m_indexBufferView.SizeInBytes = static_cast<UINT>(indexBytes);
    m_indexBufferView.Format = DXGI_FORMAT_R32_UINT;

    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Format = DXGI_FORMAT_R32_FLOAT;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Texture2D.MostDetailedMip = 0;
    srvDesc.Texture2D.MipLevels = mipCount;
    m_device->CreateShaderResourceView(m_heightTexture.Get(), &srvDesc, m_srvHeap->GetCPUDescriptorHandleForHeapStart());
}

// =============================================================================
// 更新
// =============================================================================
void TerrainApp::Update(float deltaSeconds)
{
    const float dt = std::clamp(deltaSeconds, 0.0f, 0.1f);
    m_time += dt;
    m_noticeTimer = std::max(m_noticeTimer - dt, 0.0f);

    if (m_autoFly)
    {
        UpdateAutoFly(dt, false);
    }
    else
    {
        UpdateFreeCamera(dt);
    }

    // 地面にめり込まないようにする
    const float minY = GroundHeight(m_camera.position.x, m_camera.position.z) + 2.0f;
    m_camera.position.y = std::max(m_camera.position.y, minY);
}

void TerrainApp::UpdateAutoFly(float dt, bool snap)
{
    // 地形の中心の周りを反時計回りに飛ぶ
    m_autoFlyAngle += dt * 0.05f;
    const float a = m_autoFlyAngle;
    const float radius = kTerrainWorldSize * 0.3f;
    const float x = std::cos(a) * radius;
    const float z = std::sin(a) * radius;
    const float dirX = -std::sin(a);  // 進行方向
    const float dirZ = std::cos(a);

    // 少し先まで地面の高さを調べ、山にぶつからない高度を保つ
    float ground = 0.0f;
    for (int i = 0; i <= 6; ++i)
    {
        const float d = static_cast<float>(i) * 40.0f;
        ground = std::max(ground, GroundHeight(x + dirX * d, z + dirZ * d));
    }
    const float targetY = ground + 90.0f;
    const float targetYaw = std::atan2(dirX, dirZ) - 0.45f;  // 進行方向から少し内側 (地形の中心側) を向く
    const float targetPitch = -0.3f;

    if (snap)
    {
        m_camera.position = { x, targetY, z };
        m_camera.yaw = targetYaw;
        m_camera.pitch = targetPitch;
        return;
    }

    const float k = 1.0f - std::exp(-dt * 1.5f);
    m_camera.position.x += (x - m_camera.position.x) * k;
    m_camera.position.y += (targetY - m_camera.position.y) * k;
    m_camera.position.z += (z - m_camera.position.z) * k;
    m_camera.yaw = WrapAngle(m_camera.yaw + WrapAngle(targetYaw - m_camera.yaw) * k);
    m_camera.pitch += (targetPitch - m_camera.pitch) * k;
}

void TerrainApp::UpdateFreeCamera(float dt)
{
    const XMVECTOR forward = m_camera.Forward();
    const XMVECTOR right = m_camera.Right();
    const XMVECTOR up = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);

    XMVECTOR move = XMVectorZero();
    if (m_keys['W']) move = XMVectorAdd(move, forward);
    if (m_keys['S']) move = XMVectorSubtract(move, forward);
    if (m_keys['D']) move = XMVectorAdd(move, right);
    if (m_keys['A']) move = XMVectorSubtract(move, right);
    if (m_keys['E']) move = XMVectorAdd(move, up);
    if (m_keys['Q']) move = XMVectorSubtract(move, up);

    if (XMVectorGetX(XMVector3LengthSq(move)) > 0.0f)
    {
        const float speed = m_moveSpeed * (m_keys[VK_SHIFT] ? 4.0f : 1.0f);
        const XMVECTOR position = XMVectorAdd(XMLoadFloat3(&m_camera.position), XMVectorScale(XMVector3Normalize(move), speed * dt));
        XMStoreFloat3(&m_camera.position, position);
    }
}

float TerrainApp::GroundHeight(float x, float z) const
{
    const float u = (x + kTerrainWorldSize * 0.5f) / kTerrainWorldSize;
    const float v = (z + kTerrainWorldSize * 0.5f) / kTerrainWorldSize;
    return std::max(m_heightMap.SampleBilinear(u, v), kSeaLevel) * m_heightScale;
}

void TerrainApp::UpdateFrameConstants()
{
    const float aspect = static_cast<float>(m_width) / static_cast<float>(m_height);
    const XMMATRIX view = m_camera.ViewMatrix();
    const XMMATRIX proj = XMMatrixPerspectiveFovLH(kFovY, aspect, kNearZ, kFarZ);
    const XMMATRIX viewProj = XMMatrixMultiply(view, proj);

    // LOD 計算とカリングに使うカメラ。固定中は更新しない
    if (!m_lodFrozen)
    {
        m_lodCameraPos = m_camera.position;
        XMStoreFloat4x4(&m_lodViewProj, viewProj);
    }

    FrameConstants c = {};
    XMStoreFloat4x4(&c.viewProj, XMMatrixTranspose(viewProj));  // HLSL 側は列優先で読むので転置して渡す
    ExtractFrustumPlanes(XMLoadFloat4x4(&m_lodViewProj), c.frustumPlanes);
    c.cameraPos = m_camera.position;
    c.heightScale = m_heightScale;
    c.lodCameraPos = m_lodCameraPos;
    c.projScale = 0.5f * static_cast<float>(m_height) / std::tan(kFovY * 0.5f);  // 距離 1 の物体の 1 単位が何ピクセルになるか
    c.terrainOrigin = { -kTerrainWorldSize * 0.5f, -kTerrainWorldSize * 0.5f };
    c.patchSize = kPatchWorldSize;
    c.gridSize = static_cast<float>(kGridSize);
    c.tessMode = static_cast<uint32_t>(m_tessMode);
    c.uniformTessFactor = m_uniformTessFactor;
    c.targetEdgePixels = m_targetEdgePixels;
    c.maxTessFactor = kMaxTessFactor;
    c.cullEnabled = m_cullEnabled ? 1u : 0u;
    c.colorMode = static_cast<uint32_t>(m_colorMode);
    c.displayMode = static_cast<uint32_t>(m_displayMode);
    c.seaLevel = kSeaLevel;
    XMStoreFloat3(&c.sunDirection, XMVector3Normalize(XMVectorSet(-0.55f, 0.45f, 0.70f, 0.0f)));
    c.time = m_time;
    c.heightTexelSize = { 1.0f / static_cast<float>(m_heightMap.Width()), 1.0f / static_cast<float>(m_heightMap.Height()) };
    c.worldPerTexel = { kTerrainWorldSize / static_cast<float>(m_heightMap.Width() - 1),
                        kTerrainWorldSize / static_cast<float>(m_heightMap.Height() - 1) };

    if (m_displayMode == DisplayMode::Wireframe)
    {
        c.wireColor = { 0.25f, 0.85f, 0.40f, 1.0f };
        c.fogColor = { kWireBackground[0], kWireBackground[1], kWireBackground[2], kFogDensity };
    }
    else
    {
        c.wireColor = { 0.0f, 0.0f, 0.0f, 0.45f };
        c.fogColor = { kSkyColor[0], kSkyColor[1], kSkyColor[2], kFogDensity };
    }

    std::memcpy(m_constantBufferData + m_constantBufferStride * m_frameIndex, &c, sizeof(c));
}

// =============================================================================
// 描画
// =============================================================================
void TerrainApp::Render()
{
    if (m_minimized)
    {
        return;
    }

    FrameResource& frame = m_frames[m_frameIndex];

    // このフレームのスロットを前回使ったコマンドは完了済み (MoveToNextFrame で待機している) なので、
    // その時に計測したクエリの結果を読み出せる
    if (frame.hasQueryResults)
    {
        ReadQueryResults(m_frameIndex);
    }

    UpdateFrameConstants();

    const PipelineSet& pipelines = m_pipelines[m_partitioning];
    THROW_IF_FAILED(frame.commandAllocator->Reset());
    THROW_IF_FAILED(m_commandList->Reset(frame.commandAllocator.Get(), pipelines.solid.Get()));
    ID3D12GraphicsCommandList* cmd = m_commandList.Get();

    cmd->SetGraphicsRootSignature(m_rootSignature.Get());
    ID3D12DescriptorHeap* heaps[] = { m_srvHeap.Get() };
    cmd->SetDescriptorHeaps(_countof(heaps), heaps);
    cmd->SetGraphicsRootConstantBufferView(0, m_constantBuffer->GetGPUVirtualAddress() + m_constantBufferStride * m_frameIndex);
    cmd->SetGraphicsRootDescriptorTable(1, m_srvHeap->GetGPUDescriptorHandleForHeapStart());
    cmd->RSSetViewports(1, &m_viewport);
    cmd->RSSetScissorRects(1, &m_scissorRect);

    ID3D12Resource* backBuffer = m_renderTargets[m_frameIndex].Get();
    const D3D12_RESOURCE_BARRIER toRenderTarget = d3d::Transition(backBuffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    cmd->ResourceBarrier(1, &toRenderTarget);

    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = CurrentRenderTargetView();
    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = m_dsvHeap->GetCPUDescriptorHandleForHeapStart();
    cmd->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
    cmd->ClearRenderTargetView(rtv, m_displayMode == DisplayMode::Wireframe ? kWireBackground : kSkyColor, 0, nullptr);
    cmd->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);

    // ★ テッセレーションでは「制御点パッチ」を描画する (ここでは制御点 4 つの四角形パッチ)
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST);
    cmd->IASetVertexBuffers(0, 1, &m_vertexBufferView);
    cmd->IASetIndexBuffer(&m_indexBufferView);

    const UINT timestampIndex = m_frameIndex * 2;
    cmd->EndQuery(m_timestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, timestampIndex);

    // 1 回目の描画でパイプライン統計 (HS / DS の起動回数、生成された三角形の数) を計測する
    cmd->BeginQuery(m_pipelineStatsHeap.Get(), D3D12_QUERY_TYPE_PIPELINE_STATISTICS, m_frameIndex);
    if (m_displayMode == DisplayMode::Wireframe)
    {
        cmd->SetPipelineState(pipelines.wireframe.Get());
    }
    cmd->DrawIndexedInstanced(m_indexCount, 1, 0, 0, 0);
    cmd->EndQuery(m_pipelineStatsHeap.Get(), D3D12_QUERY_TYPE_PIPELINE_STATISTICS, m_frameIndex);

    // ソリッド + ワイヤーフレーム: 同じ地形をワイヤーフレームでもう一度描いて重ねる
    if (m_displayMode == DisplayMode::SolidWireframe)
    {
        cmd->SetPipelineState(pipelines.wireframe.Get());
        cmd->DrawIndexedInstanced(m_indexCount, 1, 0, 0, 0);
    }

    cmd->EndQuery(m_timestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, timestampIndex + 1);
    cmd->ResolveQueryData(m_pipelineStatsHeap.Get(), D3D12_QUERY_TYPE_PIPELINE_STATISTICS, m_frameIndex, 1,
                          m_queryReadbackBuffer.Get(), StatsOffset(m_frameIndex));
    cmd->ResolveQueryData(m_timestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, timestampIndex, 2,
                          m_queryReadbackBuffer.Get(), TimestampOffset(m_frameIndex));

    // スクリーンショット: バックバッファをリードバックバッファにコピーする
    ComPtr<ID3D12Resource> screenshotBuffer;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT screenshotFootprint = {};
    if (m_screenshotRequested)
    {
        m_screenshotRequested = false;
        const D3D12_RESOURCE_DESC backBufferDesc = backBuffer->GetDesc();
        UINT64 totalBytes = 0;
        m_device->GetCopyableFootprints(&backBufferDesc, 0, 1, 0, &screenshotFootprint, nullptr, nullptr, &totalBytes);

        const D3D12_HEAP_PROPERTIES heap = d3d::HeapProperties(D3D12_HEAP_TYPE_READBACK);
        const D3D12_RESOURCE_DESC bufferDesc = d3d::BufferDesc(totalBytes);
        THROW_IF_FAILED(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bufferDesc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                          IID_PPV_ARGS(&screenshotBuffer)));

        const D3D12_RESOURCE_BARRIER toCopySource = d3d::Transition(backBuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        cmd->ResourceBarrier(1, &toCopySource);

        D3D12_TEXTURE_COPY_LOCATION dst = {};
        dst.pResource = screenshotBuffer.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = screenshotFootprint;
        D3D12_TEXTURE_COPY_LOCATION src = {};
        src.pResource = backBuffer;
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        src.SubresourceIndex = 0;
        cmd->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);

        const D3D12_RESOURCE_BARRIER toPresent = d3d::Transition(backBuffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
        cmd->ResourceBarrier(1, &toPresent);
    }
    else
    {
        const D3D12_RESOURCE_BARRIER toPresent = d3d::Transition(backBuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        cmd->ResourceBarrier(1, &toPresent);
    }

    THROW_IF_FAILED(cmd->Close());
    ID3D12CommandList* lists[] = { cmd };
    m_commandQueue->ExecuteCommandLists(_countof(lists), lists);
    frame.hasQueryResults = true;

    if (screenshotBuffer)
    {
        WaitForGpu();
        SaveScreenshot(screenshotBuffer.Get(), screenshotFootprint);
    }

    THROW_IF_FAILED(m_swapChain->Present(1, 0));
    MoveToNextFrame();
}

void TerrainApp::ReadQueryResults(UINT frameIndex)
{
    const D3D12_RANGE readRange = { 0, static_cast<SIZE_T>(TimestampOffset(FrameCount)) };
    void* mapped = nullptr;
    THROW_IF_FAILED(m_queryReadbackBuffer->Map(0, &readRange, &mapped));
    const uint8_t* bytes = static_cast<const uint8_t*>(mapped);

    std::memcpy(&m_lastStats, bytes + StatsOffset(frameIndex), sizeof(m_lastStats));
    UINT64 timestamps[2] = {};
    std::memcpy(timestamps, bytes + TimestampOffset(frameIndex), sizeof(timestamps));

    const D3D12_RANGE noWrite = { 0, 0 };
    m_queryReadbackBuffer->Unmap(0, &noWrite);

    if (timestamps[1] > timestamps[0])
    {
        const double ms = static_cast<double>(timestamps[1] - timestamps[0]) * 1000.0 / static_cast<double>(m_timestampFrequency);
        m_gpuTimeMs = (m_gpuTimeMs == 0.0) ? ms : m_gpuTimeMs * 0.9 + ms * 0.1;  // 表示がちらつかないよう平滑化
    }
}

void TerrainApp::SaveScreenshot(ID3D12Resource* readbackBuffer, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint)
{
    const UINT width = footprint.Footprint.Width;
    const UINT height = footprint.Footprint.Height;
    const UINT rowPitch = footprint.Footprint.RowPitch;

    void* mapped = nullptr;
    const D3D12_RANGE readRange = { 0, static_cast<SIZE_T>(rowPitch) * height };
    THROW_IF_FAILED(readbackBuffer->Map(0, &readRange, &mapped));

    try
    {
        const std::filesystem::path dir = std::filesystem::current_path() / L"Screenshots";
        std::filesystem::create_directories(dir);

        SYSTEMTIME time = {};
        GetLocalTime(&time);
        wchar_t fileName[64];
        swprintf_s(fileName, L"screenshot_%04u%02u%02u_%02u%02u%02u_%03u.png", time.wYear, time.wMonth, time.wDay, time.wHour,
                   time.wMinute, time.wSecond, time.wMilliseconds);
        const std::filesystem::path path = dir / fileName;

        ImageIO::SavePngFromRgba8(path.wstring(), width, height, static_cast<const uint8_t*>(mapped), rowPitch);
        SetNotice(L"保存しました: " + path.wstring());
    }
    catch (const std::exception& e)
    {
        SetNotice(L"スクリーンショットの保存に失敗しました: " + Utf8ToWide(e.what()));
    }

    const D3D12_RANGE noWrite = { 0, 0 };
    readbackBuffer->Unmap(0, &noWrite);
}

// =============================================================================
// CPU / GPU 同期
// =============================================================================
void TerrainApp::WaitForGpu()
{
    const UINT64 value = m_nextFenceValue++;
    THROW_IF_FAILED(m_commandQueue->Signal(m_fence.Get(), value));
    if (m_fence->GetCompletedValue() < value)
    {
        THROW_IF_FAILED(m_fence->SetEventOnCompletion(value, m_fenceEvent));
        WaitForSingleObjectEx(m_fenceEvent, INFINITE, FALSE);
    }
}

void TerrainApp::MoveToNextFrame()
{
    // 今のフレームのコマンドが終わったら、フェンスがこの値になる
    const UINT64 value = m_nextFenceValue++;
    THROW_IF_FAILED(m_commandQueue->Signal(m_fence.Get(), value));
    m_frames[m_frameIndex].fenceValue = value;

    // 次に使うバックバッファのスロットが、前回使われたときの処理を終えているか確認する
    m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
    const UINT64 waitValue = m_frames[m_frameIndex].fenceValue;
    if (m_fence->GetCompletedValue() < waitValue)
    {
        THROW_IF_FAILED(m_fence->SetEventOnCompletion(waitValue, m_fenceEvent));
        WaitForSingleObjectEx(m_fenceEvent, INFINITE, FALSE);
    }
}

void TerrainApp::Resize(UINT width, UINT height)
{
    if (width == 0 || height == 0)
    {
        m_minimized = true;
        return;
    }
    m_minimized = false;

    if (!m_swapChain || (width == m_width && height == m_height))
    {
        return;
    }

    WaitForGpu();
    for (ComPtr<ID3D12Resource>& renderTarget : m_renderTargets)
    {
        renderTarget.Reset();
    }
    m_depthBuffer.Reset();

    DXGI_SWAP_CHAIN_DESC1 desc = {};
    THROW_IF_FAILED(m_swapChain->GetDesc1(&desc));
    THROW_IF_FAILED(m_swapChain->ResizeBuffers(FrameCount, width, height, desc.Format, desc.Flags));

    m_width = width;
    m_height = height;
    m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
    CreateSizeDependentResources();
}

// =============================================================================
// 入力
// =============================================================================
void TerrainApp::OnKeyDown(WPARAM key, bool isRepeat)
{
    if (key < m_keys.size())
    {
        m_keys[key] = true;
    }

    // 押しっぱなしで連続して効くキー
    switch (key)
    {
    case 'W':
    case 'A':
    case 'S':
    case 'D':
    case 'Q':
    case 'E':
        m_autoFly = false;  // 手動で動かし始めたら自動飛行を止める
        return;
    case VK_ADD:
    case VK_OEM_PLUS:
        AdjustTessellation(+1);
        return;
    case VK_SUBTRACT:
    case VK_OEM_MINUS:
        AdjustTessellation(-1);
        return;
    case VK_PRIOR:
        m_heightScale = std::min(m_heightScale * 1.1f, 1500.0f);
        return;
    case VK_NEXT:
        m_heightScale = std::max(m_heightScale / 1.1f, 20.0f);
        return;
    default:
        break;
    }

    if (isRepeat)
    {
        return;  // 以下は切り替え操作なので、キーリピートは無視する
    }

    switch (key)
    {
    case VK_SPACE:
        m_autoFly = !m_autoFly;
        if (m_autoFly)
        {
            m_autoFlyAngle = std::atan2(m_camera.position.z, m_camera.position.x);  // 今いる方角から飛行を再開する
        }
        break;
    case VK_TAB:
        m_displayMode = static_cast<DisplayMode>((static_cast<uint32_t>(m_displayMode) + 1) % 3);
        break;
    case 'T':
        m_tessMode = (m_tessMode == TessMode::Adaptive) ? TessMode::Uniform : TessMode::Adaptive;
        break;
    case '1':
    case '2':
    case '3':
    case '4':
        m_partitioning = static_cast<UINT>(key - '1');
        break;
    case VK_NUMPAD1:
    case VK_NUMPAD2:
    case VK_NUMPAD3:
    case VK_NUMPAD4:
        m_partitioning = static_cast<UINT>(key - VK_NUMPAD1);
        break;
    case 'C':
        m_cullEnabled = !m_cullEnabled;
        break;
    case 'V':
        m_colorMode = (m_colorMode == ColorMode::Terrain) ? ColorMode::TessFactor : ColorMode::Terrain;
        break;
    case 'F':
        m_lodFrozen = !m_lodFrozen;
        break;
    case 'R':
        ReloadShaders();
        break;
    case 'P':
        m_screenshotRequested = true;
        break;
    default:
        break;
    }
}

void TerrainApp::OnKeyUp(WPARAM key)
{
    if (key < m_keys.size())
    {
        m_keys[key] = false;
    }
}

void TerrainApp::OnMouseDown(int x, int y)
{
    m_dragging = true;
    m_lastMouse = { x, y };
}

void TerrainApp::OnMouseUp()
{
    m_dragging = false;
}

void TerrainApp::OnMouseMove(int x, int y)
{
    if (!m_dragging)
    {
        return;
    }
    const int dx = x - m_lastMouse.x;
    const int dy = y - m_lastMouse.y;
    m_lastMouse = { x, y };
    if (dx == 0 && dy == 0)
    {
        return;
    }

    m_autoFly = false;
    constexpr float kSensitivity = 0.004f;
    m_camera.yaw = WrapAngle(m_camera.yaw + static_cast<float>(dx) * kSensitivity);
    m_camera.pitch = std::clamp(m_camera.pitch - static_cast<float>(dy) * kSensitivity, -1.5f, 1.5f);
}

void TerrainApp::OnMouseWheel(int wheelDelta)
{
    m_moveSpeed = std::clamp(m_moveSpeed * std::pow(1.2f, static_cast<float>(wheelDelta) / WHEEL_DELTA), 10.0f, 3000.0f);
    wchar_t text[64];
    swprintf_s(text, L"移動速度 %.0f", m_moveSpeed);
    SetNotice(text);
}

void TerrainApp::OnFocusLost()
{
    m_keys.fill(false);
    m_dragging = false;
}

void TerrainApp::AdjustTessellation(int direction)
{
    constexpr float kStep = 1.15f;
    if (m_tessMode == TessMode::Adaptive)
    {
        // 目標の辺の長さ (px) を小さくするほど細かく分割される
        m_targetEdgePixels = std::clamp(direction > 0 ? m_targetEdgePixels / kStep : m_targetEdgePixels * kStep, 2.0f, 64.0f);
    }
    else
    {
        m_uniformTessFactor = std::clamp(direction > 0 ? m_uniformTessFactor * kStep : m_uniformTessFactor / kStep, 1.0f, kMaxTessFactor);
    }
}

// =============================================================================
// その他
// =============================================================================
std::wstring TerrainApp::BuildStatusText(float fps) const
{
    wchar_t tess[64];
    if (m_tessMode == TessMode::Adaptive)
    {
        swprintf_s(tess, L"Adaptive %.1fpx", m_targetEdgePixels);
    }
    else
    {
        swprintf_s(tess, L"Uniform x%.1f", m_uniformTessFactor);
    }

    wchar_t text[512];
    swprintf_s(text, L"DX12 Hull Shader Terrain | %.0f fps | GPU %.2f ms | %s | %s | Cull %s%s | HS %s  DS %s  Tri %s",
               fps, m_gpuTimeMs, tess, kPartitioningLabels[m_partitioning], m_cullEnabled ? L"ON" : L"OFF",
               m_lodFrozen ? L" | LOD FROZEN" : L"", FormatCount(m_lastStats.HSInvocations).c_str(),
               FormatCount(m_lastStats.DSInvocations).c_str(), FormatCount(m_lastStats.CInvocations).c_str());

    std::wstring result = text;
    result += (m_noticeTimer > 0.0f) ? L" | " + m_notice : L" | F1: Help";
    return result;
}

void TerrainApp::SetNotice(const std::wstring& text)
{
    m_notice = text;
    m_noticeTimer = 4.0f;
}

D3D12_CPU_DESCRIPTOR_HANDLE TerrainApp::CurrentRenderTargetView() const
{
    D3D12_CPU_DESCRIPTOR_HANDLE handle = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(m_frameIndex) * m_rtvDescriptorSize;
    return handle;
}

UINT64 TerrainApp::StatsOffset(UINT frameIndex)
{
    return static_cast<UINT64>(frameIndex) * sizeof(D3D12_QUERY_DATA_PIPELINE_STATISTICS);
}

UINT64 TerrainApp::TimestampOffset(UINT frameIndex)
{
    // パイプライン統計の後ろに、フレームごとに 2 つずつタイムスタンプを並べる
    return StatsOffset(FrameCount) + static_cast<UINT64>(frameIndex) * 2 * sizeof(UINT64);
}
