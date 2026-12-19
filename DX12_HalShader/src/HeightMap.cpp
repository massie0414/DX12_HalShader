// =============================================================================
// HeightMap.cpp
// =============================================================================
#include "HeightMap.h"

#include "ImageIO.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <numeric>
#include <random>
#include <stdexcept>
#include <thread>

namespace
{
    // -------------------------------------------------------------------------
    // 2D パーリンノイズ (Ken Perlin の Improved Noise を 2 次元にしたもの)
    // -------------------------------------------------------------------------
    class PerlinNoise
    {
    public:
        explicit PerlinNoise(uint32_t seed)
        {
            std::array<int, 256> p = {};
            std::iota(p.begin(), p.end(), 0);
            std::mt19937 rng(seed);
            std::shuffle(p.begin(), p.end(), rng);
            for (size_t i = 0; i < m_perm.size(); ++i)
            {
                m_perm[i] = p[i & 255];
            }
        }

        // 戻り値はおよそ [-1, 1]
        float Noise(float x, float y) const
        {
            const float fx = std::floor(x);
            const float fy = std::floor(y);
            const int xi = static_cast<int>(fx) & 255;
            const int yi = static_cast<int>(fy) & 255;
            const float xf = x - fx;
            const float yf = y - fy;
            const float u = Fade(xf);
            const float v = Fade(yf);

            const int aa = m_perm[m_perm[xi] + yi];
            const int ab = m_perm[m_perm[xi] + yi + 1];
            const int ba = m_perm[m_perm[xi + 1] + yi];
            const int bb = m_perm[m_perm[xi + 1] + yi + 1];

            const float x1 = Lerp(Grad(aa, xf, yf), Grad(ba, xf - 1.0f, yf), u);
            const float x2 = Lerp(Grad(ab, xf, yf - 1.0f), Grad(bb, xf - 1.0f, yf - 1.0f), u);
            return Lerp(x1, x2, v);
        }

    private:
        static float Fade(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }
        static float Lerp(float a, float b, float t) { return a + t * (b - a); }

        static float Grad(int hash, float x, float y)
        {
            switch (hash & 7)
            {
            case 0: return x + y;
            case 1: return -x + y;
            case 2: return x - y;
            case 3: return -x - y;
            case 4: return x;
            case 5: return -x;
            case 6: return y;
            default: return -y;
            }
        }

        std::array<int, 512> m_perm = {};
    };

    float Smoothstep(float edge0, float edge1, float x)
    {
        const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }

    // fBm (Fractional Brownian Motion): 周波数を 2 倍、振幅を半分にしながらノイズを重ねる。戻り値はおよそ [-1, 1]
    float Fbm(const PerlinNoise& noise, float x, float y, int octaves)
    {
        float sum = 0.0f;
        float amplitude = 1.0f;
        float total = 0.0f;
        for (int i = 0; i < octaves; ++i)
        {
            sum += noise.Noise(x, y) * amplitude;
            total += amplitude;
            x = x * 2.0f + 5.3f;
            y = y * 2.0f + 2.9f;
            amplitude *= 0.5f;
        }
        return sum / total;
    }

    // リッジノイズ: |noise| を反転させて鋭い尾根を作る。前のオクターブの値で重み付けし、尾根に細部を集める。戻り値は [0, 1]
    float Ridged(const PerlinNoise& noise, float x, float y, int octaves)
    {
        float sum = 0.0f;
        float amplitude = 0.5f;
        float total = 0.0f;
        float weight = 1.0f;
        for (int i = 0; i < octaves; ++i)
        {
            float ridge = 1.0f - std::fabs(noise.Noise(x, y));
            ridge = ridge * ridge * weight;
            weight = std::clamp(ridge * 1.5f, 0.0f, 1.0f);
            sum += ridge * amplitude;
            total += amplitude;
            x = x * 2.0f + 3.7f;
            y = y * 2.0f + 1.3f;
            amplitude *= 0.5f;
        }
        return sum / total;
    }

    // 地形の形を決める関数。x, y ∈ [0, 1]
    float TerrainFunction(const PerlinNoise& noise, float x, float y)
    {
        // ドメインワープ: 座標そのものをノイズでずらして、自然な曲がりを持たせる
        const float wx = x + 0.08f * Fbm(noise, x * 2.0f + 11.3f, y * 2.0f + 4.7f, 4);
        const float wy = y + 0.08f * Fbm(noise, x * 2.0f + 37.1f, y * 2.0f + 19.9f, 4);

        const float hills = Fbm(noise, wx * 3.0f, wy * 3.0f, 6) * 0.5f + 0.5f;        // なだらかな丘
        const float ridges = Ridged(noise, wx * 2.5f + 31.0f, wy * 2.5f + 17.0f, 7);  // 尾根のある山
        const float mountainMask = Smoothstep(0.35f, 0.65f, Fbm(noise, x * 1.3f + 7.0f, y * 1.3f + 3.0f, 3) * 0.5f + 0.5f);

        float h = hills * 0.35f + ridges * (0.3f + 0.7f * mountainMask) * 0.65f;

        // 外周を海に沈めて、島のような地形にする
        const float edge = std::min(std::min(x, 1.0f - x), std::min(y, 1.0f - y));
        h *= 0.2f + 0.8f * Smoothstep(0.0f, 0.18f, edge);
        return h;
    }

