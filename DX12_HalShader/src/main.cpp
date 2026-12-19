// =============================================================================
// main.cpp
//   ウィンドウの作成とメッセージループ
//
//   使い方: DX12_HalShader.exe [高さマップ画像のパス]
//     引数を省略すると、パーリンノイズで高さマップを自動生成する。
// =============================================================================
#include "TerrainApp.h"

#include <objbase.h>
#include <shellapi.h>
#include <windowsx.h>

#include <exception>
#include <memory>
#include <string>

namespace
{
    constexpr wchar_t kWindowClassName[] = L"DX12HullShaderTerrainWindow";
    constexpr wchar_t kWindowTitle[] = L"DX12 Hull Shader Terrain";
    constexpr UINT kInitialWidth = 1280;
    constexpr UINT kInitialHeight = 720;

    constexpr wchar_t kHelpText[] =
        L"【カメラ】\n"
        L"  W / A / S / D : 前後左右に移動\n"
        L"  Q / E : 下降 / 上昇      Shift : 高速移動\n"
        L"  マウスドラッグ : 視点の回転      ホイール : 移動速度\n"
        L"  Space : 自動飛行 ON / OFF\n"
        L"\n"
        L"【テッセレーション】\n"
        L"  T : 適応型 (画面上の大きさで分割) / 一様 の切り替え\n"
        L"  + / - : 分割の細かさを変更\n"
        L"  1 / 2 / 3 / 4 : 分割モード integer / fractional_even / fractional_odd / pow2\n"
        L"  C : ハルシェーダーでの視錐台カリング ON / OFF\n"
        L"  F : LOD 計算用のカメラを固定 (分割の様子を外から観察できる)\n"
        L"\n"
        L"【表示】\n"
        L"  Tab : ソリッド → ソリッド + ワイヤーフレーム → ワイヤーフレーム\n"
        L"  V : 地形の色 / テッセレーション係数のヒートマップ\n"
        L"  PageUp / PageDown : 高さのスケール\n"
        L"  R : シェーダーの再読み込み (HLSL を編集して試せます)\n"
        L"  P : スクリーンショットを Screenshots フォルダーに保存\n"
        L"  Esc : 終了";

    // ウィンドウプロシージャ内で発生した例外は、ここに保存してメッセージループで投げ直す
    // (C++ の例外を Win32 のコールバックの外側へ伝播させないため)
    std::exception_ptr g_pendingException;

