// =============================================================================
// TerrainPS.hlsl ― ピクセルシェーダー
//
//   PSMain      : 地形の色付けとライティング
//   PSWireframe : ワイヤーフレーム表示用 (線の色だけを出す)
//
//   色の計算はリニア空間で行う (レンダーターゲットが sRGB なので、書き込み時に自動で変換される)。
// =============================================================================
#include "Common.hlsli"

static const float3 kSunColor      = float3(1.00, 0.95, 0.85);
static const float3 kSkyAmbient    = float3(0.20, 0.27, 0.38);
static const float3 kGroundAmbient = float3(0.10, 0.09, 0.08);

float3 SRGBToLinear(float3 color)
{
    return pow(color, 2.2);
}

// 0～1 → 青 → 水色 → 緑 → 黄 → 赤
float3 HeatColor(float t)
{
    return saturate(float3(1.5 - abs(4.0 * t - 3.0),
                           1.5 - abs(4.0 * t - 2.0),
                           1.5 - abs(4.0 * t - 1.0)));
}

// テッセレーション係数 (1～64) を対数で 0～1 に変換する
float TessFactorToHeat(float tessFactor)
{
    return saturate(log2(max(tessFactor, 1.0)) / log2(g_MaxTessFactor));
}

// 高さマップの勾配から法線を求める。
// ピクセルごとに計算するので、分割の細かさに関係なく滑らかな陰影になる。
float3 ComputeTerrainNormal(float2 texCoord)
{
    float2 t  = g_HeightTexelSize;
    float  hL = g_HeightMap.Sample(g_LinearClamp, texCoord - float2(t.x, 0.0));
    float  hR = g_HeightMap.Sample(g_LinearClamp, texCoord + float2(t.x, 0.0));
    float  hD = g_HeightMap.Sample(g_LinearClamp, texCoord - float2(0.0, t.y));
    float  hU = g_HeightMap.Sample(g_LinearClamp, texCoord + float2(0.0, t.y));
    float  dhdx = (hR - hL) * g_HeightScale / (2.0 * g_WorldPerTexel.x);
    float  dhdz = (hU - hD) * g_HeightScale / (2.0 * g_WorldPerTexel.y);
    return normalize(float3(-dhdx, 1.0, -dhdz));
}

// 高さと傾きから地表の色を決める
float3 TerrainAlbedo(float height01, float slope, float3 worldPos)
{
    const float3 sand   = SRGBToLinear(float3(0.80, 0.74, 0.55));
    const float3 grass  = SRGBToLinear(float3(0.38, 0.54, 0.22));
    const float3 forest = SRGBToLinear(float3(0.20, 0.35, 0.14));
    const float3 rock   = SRGBToLinear(float3(0.48, 0.44, 0.40));
    const float3 snow   = SRGBToLinear(float3(0.94, 0.95, 0.98));

    float h      = saturate((height01 - g_SeaLevel) / (1.0 - g_SeaLevel));  // 0: 海面, 1: 最高地点
    float wobble = sin(worldPos.x * 0.031) * sin(worldPos.z * 0.027) * 0.03;  // 境界線を少し揺らす

    float3 color = lerp(grass, forest, smoothstep(0.12, 0.40, h + wobble));
    color = lerp(sand, color, smoothstep(0.015, 0.05, h));                     // 海岸は砂浜
    color = lerp(color, rock, smoothstep(0.22, 0.42, slope + wobble));         // 急斜面は岩
    float snowAmount = smoothstep(0.55, 0.65, h + wobble * 2.0) * (1.0 - smoothstep(0.35, 0.60, slope));
    return lerp(color, snow, snowAmount);                                      // 高い所は雪
}

float4 PSMain(DomainOutput input) : SV_Target
{
    float  height01     = g_HeightMap.Sample(g_LinearClamp, input.texCoord);
    float3 toCamera     = g_CameraPos - input.worldPos;
    float  viewDistance = length(toCamera);
    float3 V = toCamera / max(viewDistance, 1e-4);
    float3 L = g_SunDirection;

    float3 color;
    if (g_ColorMode == 1)
    {
        // テッセレーション係数のヒートマップ (青: 粗い → 赤: 細かい)
        float3 N   = ComputeTerrainNormal(input.texCoord);
        float  ndl = saturate(dot(N, L));
        color = SRGBToLinear(HeatColor(TessFactorToHeat(input.tessFactor))) * (0.35 + 0.65 * ndl);
    }
    else if (height01 < g_SeaLevel)
    {
        // 水面: 深さで色を変え、小さな波と太陽の照り返しを付ける
        float  depth  = saturate((g_SeaLevel - height01) / 0.12);
        float3 albedo = lerp(SRGBToLinear(float3(0.12, 0.52, 0.58)), SRGBToLinear(float3(0.02, 0.10, 0.25)), sqrt(depth));
        float2 p = input.worldPos.xz;
        float  ripple = 1.0 - saturate(viewDistance / 900.0);  // 遠くの波は細かすぎて縞模様になるので消す
        float3 N = normalize(float3(ripple * (0.04 * sin(p.x * 0.11 + g_Time * 1.7) + 0.03 * sin(p.y * 0.07 - g_Time * 1.3)),
                                    1.0,
                                    ripple * (0.04 * cos(p.y * 0.13 + g_Time * 1.5) + 0.03 * cos(p.x * 0.05 + g_Time * 1.1))));
        float  ndl      = saturate(dot(N, L));
        float3 H        = normalize(L + V);
        float  specular = pow(saturate(dot(N, H)), 200.0) * 3.0;
        float  fresnel  = 0.02 + 0.98 * pow(1.0 - saturate(dot(N, V)), 5.0);
        color = albedo * (0.3 + 0.7 * ndl);
        color = lerp(color, g_FogColor.rgb, fresnel * 0.7) + specular * kSunColor;
    }
    else
    {
        // 地面: ランバート反射 + 半球環境光
        float3 N       = ComputeTerrainNormal(input.texCoord);
        float3 albedo  = TerrainAlbedo(height01, 1.0 - N.y, input.worldPos);
        float  ndl     = saturate(dot(N, L));
        float3 ambient = lerp(kGroundAmbient, kSkyAmbient, N.y * 0.5 + 0.5);
        color = albedo * (kSunColor * ndl + ambient);
    }

    // 距離フォグ
    float fog = 1.0 - exp(-viewDistance * g_FogColor.a);
    color = lerp(color, g_FogColor.rgb, fog);
    return float4(color, 1.0);
}

float4 PSWireframe(DomainOutput input) : SV_Target
{
    float viewDistance = distance(g_CameraPos, input.worldPos);
    float fog = 1.0 - exp(-viewDistance * g_FogColor.a);

    if (g_DisplayMode == 2)
    {
        // ワイヤーフレームのみ: 不透明な線で描き、遠くは背景色に溶け込ませる
        float3 color = (g_ColorMode == 1) ? SRGBToLinear(HeatColor(TessFactorToHeat(input.tessFactor))) : g_WireColor.rgb;
        return float4(lerp(color, g_FogColor.rgb, fog), 1.0);
    }

    // ソリッドに重ねる場合: 半透明の線にして、遠くほど薄くする
    return float4(g_WireColor.rgb, g_WireColor.a * (1.0 - fog));
}
