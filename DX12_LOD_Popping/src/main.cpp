// =====================================================================================
//  DirectX 12 LOD ポッピング デモ: エントリポイント、コマンドライン、メッセージループ
// =====================================================================================

#include "App.h"

#include <objbase.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <memory>

namespace
{
constexpr wchar_t kTitle[] = L"DirectX 12 LOD ポッピング デモ";
constexpr wchar_t kHelp[] =
    L"--method N        方式 (1=ポッピング 2=ヒステリシス 3=クロスフェード 4=ジオモーフィング)\n"
    L"--left N          左右比較の左側の方式\n"
    L"--nosplit         左右比較をしない\n"
    L"--single          物体を 3 個だけにする\n"
    L"--jitter          境界で小刻みに揺れるカメラ\n"
    L"--dist D          カメラを固定する (D = 距離 ÷ 物体の大きさ)\n"
    L"--lodscale S      LOD の境界距離の倍率 (0.1〜3)\n"
    L"--band B          移行区間の割合 (0.05〜0.45)\n"
    L"--color / --wire / --flash   LOD の色分け / ワイヤーフレーム / ポップの強調\n"
    L"--nohud           HUD を隠す\n"
    L"--size WxH        ウィンドウの大きさ (ピクセル)\n"
    L"--capture file.png [--frames N]   N 枚目を保存して終了\n"
    L"--warp            ソフトウェア描画を使う\n"
    L"--debuglog file   (Debug ビルドで --capture と併用) デバッグレイヤーの出力を保存";

App* g_app = nullptr;
POINT g_lastMouse = {};

LodMethod ParseMethod(const std::wstring& text)
{
    return static_cast<LodMethod>(std::clamp(std::stoi(text), 1, kLodMethodCount) - 1);
}

// 戻り値が false なら起動しない (--help)
bool ParseCommandLine(Options& o)
{
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv)
    {
        return true;
    }
    const std::vector<std::wstring> args(argv + 1, argv + argc);
    LocalFree(argv);

    for (size_t i = 0; i < args.size(); ++i)
    {
        const std::wstring& a = args[i];
        auto next = [&]() -> const std::wstring& {
            if (i + 1 >= args.size())
            {
                throw std::runtime_error("オプションの値がありません (--help で一覧を表示)");
            }
            return args[++i];
        };
        if (a == L"--method") o.method = ParseMethod(next());
        else if (a == L"--left") o.leftMethod = ParseMethod(next());
        else if (a == L"--nosplit") o.split = false;
        else if (a == L"--single") o.crowd = false;
        else if (a == L"--jitter") o.motion = Motion::Jitter;
        else if (a == L"--dist")
        {
            o.motion = Motion::Fixed;
            o.fixedDistance = std::max(1.5f, std::stof(next()));
        }
        else if (a == L"--lodscale") o.lod.distanceScale = std::clamp(std::stof(next()), 0.1f, 3.0f);
        else if (a == L"--band") o.lod.blendBand = std::clamp(std::stof(next()), 0.05f, 0.45f);
        else if (a == L"--color") o.lodColor = true;
        else if (a == L"--wire") o.wireframe = true;
        else if (a == L"--flash") o.flash = true;
        else if (a == L"--nohud") o.hud = false;
        else if (a == L"--warp") o.warp = true;
        else if (a == L"--capture") o.capturePath = next();
        else if (a == L"--frames") o.captureFrame = std::max(0, std::stoi(next()));
        else if (a == L"--debuglog") o.debugLogPath = next();
        else if (a == L"--size")
        {
            if (swscanf_s(next().c_str(), L"%dx%d", &o.width, &o.height) != 2)
            {
                throw std::runtime_error("--size は 1600x900 の形で指定してください");
            }
            o.sizeSpecified = true;
            o.width = std::clamp(o.width, 320, 7680);
            o.height = std::clamp(o.height, 240, 4320);
        }
        else
        {
            MessageBoxW(nullptr, kHelp, kTitle, MB_OK | MB_ICONINFORMATION);
            return false;
        }
    }
    return true;
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
    case WM_KEYDOWN:
        if (g_app)
        {
            g_app->OnKeyDown(wParam);
        }
        return 0;
    case WM_LBUTTONDOWN:
        g_lastMouse = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        SetCapture(hwnd);
        return 0;
    case WM_LBUTTONUP:
        ReleaseCapture();
        return 0;
    case WM_MOUSEMOVE:
        if (g_app && (wParam & MK_LBUTTON) && GetCapture() == hwnd)
        {
            const POINT p = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            if (p.x != g_lastMouse.x || p.y != g_lastMouse.y)
            {
                g_app->OnMouseDrag(p.x - g_lastMouse.x, p.y - g_lastMouse.y);
                g_lastMouse = p;
            }
        }
        return 0;
    case WM_GETMINMAXINFO:
        reinterpret_cast<MINMAXINFO*>(lParam)->ptMinTrackSize = { 640, 400 };
        // 画面より大きい --size も、指定どおりに作れるようにする
        reinterpret_cast<MINMAXINFO*>(lParam)->ptMaxTrackSize = { 16384, 16384 };
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
}

