// =============================================================================
// TerrainHS.hlsl ― ハルシェーダー (Hull Shader)
//
//   ハルシェーダーは 2 つの関数でできている。
//
//   (1) 制御点関数 HSMain
//       出力する制御点 1 つにつき 1 回呼ばれる。制御点を加工してドメインシェーダーへ渡す。
//       (ベジェ曲面ならここで制御点を変換するが、この例ではそのまま通すだけ)
//
//   (2) パッチ定数関数 PatchConstantHS
//       パッチ 1 つにつき 1 回呼ばれ、パッチを「どれくらい細かく分割するか」
//       (テッセレーション係数) を決める。ここがハルシェーダーの一番の役割。
//
//   その後、固定機能のテッセレーターが係数に従ってパッチ (ここでは四角形) を三角形に分割し、
//   生成した各点のドメイン座標 (u, v) を使ってドメインシェーダーが呼ばれる。
//
//   制御点の並び (C++ 側のインデックスバッファで決めている):
//
//       v
//       ^   [2] ------ [3]          [0] = (u, v) = (0, 0)
//       |    |          |           [1] = (1, 0)
//       |    |          |           [2] = (0, 1)
//       |   [0] ------ [1]          [3] = (1, 1)
//       +--------------------> u    (u = +X 方向, v = +Z 方向)
// =============================================================================
#include "Common.hlsli"

// 分割モード。C++ 側から D3D_SHADER_MACRO で "integer" / "fractional_even" / "fractional_odd" / "pow2" を渡す。
// 属性の引数なのでコンパイル時に決まる → モードごとに別々にコンパイルして PSO を作っている。
#ifndef TESS_PARTITIONING
#define TESS_PARTITIONING "fractional_odd"
#endif

// -----------------------------------------------------------------------------
// 辺 1 本の分割数を求める
//
//   隣り合うパッチが共有する辺は、両方のパッチで「まったく同じ分割数」にしないと
//   頂点の位置がずれて、すき間 (クラック) ができてしまう。
//   そのため、分割数は「辺の両端の点」だけから計算する (パッチの中心などは使わない)。
// -----------------------------------------------------------------------------
float ComputeEdgeTessFactor(float3 p0, float3 p1)
{
    // 一様: すべての辺を同じ数で分割
    float factor = g_UniformTessFactor;

    if (g_TessMode != 0)
    {
        // 適応型: 辺を直径とする球が画面上で何ピクセルになるかを見積もり、
        //         三角形の辺がおよそ g_TargetEdgePixels ピクセルになるように分割数を決める。
        //         → カメラに近い所は細かく、遠い所は粗く分割される。
        float3 center   = (p0 + p1) * 0.5;
        float  diameter = distance(p0, p1);
        float  dist     = max(distance(center, g_LodCameraPos), 1.0);
        float  pixels   = diameter * g_ProjScale / dist;
        factor = pixels / g_TargetEdgePixels;
    }
    return factor;
}

// 軸に平行な箱 (AABB) が視錐台の完全に外側にあるか
bool IsOutsideFrustum(float3 boundsMin, float3 boundsMax)
{
    bool outside = false;

    [unroll]
    for (int i = 0; i < 6; ++i)
    {
        float4 plane = g_FrustumPlanes[i];
        // 箱の頂点のうち、平面の法線方向に一番進んだ点
        float3 p = float3(plane.x >= 0.0 ? boundsMax.x : boundsMin.x,
                          plane.y >= 0.0 ? boundsMax.y : boundsMin.y,
                          plane.z >= 0.0 ? boundsMax.z : boundsMin.z);
        // その点ですら平面の外側なら、箱全体が外側
        outside = outside || (dot(plane.xyz, p) + plane.w < 0.0);
    }
    return outside;
}

// -----------------------------------------------------------------------------
// パッチ定数関数: パッチごとのテッセレーション係数を決める
// -----------------------------------------------------------------------------
PatchConstants PatchConstantHS(InputPatch<ControlPoint, 4> patch)
{
    PatchConstants output;

    // --- 視錐台カリング ---
    //   係数に 0 以下を出力したパッチは、テッセレーター以降に送られず丸ごと捨てられる。
    //   起伏 (高さ) はドメインシェーダーで付くので、Y 方向は取りうる範囲全体で判定する。
    if (g_CullEnabled != 0)
    {
        float3 boundsMin = min(min(patch[0].worldPos, patch[1].worldPos), min(patch[2].worldPos, patch[3].worldPos));
        float3 boundsMax = max(max(patch[0].worldPos, patch[1].worldPos), max(patch[2].worldPos, patch[3].worldPos));
        boundsMin.y = g_SeaLevel * g_HeightScale;
        boundsMax.y = g_HeightScale;

        if (IsOutsideFrustum(boundsMin, boundsMax))
        {
            output.edges[0] = 0.0;
            output.edges[1] = 0.0;
            output.edges[2] = 0.0;
            output.edges[3] = 0.0;
            output.inside[0] = 0.0;
            output.inside[1] = 0.0;
            return output;
        }
    }

    // --- 辺の分割数 (SV_TessFactor) ---
    //   quad ドメインでの辺の順番は [0]: u=0, [1]: v=0, [2]: u=1, [3]: v=1
    output.edges[0] = ComputeEdgeTessFactor(patch[0].worldPos, patch[2].worldPos);  // u = 0 の辺 (左)
    output.edges[1] = ComputeEdgeTessFactor(patch[0].worldPos, patch[1].worldPos);  // v = 0 の辺 (手前)
    output.edges[2] = ComputeEdgeTessFactor(patch[1].worldPos, patch[3].worldPos);  // u = 1 の辺 (右)
    output.edges[3] = ComputeEdgeTessFactor(patch[2].worldPos, patch[3].worldPos);  // v = 1 の辺 (奥)

    [unroll]
    for (int i = 0; i < 4; ++i)
    {
        output.edges[i] = clamp(output.edges[i], 1.0, g_MaxTessFactor);
    }

    // --- 内部の分割数 (SV_InsideTessFactor) ---
    //   u 方向に並ぶ辺 (v=0 と v=1) の大きい方を u 方向の内部分割数にする。v 方向も同様。
    output.inside[0] = max(output.edges[1], output.edges[3]);
    output.inside[1] = max(output.edges[0], output.edges[2]);
    return output;
}

// -----------------------------------------------------------------------------
// 制御点関数 (ハルシェーダーのエントリーポイント)
//   関数に付ける属性で、テッセレーターの動作を指定する。
// -----------------------------------------------------------------------------
[domain("quad")]                        // 四角形のドメインを分割する (他に "tri", "isoline")
[partitioning(TESS_PARTITIONING)]       // 係数の扱い方 (分割モード)
[outputtopology("triangle_ccw")]        // 生成する三角形の頂点の並び (ドメイン座標系で反時計回り。
                                        //   v を +Z に対応させているので、上から見ると時計回り = 表面になる)
[outputcontrolpoints(4)]                // 出力する制御点の数 (= この関数が呼ばれる回数)
[patchconstantfunc("PatchConstantHS")]  // パッチ定数関数の名前
[maxtessfactor(64.0)]                   // 係数の最大値 (ドライバーへのヒント)
ControlPoint HSMain(InputPatch<ControlPoint, 4> patch, uint controlPointId : SV_OutputControlPointID)
{
    // 制御点はそのまま通す
    return patch[controlPointId];
}