    // [0, count) の各インデックスについて func を並列に実行する
    template <class Func>
    void ParallelFor(uint32_t count, const Func& func)
    {
        const uint32_t threadCount = std::clamp(std::thread::hardware_concurrency(), 1u, 32u);
        std::atomic<uint32_t> next{ 0 };
        std::vector<std::thread> threads;
        threads.reserve(threadCount);
        for (uint32_t t = 0; t < threadCount; ++t)
        {
            threads.emplace_back([&]() {
                for (uint32_t i = next++; i < count; i = next++)
                {
                    func(i);
                }
            });
        }
        for (std::thread& thread : threads)
        {
            thread.join();
        }
    }
}

HeightMap HeightMap::GenerateProcedural(uint32_t size, uint32_t seed)
{
    HeightMap map;
    map.m_width = size;
    map.m_height = size;
    map.m_texels.resize(static_cast<size_t>(size) * size);

    const PerlinNoise noise(seed);
    const float invSize = 1.0f / static_cast<float>(size - 1);

    ParallelFor(size, [&](uint32_t y) {
        for (uint32_t x = 0; x < size; ++x)
        {
            map.m_texels[static_cast<size_t>(y) * size + x] = TerrainFunction(noise, x * invSize, y * invSize);
        }
    });

    map.NormalizeRange();

    // 低い所をなだらかに、高い所を険しくする
    for (float& h : map.m_texels)
    {
        h = std::pow(h, 1.4f);
    }
    return map;
}

HeightMap HeightMap::LoadFromImage(const std::wstring& path)
{
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint16_t> pixels;
    ImageIO::LoadGray16(path, width, height, pixels);
    if (width < 2 || height < 2)
    {
        throw std::runtime_error("高さマップ画像が小さすぎます (2x2 ピクセル以上が必要です)");
    }

    HeightMap map;
    map.m_width = width;
    map.m_height = height;
    map.m_texels.resize(pixels.size());

    // 画像の上端が地形の奥 (+Z 側) になるよう、行を上下反転して格納する。
    // (テクスチャの行番号 v が増える方向 = ワールドの +Z 方向)
    for (uint32_t y = 0; y < height; ++y)
    {
        const uint16_t* src = pixels.data() + static_cast<size_t>(height - 1 - y) * width;
        float* dst = map.m_texels.data() + static_cast<size_t>(y) * width;
        for (uint32_t x = 0; x < width; ++x)
        {
            dst[x] = src[x] / 65535.0f;
        }
    }
    return map;
}

float HeightMap::SampleBilinear(float u, float v) const
{
    const float fx = std::clamp(u, 0.0f, 1.0f) * static_cast<float>(m_width - 1);
    const float fy = std::clamp(v, 0.0f, 1.0f) * static_cast<float>(m_height - 1);
    const uint32_t x0 = static_cast<uint32_t>(fx);
    const uint32_t y0 = static_cast<uint32_t>(fy);
    const uint32_t x1 = std::min(x0 + 1, m_width - 1);
    const uint32_t y1 = std::min(y0 + 1, m_height - 1);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);

    auto at = [this](uint32_t x, uint32_t y) { return m_texels[static_cast<size_t>(y) * m_width + x]; };
    const float top = at(x0, y0) + (at(x1, y0) - at(x0, y0)) * tx;
    const float bottom = at(x0, y1) + (at(x1, y1) - at(x0, y1)) * tx;
    return top + (bottom - top) * ty;
}

std::vector<HeightMap::MipLevel> HeightMap::BuildMipChain() const
{
    std::vector<MipLevel> mips;
    mips.push_back({ m_width, m_height, m_texels });

    while (mips.back().width > 1 || mips.back().height > 1)
    {
        const MipLevel& src = mips.back();
        MipLevel dst;
        dst.width = std::max(1u, src.width / 2);
        dst.height = std::max(1u, src.height / 2);
        dst.texels.resize(static_cast<size_t>(dst.width) * dst.height);

        for (uint32_t y = 0; y < dst.height; ++y)
        {
            const uint32_t sy0 = std::min(y * 2, src.height - 1);
            const uint32_t sy1 = std::min(y * 2 + 1, src.height - 1);
            for (uint32_t x = 0; x < dst.width; ++x)
            {
                const uint32_t sx0 = std::min(x * 2, src.width - 1);
                const uint32_t sx1 = std::min(x * 2 + 1, src.width - 1);
                const float sum = src.texels[static_cast<size_t>(sy0) * src.width + sx0] +
                                  src.texels[static_cast<size_t>(sy0) * src.width + sx1] +
                                  src.texels[static_cast<size_t>(sy1) * src.width + sx0] +
                                  src.texels[static_cast<size_t>(sy1) * src.width + sx1];
                dst.texels[static_cast<size_t>(y) * dst.width + x] = sum * 0.25f;
            }
        }
        mips.push_back(std::move(dst));
    }
    return mips;
}

void HeightMap::NormalizeRange()
{
    const auto [minIt, maxIt] = std::minmax_element(m_texels.begin(), m_texels.end());
    const float minValue = *minIt;
    const float range = std::max(*maxIt - minValue, 1e-6f);
    for (float& h : m_texels)
    {
        h = (h - minValue) / range;
    }
}