    TerrainApp* GetApp(HWND hwnd)
    {
        return reinterpret_cast<TerrainApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
    {
        TerrainApp* app = GetApp(hwnd);
        try
        {
            switch (message)
            {
            case WM_SIZE:
                if (app)
                {
                    app->Resize(LOWORD(lParam), HIWORD(lParam));
                }
                return 0;

            case WM_DPICHANGED:
            {
                // モニター間を移動して DPI が変わったら、Windows が提案するサイズに合わせる
                const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
                SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                             suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
                return 0;
            }

            case WM_KEYDOWN:
                if (wParam == VK_ESCAPE)
                {
                    DestroyWindow(hwnd);
                }
                else if (wParam == VK_F1)
                {
                    std::wstring help = kHelpText;
                    if (app)
                    {
                        help += L"\n\n使用中の GPU : " + app->AdapterName();
                        help += L"\n高さマップ : " + app->HeightMapLabel();
                    }
                    MessageBoxW(hwnd, help.c_str(), L"操作方法", MB_OK | MB_ICONINFORMATION);
                }
                else if (app)
                {
                    app->OnKeyDown(wParam, (lParam & (1 << 30)) != 0);  // bit 30: 直前も押されていた (キーリピート)
                }
                return 0;

            case WM_KEYUP:
                if (app)
                {
                    app->OnKeyUp(wParam);
                }
                return 0;

            case WM_LBUTTONDOWN:
            case WM_RBUTTONDOWN:
                SetCapture(hwnd);
                if (app)
                {
                    app->OnMouseDown(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
                }
                return 0;

            case WM_LBUTTONUP:
            case WM_RBUTTONUP:
                ReleaseCapture();
                if (app)
                {
                    app->OnMouseUp();
                }
                return 0;

            case WM_MOUSEMOVE:
                if (app)
                {
                    app->OnMouseMove(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
                }
                return 0;

            case WM_MOUSEWHEEL:
                if (app)
                {
                    app->OnMouseWheel(GET_WHEEL_DELTA_WPARAM(wParam));
                }
                return 0;

            case WM_KILLFOCUS:
                if (app)
                {
                    app->OnFocusLost();
                }
                return 0;

            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;

            default:
                break;
            }
        }
        catch (...)
        {
            g_pendingException = std::current_exception();
            PostQuitMessage(1);
            return 0;
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    HWND CreateMainWindow(HINSTANCE instance)
    {
        WNDCLASSEXW windowClass = {};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.style = CS_HREDRAW | CS_VREDRAW;
        windowClass.lpfnWndProc = WindowProc;
        windowClass.hInstance = instance;
        windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        windowClass.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        windowClass.lpszClassName = kWindowClassName;
        if (!RegisterClassExW(&windowClass))
        {
            return nullptr;
        }

        RECT rect = { 0, 0, static_cast<LONG>(kInitialWidth), static_cast<LONG>(kInitialHeight) };
        AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
        return CreateWindowExW(0, kWindowClassName, kWindowTitle, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                               rect.right - rect.left, rect.bottom - rect.top, nullptr, nullptr, instance, nullptr);
    }

    // メッセージを処理しつつ、空いた時間で更新と描画を繰り返す
    int RunMessageLoop(HWND hwnd, TerrainApp& app)
    {
        LARGE_INTEGER frequency = {};
        LARGE_INTEGER previous = {};
        QueryPerformanceFrequency(&frequency);
        QueryPerformanceCounter(&previous);

        double titleTimer = 0.0;
        int frameCount = 0;

        for (;;)
        {
            MSG msg = {};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
            {
                if (msg.message == WM_QUIT)
                {
                    if (g_pendingException)
                    {
                        std::rethrow_exception(g_pendingException);
                    }
                    return static_cast<int>(msg.wParam);
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }

            if (app.IsPaused())
            {
                WaitMessage();  // 最小化中は描画しない
                QueryPerformanceCounter(&previous);
                continue;
            }

            LARGE_INTEGER now = {};
            QueryPerformanceCounter(&now);
            const double deltaSeconds = static_cast<double>(now.QuadPart - previous.QuadPart) / static_cast<double>(frequency.QuadPart);
            previous = now;

            app.Update(static_cast<float>(deltaSeconds));
            app.Render();

            // 0.25 秒ごとにタイトルバーへ FPS や統計を表示する
            ++frameCount;
            titleTimer += deltaSeconds;
            if (titleTimer >= 0.25)
            {
                const float fps = static_cast<float>(frameCount / titleTimer);
                SetWindowTextW(hwnd, app.BuildStatusText(fps).c_str());
                frameCount = 0;
                titleTimer = 0.0;
            }
        }
    }
}

int WINAPI wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int showCommand)
{
    // 高 DPI 環境でぼやけないよう、モニターごとの DPI に対応する
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // WIC (画像の読み書き) で COM を使う
    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    // コマンドライン引数: 高さマップ画像のパス (省略可)
    std::wstring heightMapPath;
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (argv)
        {
            if (argc >= 2)
            {
                heightMapPath = argv[1];
            }
            LocalFree(argv);
        }
    }

    const HWND hwnd = CreateMainWindow(instance);
    if (!hwnd)
    {
        MessageBoxW(nullptr, L"ウィンドウの作成に失敗しました。", kWindowTitle, MB_OK | MB_ICONERROR);
        return 1;
    }

    int exitCode = 0;
    std::wstring errorMessage;
    std::unique_ptr<TerrainApp> app;
    try
    {
        RECT client = {};
        GetClientRect(hwnd, &client);
        app = std::make_unique<TerrainApp>(hwnd, heightMapPath);
        app->Initialize(static_cast<UINT>(client.right - client.left), static_cast<UINT>(client.bottom - client.top));

        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app.get()));
        ShowWindow(hwnd, showCommand);
        exitCode = RunMessageLoop(hwnd, *app);
    }
    catch (const std::exception& e)
    {
        errorMessage = Utf8ToWide(e.what());
        exitCode = 1;
    }

    // アプリを破棄する前に、ウィンドウからの参照を外す
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
    app.reset();

    if (!errorMessage.empty())
    {
        MessageBoxW(IsWindow(hwnd) ? hwnd : nullptr, errorMessage.c_str(), L"エラー", MB_OK | MB_ICONERROR);
    }
    if (IsWindow(hwnd))
    {
        DestroyWindow(hwnd);
    }
    if (SUCCEEDED(comResult))
    {
        CoUninitialize();
    }
    return exitCode;
}
