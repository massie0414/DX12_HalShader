// =============================================================================
// Common.hlsli
//   全ステージ (VS / HS / DS / PS) で共有する定数・構造体・関数
// =============================================================================
#ifndef TERRAIN_COMMON_HLSLI
#define TERRAIN_COMMON_HLSLI

// C++ 側の FrameConstants (src/TerrainApp.cpp) と同じレイアウトにすること
cbuffer FrameConstants : register(b0)
{
    float4x4 g_ViewProj;            // ビュー x 射影
    float4   g_FrustumPlanes[6];    // LOD 用カメラの視錐台 (ワールド空間の平面。内側が正)

    float3   g_CameraPos;           // 描画用カメラの位置
    float    g_HeightScale;         // 高さマップの値 1.0 に対応するワールドでの高さ

    float3   g_LodCameraPos;        // LOD 計算用カメラの位置 (F キーで固定できる)
    float    g_ProjScale;           // 距離 1 にある長さ 1 の物体が画面上で何ピクセルになるか

    float2   g_TerrainOrigin;       // グリッド座標 (0, 0) のワールド XZ 座標
    float    g_PatchSize;           // パッチ 1 枚のワールドでの大きさ
    float    g_GridSize;            // 1 辺あたりのパッチ数

    uint     g_TessMode;            // 0: 一様, 1: 適応型 (画面上の辺の長さで決める)
    float    g_UniformTessFactor;   // 一様モードの分割数
    float    g_TargetEdgePixels;    // 適応型モードで目標にする三角形の辺の長さ (ピクセル)
    float    g_MaxTessFactor;       // 分割数の上限 (D3D12 では最大 64)

    uint     g_CullEnabled;         // 1: ハルシェーダーで視錐台カリングを行う
    uint     g_ColorMode;           // 0: 地形の色, 1: テッセレーション係数のヒートマップ
    uint     g_DisplayMode;         // 0: ソリッド, 1: ソリッド + ワイヤーフレーム, 2: ワイヤーフレーム
    float    g_SeaLevel;            // 海面の高さ (高さマップの値 0～1)

    float3   g_SunDirection;        // 地表から太陽へ向かう方向 (正規化済み)
    float    g_Time;                // 経過時間 (秒)

    float2   g_HeightTexelSize;     // 1 / 高さマップの解像度
    float2   g_WorldPerTexel;       // 高さマップ 1 テクセルあたりのワールド距離

    float4   g_WireColor;           // ワイヤーフレームの色 (a: 不透明度)
    float4   g_FogColor;            // rgb: フォグの色 (= 背景色), a: フォグの濃さ
};

Texture2D<float> g_HeightMap   : register(t0);
SamplerState     g_LinearClamp : register(s0);

// -----------------------------------------------------------------------------
// ステージ間で受け渡すデータ
// -----------------------------------------------------------------------------

// 制御点 (VS → HS → DS)
struct ControlPoint
{
    float3 worldPos : WORLDPOS;  // ワールド座標 (高さ込み)。HS で分割数を決めるのに使う
    float2 gridPos  : GRIDPOS;   // グリッド座標 (整数値)。DS で頂点の位置を正確に求めるのに使う
};

// パッチ定数 (HS のパッチ定数関数 → テッセレーター / DS)
//   四角形 (quad) ドメインでは、辺の分割数が 4 つ、内部の分割数が 2 つ (u 方向・v 方向) ある。
struct PatchConstants
{
    float edges[4]  : SV_TessFactor;        // [0]: u=0 の辺, [1]: v=0 の辺, [2]: u=1 の辺, [3]: v=1 の辺
    float inside[2] : SV_InsideTessFactor;  // [0]: u 方向, [1]: v 方向
};

// DS → PS
struct DomainOutput
{
    float4 position : SV_Position;
    float3 worldPos : WORLDPOS;
    float2 texCoord : TEXCOORD0;
    nointerpolation float tessFactor : TESSFACTOR;  // ヒートマップ表示用 (パッチの内部分割数)
};

// -----------------------------------------------------------------------------
// ユーティリティ
// -----------------------------------------------------------------------------

// グリッド座標 → ワールド XZ 座標
float2 GridToWorldXZ(float2 grid)
{
    return g_TerrainOrigin + grid * g_PatchSize;
}

// 地形全体での正規化座標 (0～1) → 高さマップのテクスチャ座標。
// 地形の端がちょうど端のテクセルの中心に来るよう、半テクセル分ずらす。
float2 TerrainToTexCoord(float2 terrainUV)
{
    return terrainUV * (1.0 - g_HeightTexelSize) + 0.5 * g_HeightTexelSize;
}

// 高さマップから地表の高さ (ワールド単位) を得る。海面より低い所は海面にそろえる。
float SampleTerrainHeight(float2 texCoord)
{
    // VS / DS では微分が取れないので、ミップレベルを明示する SampleLevel を使う
    float h = g_HeightMap.SampleLevel(g_LinearClamp, texCoord, 0.0);
    return max(h, g_SeaLevel) * g_HeightScale;
}

#endif // TERRAIN_COMMON_HLSLI
