// =============================================================================
// TerrainApp.h
//   ハルシェーダー / ドメインシェーダーによるテッセレーションで地形を描画するアプリ本体
// =============================================================================
#pragma once

#include "Camera.h"
#include "D3DHelpers.h"
#include "HeightMap.h"

#include <DirectXMath.h>

#include <array>
#include <filesystem>
#include <string>

class TerrainApp
{
public:
    TerrainApp(HWND hwnd, std::wstring heightMapPath);
    ~TerrainApp();

    TerrainApp(const TerrainApp&) = delete;
    TerrainApp& operator=(const TerrainApp&) = delete;

    void Initialize(UINT width, UINT height);
    void Update(float deltaSeconds);
    void Render();
    void Resize(UINT width, UINT height);

    // 入力
    void OnKeyDown(WPARAM key, bool isRepeat);
    void OnKeyUp(WPARAM key);
    void OnMouseDown(int x, int y);
    void OnMouseUp();
    void OnMouseMove(int x, int y);
    void OnMouseWheel(int wheelDelta);
    void OnFocusLost();

    bool IsPaused() const { return m_minimized; }  // 最小化中は描画しない (windowsx.h の IsMinimized マクロと衝突しない名前にしている)
    std::wstring BuildStatusText(float fps) const;
    const std::wstring& AdapterName() const { return m_adapterName; }
    const std::wstring& HeightMapLabel() const { return m_heightMapLabel; }

private:
    static constexpr UINT FrameCount = 2;         // ダブルバッファリング
    static constexpr UINT PartitioningCount = 4;  // integer / fractional_even / fractional_odd / pow2

    enum class TessMode : uint32_t { Uniform = 0, Adaptive = 1 };
    enum class DisplayMode : uint32_t { Solid = 0, SolidWireframe = 1, Wireframe = 2 };
    enum class ColorMode : uint32_t { Terrain = 0, TessFactor = 1 };

    // フレームごと (バックバッファごと) に持つリソース
    struct FrameResource
    {
        ComPtr<ID3D12CommandAllocator> commandAllocator;
        UINT64 fenceValue = 0;
        bool hasQueryResults = false;
    };

    // 分割モード (partitioning) ごとの PSO
    struct PipelineSet
    {
        ComPtr<ID3D12PipelineState> solid;
        ComPtr<ID3D12PipelineState> wireframe;
    };

    // --- 初期化 ---
    void LoadHeightMap();
    void CreateDevice();
    void CreateCommandObjects();
    void CreateSwapChain();
    void CreateDescriptorHeaps();
    void CreateSizeDependentResources();
    void CreateConstantBuffer();
    void CreateQueryObjects();
    void CreateRootSignature();
    void CreatePipelineStates();
    void UploadTerrainResources();
    ComPtr<ID3D12PipelineState> CreateTerrainPipeline(ID3DBlob* vs, ID3DBlob* hs, ID3DBlob* ds, ID3DBlob* ps, bool wireframe) const;
    void ReloadShaders();

    // --- 毎フレーム ---
    void UpdateAutoFly(float dt, bool snap);
    void UpdateFreeCamera(float dt);
    void UpdateFrameConstants();
    void ReadQueryResults(UINT frameIndex);
    void SaveScreenshot(ID3D12Resource* readbackBuffer, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint);

    // --- CPU/GPU 同期 ---
    void WaitForGpu();
    void MoveToNextFrame();

    // --- その他 ---
    void AdjustTessellation(int direction);
    float GroundHeight(float x, float z) const;
    void SetNotice(const std::wstring& text);
    D3D12_CPU_DESCRIPTOR_HANDLE CurrentRenderTargetView() const;
    static UINT64 StatsOffset(UINT frameIndex);
    static UINT64 TimestampOffset(UINT frameIndex);

    HWND m_hwnd = nullptr;
    UINT m_width = 1;
    UINT m_height = 1;
    bool m_minimized = false;

