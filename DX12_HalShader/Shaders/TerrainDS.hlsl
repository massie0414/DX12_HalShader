// =============================================================================
// TerrainDS.hlsl ― ドメインシェーダー (Domain Shader)
//
//   テッセレーターが生成した点 1 つにつき 1 回呼ばれる。
//   入力はパッチ内の位置を表すドメイン座標 (u, v) と、ハルシェーダーの出力 (制御点とパッチ定数)。
//   ここで各点の最終的な頂点座標を計算し、高さマップを読んで起伏を付ける (ディスプレイスメントマッピング)。
// =============================================================================
#include "Common.hlsli"

[domain("quad")]
DomainOutput DSMain(PatchConstants patchConstants,
                    float2 uv : SV_DomainLocation,
                    const OutputPatch<ControlPoint, 4> patch)
{
    // パッチ内の位置 (u, v) → グリッド座標。
    // パッチはグリッド 1 マス分なので「(u, v) = (0, 0) の制御点 + uv」で求まる。
    // 制御点のワールド座標を補間するのではなく整数のグリッド座標に足すことで、
    // 隣のパッチと共有する辺上の点が、どちらのパッチから計算しても完全に同じ値になる (クラック防止)。
    float2 grid = patch[0].gridPos + uv;

    float2 xz       = GridToWorldXZ(grid);
    float2 texCoord = TerrainToTexCoord(grid / g_GridSize);

    // 高さマップで頂点を持ち上げる
    float3 worldPos = float3(xz.x, SampleTerrainHeight(texCoord), xz.y);

    DomainOutput output;
    output.position   = mul(float4(worldPos, 1.0), g_ViewProj);
    output.worldPos   = worldPos;
    output.texCoord   = texCoord;
    output.tessFactor = (patchConstants.inside[0] + patchConstants.inside[1]) * 0.5;
    return output;
}
