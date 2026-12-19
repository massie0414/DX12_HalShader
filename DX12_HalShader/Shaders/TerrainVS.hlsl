// =============================================================================
// TerrainVS.hlsl ― 頂点シェーダー
//
//   テッセレーションを使う場合、頂点シェーダーは「パッチの制御点」を 1 つずつ処理する。
//   ここではグリッド座標から制御点のワールド座標 (高さ込み) を求めて、ハルシェーダーへ渡すだけ。
// =============================================================================
#include "Common.hlsli"

struct VSInput
{
    float2 gridPos : GRIDPOS;  // グリッド座標 (0～64 の整数値)
};

ControlPoint VSMain(VSInput input)
{
    float2 xz       = GridToWorldXZ(input.gridPos);
    float2 texCoord = TerrainToTexCoord(input.gridPos / g_GridSize);

    ControlPoint output;
    output.worldPos = float3(xz.x, SampleTerrainHeight(texCoord), xz.y);
    output.gridPos  = input.gridPos;
    return output;
}
