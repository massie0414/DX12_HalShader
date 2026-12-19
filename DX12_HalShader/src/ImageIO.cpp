// =============================================================================
// ImageIO.cpp
// =============================================================================
#include "ImageIO.h"

#include "D3DHelpers.h"

#include <wincodec.h>

#include <algorithm>
#include <cmath>

namespace
{
    ComPtr<IWICImagingFactory> CreateWicFactory()
    {
        ComPtr<IWICImagingFactory> factory;
        THROW_IF_FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)));
        return factory;
    }

    uint16_t LuminanceToGray16(float r, float g, float b, float maxValue)
    {
        const float luminance = (0.2126f * r + 0.7152f * g + 0.0722f * b) / maxValue;
        return static_cast<uint16_t>(std::lround(std::clamp(luminance, 0.0f, 1.0f) * 65535.0f));
    }
}

namespace ImageIO
{
    void LoadGray16(const std::wstring& path, uint32_t& width, uint32_t& height, std::vector<uint16_t>& pixels)
    {
        ComPtr<IWICImagingFactory> factory = CreateWicFactory();

        ComPtr<IWICBitmapDecoder> decoder;
        if (FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)))
        {
            throw std::runtime_error("高さマップ画像を開けませんでした:\n" + WideToUtf8(path));
        }

        ComPtr<IWICBitmapFrameDecode> frame;
        THROW_IF_FAILED(decoder->GetFrame(0, &frame));

        UINT w = 0;
        UINT h = 0;
        THROW_IF_FAILED(frame->GetSize(&w, &h));
        const size_t pixelCount = static_cast<size_t>(w) * h;
        pixels.assign(pixelCount, 0);

        WICPixelFormatGUID sourceFormat = {};
        THROW_IF_FAILED(frame->GetPixelFormat(&sourceFormat));

        // WIC の形式変換はガンマ補正を挟むことがあるため、
        // 高さマップでよく使われるグレースケール形式は値をそのまま取り出す。
        if (sourceFormat == GUID_WICPixelFormat16bppGray)
        {
            THROW_IF_FAILED(frame->CopyPixels(nullptr, w * 2, static_cast<UINT>(pixelCount * 2), reinterpret_cast<BYTE*>(pixels.data())));
        }
        else if (sourceFormat == GUID_WICPixelFormat8bppGray)
        {
            std::vector<uint8_t> gray8(pixelCount);
            THROW_IF_FAILED(frame->CopyPixels(nullptr, w, static_cast<UINT>(pixelCount), gray8.data()));
            for (size_t i = 0; i < pixelCount; ++i)
            {
                pixels[i] = static_cast<uint16_t>(gray8[i] * 257);  // 0～255 → 0～65535
            }
        }
        else if (sourceFormat == GUID_WICPixelFormat48bppRGB || sourceFormat == GUID_WICPixelFormat48bppBGR ||
                 sourceFormat == GUID_WICPixelFormat64bppRGBA || sourceFormat == GUID_WICPixelFormat64bppBGRA)
        {
            // 16bit カラー: 64bpp RGBA にそろえてから輝度を求める
            ComPtr<IWICFormatConverter> converter;
            THROW_IF_FAILED(factory->CreateFormatConverter(&converter));
            THROW_IF_FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat64bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom));
            std::vector<uint16_t> rgba(pixelCount * 4);
            THROW_IF_FAILED(converter->CopyPixels(nullptr, w * 8, static_cast<UINT>(rgba.size() * 2), reinterpret_cast<BYTE*>(rgba.data())));
            for (size_t i = 0; i < pixelCount; ++i)
            {
                pixels[i] = LuminanceToGray16(rgba[i * 4 + 0], rgba[i * 4 + 1], rgba[i * 4 + 2], 65535.0f);
            }
        }
        else
        {
            // その他の形式: 32bpp BGRA にそろえてから輝度を求める
            ComPtr<IWICFormatConverter> converter;
            THROW_IF_FAILED(factory->CreateFormatConverter(&converter));
            THROW_IF_FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom));
            std::vector<uint8_t> bgra(pixelCount * 4);
            THROW_IF_FAILED(converter->CopyPixels(nullptr, w * 4, static_cast<UINT>(bgra.size()), bgra.data()));
            for (size_t i = 0; i < pixelCount; ++i)
            {
                pixels[i] = LuminanceToGray16(bgra[i * 4 + 2], bgra[i * 4 + 1], bgra[i * 4 + 0], 255.0f);
            }
        }

        width = w;
        height = h;
    }

    void SavePngFromRgba8(const std::wstring& path, uint32_t width, uint32_t height, const uint8_t* rgba, uint32_t rowPitch)
    {
        // RGBA → BGR に並べ替える (PNG エンコーダーが確実に受け付ける 24bpp BGR で保存する)
        std::vector<uint8_t> bgr(static_cast<size_t>(width) * height * 3);
        for (uint32_t y = 0; y < height; ++y)
        {
            const uint8_t* src = rgba + static_cast<size_t>(y) * rowPitch;
            uint8_t* dst = bgr.data() + static_cast<size_t>(y) * width * 3;
            for (uint32_t x = 0; x < width; ++x)
            {
                dst[x * 3 + 0] = src[x * 4 + 2];
                dst[x * 3 + 1] = src[x * 4 + 1];
                dst[x * 3 + 2] = src[x * 4 + 0];
            }
        }

        ComPtr<IWICImagingFactory> factory = CreateWicFactory();

        ComPtr<IWICStream> stream;
        THROW_IF_FAILED(factory->CreateStream(&stream));
        THROW_IF_FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE));

        ComPtr<IWICBitmapEncoder> encoder;
        THROW_IF_FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder));
        THROW_IF_FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache));

        ComPtr<IWICBitmapFrameEncode> frame;
        ComPtr<IPropertyBag2> properties;
        THROW_IF_FAILED(encoder->CreateNewFrame(&frame, &properties));
        THROW_IF_FAILED(frame->Initialize(properties.Get()));
        THROW_IF_FAILED(frame->SetSize(width, height));

        WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
        THROW_IF_FAILED(frame->SetPixelFormat(&format));
        if (format != GUID_WICPixelFormat24bppBGR)
        {
            throw std::runtime_error("PNG エンコーダーが 24bpp BGR 形式に対応していません");
        }

        THROW_IF_FAILED(frame->WritePixels(height, width * 3, static_cast<UINT>(bgr.size()), bgr.data()));
        THROW_IF_FAILED(frame->Commit());
        THROW_IF_FAILED(encoder->Commit());
    }
}
