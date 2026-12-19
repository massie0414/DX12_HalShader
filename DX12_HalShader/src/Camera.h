// =============================================================================
// Camera.h
//   シンプルなフライカメラ (左手座標系, +Y が上)
// =============================================================================
#pragma once

#include <DirectXMath.h>

#include <cmath>

struct Camera
{
    DirectX::XMFLOAT3 position = { 0.0f, 0.0f, 0.0f };
    float yaw = 0.0f;    // Y 軸回りの回転 (0 で +Z 方向、正で右回り)
    float pitch = 0.0f;  // 上下の角度 (正で上を向く)

    DirectX::XMVECTOR Forward() const
    {
        const float cosPitch = std::cos(pitch);
        return DirectX::XMVectorSet(std::sin(yaw) * cosPitch, std::sin(pitch), std::cos(yaw) * cosPitch, 0.0f);
    }

    DirectX::XMVECTOR Right() const
    {
        return DirectX::XMVectorSet(std::cos(yaw), 0.0f, -std::sin(yaw), 0.0f);
    }

    DirectX::XMMATRIX ViewMatrix() const
    {
        return DirectX::XMMatrixLookToLH(DirectX::XMLoadFloat3(&position), Forward(),
                                         DirectX::XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f));
    }
};