    // 高さマップ (CPU 側)
    std::wstring m_heightMapPath;
    std::wstring m_heightMapLabel;
    HeightMap m_heightMap;

    // D3D12 の基本オブジェクト
    ComPtr<IDXGIFactory6> m_factory;
    ComPtr<ID3D12Device> m_device;
    ComPtr<ID3D12CommandQueue> m_commandQueue;
    ComPtr<ID3D12GraphicsCommandList> m_commandList;
    ComPtr<IDXGISwapChain3> m_swapChain;
    std::array<ComPtr<ID3D12Resource>, FrameCount> m_renderTargets;
    ComPtr<ID3D12Resource> m_depthBuffer;
    ComPtr<ID3D12DescriptorHeap> m_rtvHeap;
    ComPtr<ID3D12DescriptorHeap> m_dsvHeap;
    ComPtr<ID3D12DescriptorHeap> m_srvHeap;
    UINT m_rtvDescriptorSize = 0;
    D3D12_VIEWPORT m_viewport = {};
    D3D12_RECT m_scissorRect = {};
    std::wstring m_adapterName;

    // 同期
    std::array<FrameResource, FrameCount> m_frames;
    UINT m_frameIndex = 0;
    ComPtr<ID3D12Fence> m_fence;
    UINT64 m_nextFenceValue = 1;
    HANDLE m_fenceEvent = nullptr;

    // パイプライン
    std::filesystem::path m_shaderDirectory;
    ComPtr<ID3D12RootSignature> m_rootSignature;
    std::array<PipelineSet, PartitioningCount> m_pipelines;

    // 地形リソース
    ComPtr<ID3D12Resource> m_vertexBuffer;
    ComPtr<ID3D12Resource> m_indexBuffer;
    ComPtr<ID3D12Resource> m_heightTexture;
    D3D12_VERTEX_BUFFER_VIEW m_vertexBufferView = {};
    D3D12_INDEX_BUFFER_VIEW m_indexBufferView = {};
    UINT m_indexCount = 0;

    // 定数バッファ (フレームごとの領域を持つアップロードバッファ。Map したままにする)
    ComPtr<ID3D12Resource> m_constantBuffer;
    uint8_t* m_constantBufferData = nullptr;
    UINT64 m_constantBufferStride = 0;

    // GPU 計測 (パイプライン統計とタイムスタンプ)
    ComPtr<ID3D12QueryHeap> m_pipelineStatsHeap;
    ComPtr<ID3D12QueryHeap> m_timestampHeap;
    ComPtr<ID3D12Resource> m_queryReadbackBuffer;
    UINT64 m_timestampFrequency = 1;
    D3D12_QUERY_DATA_PIPELINE_STATISTICS m_lastStats = {};
    double m_gpuTimeMs = 0.0;

    // カメラと入力
    Camera m_camera;
    bool m_autoFly = true;
    float m_autoFlyAngle = 0.6f;
    float m_moveSpeed = 120.0f;
    std::array<bool, 256> m_keys = {};
    bool m_dragging = false;
    POINT m_lastMouse = {};

    // 表示・テッセレーションの設定
    TessMode m_tessMode = TessMode::Adaptive;
    DisplayMode m_displayMode = DisplayMode::SolidWireframe;
    ColorMode m_colorMode = ColorMode::Terrain;
    UINT m_partitioning = 2;  // fractional_odd
    float m_uniformTessFactor = 8.0f;
    float m_targetEdgePixels = 10.0f;
    float m_heightScale = 400.0f;
    bool m_cullEnabled = true;

    // LOD 用カメラ (F キーで固定すると、分割の様子を外から観察できる)
    bool m_lodFrozen = false;
    DirectX::XMFLOAT3 m_lodCameraPos = {};
    DirectX::XMFLOAT4X4 m_lodViewProj = {};

    float m_time = 0.0f;
    bool m_screenshotRequested = false;
    std::wstring m_notice;
    float m_noticeTimer = 0.0f;
};
