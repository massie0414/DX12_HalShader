// =============================================================================
// HeightMap.h
//   CPU 側で保持する高さマップ (値は 0.0～1.0 に正規化)
// =============================================================================
#pragma once

#include <cstdint>
#include <string>
#include <vector>

class HeightMap
{
public:
    struct MipLevel
    {
        uint32_t width = 0;
        uint32_t height = 0;
        std::vector<float> texels;
    };

    // パーリンノイズ (fBm + リッジノイズ) で地形を自動生成する
    static HeightMap GenerateProcedural(uint32_t size, uint32_t seed);

    // 画像ファイル (グレースケール推奨) から読み込む。白いほど高い。
    static HeightMap LoadFromImage(const std::wstring& path);

    uint32_t Width() const { return m_width; }
    uint32_t Height() const { return m_height; }

    // u, v ∈ [0, 1] の位置の高さをバイリニア補間で求める。
    // 地形の端 (u, v = 0 または 1) が端のテクセル中心に対応する (GPU 側の TerrainToTexCoord と同じ対応)
    float SampleBilinear(float u, float v) const;

    // GPU に転送するミップマップチェーンを作る (2x2 の平均で縮小)
    std::vector<MipLevel> BuildMipChain() const;

private:
    void NormalizeRange();

    uint32_t m_width = 0;
    uint32_t m_height = 0;
    std::vector<float> m_texels;
};