int Run(HINSTANCE instance, int showCommand)
{
    Options options;
    if (!ParseCommandLine(options))
    {
        return 0;
    }

    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.lpszClassName = L"Dx12LodPopping";
    if (!RegisterClassExW(&wc))
    {
        ThrowIfFailed(HRESULT_FROM_WIN32(GetLastError()));
    }

    if (!options.sizeSpecified)
    {
        // 既定の大きさが画面に収まらないときは、16:9 のまま作業領域に合わせて縮める
        RECT work = {};
        RECT frame = {};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        AdjustWindowRect(&frame, WS_OVERLAPPEDWINDOW, FALSE);
        const int maxWidth = (work.right - work.left) - (frame.right - frame.left);
        const int maxHeight = (work.bottom - work.top) - (frame.bottom - frame.top);
        options.width = std::min({ options.width, maxWidth, maxHeight * 16 / 9 });
        options.height = options.width * 9 / 16;
    }

    RECT rc = { 0, 0, options.width, options.height };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    // 作業領域の中央へ置く
    RECT area = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    const int x = std::max(area.left, (area.left + area.right - (rc.right - rc.left)) / 2);
    const int y = std::max(area.top, (area.top + area.bottom - (rc.bottom - rc.top)) / 2);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, kTitle, WS_OVERLAPPEDWINDOW, x, y,
                                rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, instance, nullptr);
    if (!hwnd)
    {
        ThrowIfFailed(HRESULT_FROM_WIN32(GetLastError()));
    }

    App app(options);
    app.Initialize(hwnd);
    g_app = &app;
    ShowWindow(hwnd, options.capturePath.empty() ? showCommand : SW_SHOWNOACTIVATE);

    // 例外がウィンドウプロシージャを越えないよう、サイズ変更はメッセージループ側で処理する
    MSG msg = {};
    while (msg.message != WM_QUIT && !app.ShouldQuit())
    {
        if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            continue;
        }
        if (IsIconic(hwnd))
        {
            WaitMessage();
            continue;
        }
        RECT client = {};
        GetClientRect(hwnd, &client);
        app.OnResize(client.right, client.bottom);
        app.Tick();
    }
    g_app = nullptr;
    return 0;
}

std::wstring Utf8ToWide(const char* text)
{
    const int length = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    std::wstring wide(static_cast<size_t>(std::max(length, 1)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text, -1, wide.data(), length);
    return wide;
}
} // namespace

int WINAPI wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int showCommand)
{
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
    {
        return 1;
    }
    int result = 1;
    try
    {
        result = Run(instance, showCommand);
    }
    catch (const std::exception& e)
    {
        g_app = nullptr;
        MessageBoxW(nullptr, Utf8ToWide(e.what()).c_str(), kTitle, MB_OK | MB_ICONERROR);
    }
    CoUninitialize();
    return result;
}
