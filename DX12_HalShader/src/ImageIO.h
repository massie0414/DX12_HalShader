// =============================================================================
// ImageIO.h
//   WIC (Windows Imaging Component) を使った画像の読み書き
// =============================================================================
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ImageIO
{
    // 画像ファイルを 16bit グレースケール (0～65535) として読み込む。
    // PNG / BMP / TIFF / JPEG など WIC が対応する形式を読める。
    // 16bit グレースケール PNG はそのままの精度で、カラー画像は輝度に変換して読み込む。
    void LoadGray16(const std::wstring& path, uint32_t& width, uint32_t& height, std::vector<uint16_t>& pixels);

    // RGBA8 のピクセル列を PNG として保存する (アルファは捨てる)
    void SavePngFromRgba8(const std::wstring& path, uint32_t width, uint32_t height, const uint8_t* rgba, uint32_t rowPitch);
}
