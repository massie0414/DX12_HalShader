// =============================================================================
// D3DHelpers.h
//   Direct3D 12 を使う上での小さなヘルパー群。
//   (d3dx12.h は Windows SDK に含まれないため、このサンプルで必要な分だけ自前で用意している)
// =============================================================================
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wrl/client.h>

#include <d3d12.h>
#include <dxgi1_6.h>

#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>

using Microsoft::WRL::ComPtr;

// -----------------------------------------------------------------------------
// 文字コード変換 (このサンプルでは std::string を UTF-8 として扱う)
// -----------------------------------------------------------------------------
inline std::wstring MultiByteToWide(const std::string& text, UINT codePage)
{
    if (text.empty())
    {
        return {};
    }
    const int length = MultiByteToWideChar(codePage, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring result(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(codePage, 0, text.data(), static_cast<int>(text.size()), result.data(), length);
    return result;
}

inline std::wstring Utf8ToWide(const std::string& text)
{
    return MultiByteToWide(text, CP_UTF8);
}

inline std::string WideToUtf8(const std::wstring& text)
{
    if (text.empty())
    {
        return {};
    }
    const int length = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), length, nullptr, nullptr);
    return result;
}

// -----------------------------------------------------------------------------
// エラー処理: HRESULT が失敗なら、式・ファイル名・行番号付きの例外を投げる
// -----------------------------------------------------------------------------
[[noreturn]] inline void ThrowHResult(HRESULT hr, const char* expression, const char* file, int line)
{
    char buffer[1024];
    std::snprintf(buffer, sizeof(buffer), "HRESULT 0x%08X\n%s\n%s(%d)", static_cast<unsigned>(hr), expression, file, line);
    throw std::runtime_error(buffer);
}

#define THROW_IF_FAILED(expr)                                          \
    do                                                                 \
    {                                                                  \
        const HRESULT hrResult_ = (expr);                              \
        if (FAILED(hrResult_))                                         \
        {                                                              \
            ThrowHResult(hrResult_, #expr, __FILE__, __LINE__);        \
        }                                                              \
    } while (false)

// -----------------------------------------------------------------------------
// D3D12 の構造体を作るヘルパー
// -----------------------------------------------------------------------------
namespace d3d
{
    inline D3D12_HEAP_PROPERTIES HeapProperties(D3D12_HEAP_TYPE type)
    {
        D3D12_HEAP_PROPERTIES props = {};
        props.Type = type;
        props.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
        props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
        props.CreationNodeMask = 1;
        props.VisibleNodeMask = 1;
        return props;
    }

    inline D3D12_RESOURCE_DESC BufferDesc(UINT64 sizeInBytes)
    {
        D3D12_RESOURCE_DESC desc = {};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Alignment = 0;
        desc.Width = sizeInBytes;
        desc.Height = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_UNKNOWN;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        desc.Flags = D3D12_RESOURCE_FLAG_NONE;
        return desc;
    }

    inline D3D12_RESOURCE_DESC Texture2DDesc(DXGI_FORMAT format, UINT64 width, UINT height, UINT16 mipLevels,
                                             D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE)
    {
        D3D12_RESOURCE_DESC desc = {};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Alignment = 0;
        desc.Width = width;
        desc.Height = height;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = mipLevels;
        desc.Format = format;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags = flags;
        return desc;
    }

    inline D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
    {
        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        barrier.Transition.pResource = resource;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = before;
        barrier.Transition.StateAfter = after;
        return barrier;
    }

    inline D3D12_SHADER_BYTECODE Bytecode(ID3DBlob* blob)
    {
        return { blob->GetBufferPointer(), blob->GetBufferSize() };
    }

    constexpr UINT64 AlignUp(UINT64 value, UINT64 alignment)
    {
        return (value + alignment - 1) & ~(alignment - 1);
    }
}
