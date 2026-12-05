#include <windows.h>
#include "../src/PreviewKeyboard.h"
#include <commctrl.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

using Microsoft::WRL::ComPtr;

namespace
{
constexpr CLSID PreviewClass{ 0x8eBA39e2, 0xe4ae, 0x4c0d, { 0x9c, 0x3b, 0x5f, 0x1d, 0x8a, 0x7e, 0x2b, 0x4c } };

void Check(bool condition, const char* description)
{
    if (!condition) throw std::runtime_error(description);
    std::cout << "PASS: " << description << '\n';
}

void CheckSeekTiming()
{
    using namespace PreviewKeyboard;
    SeekRepeat repeat;
    repeat.Press(VK_RIGHT, 100);
    Check(!repeat.Due(VK_RIGHT, 100 + SeekHoldDelayMs - 1) &&
          repeat.Due(VK_RIGHT, 100 + SeekHoldDelayMs), "short presses never trigger repeated seeking");
    Check(!repeat.Due(VK_RIGHT, 100 + SeekHoldDelayMs + SeekRepeatIntervalMs - 1) &&
          repeat.Due(VK_RIGHT, 100 + SeekHoldDelayMs + SeekRepeatIntervalMs), "held seeking has a bounded cadence");
    repeat.Release(VK_RIGHT);
    Check(!repeat.Due(VK_RIGHT, 5000), "releasing the arrow stops repeat");
    repeat.Press(VK_LEFT, 5000);
    Check(!repeat.Due(VK_RIGHT, 6000) && repeat.Due(VK_LEFT, 6000),
          "the current direction owns repeat");
    repeat.Release();
    Check(!repeat.Due(VK_LEFT, 7000), "losing the target stops repeat");
}

template<class Predicate>
bool WaitFor(Predicate predicate, DWORD timeout = 12000)
{
    const auto deadline = GetTickCount64() + timeout;
    do {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (predicate()) return true;
        MsgWaitForMultipleObjectsEx(0, nullptr, 25, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    } while (GetTickCount64() < deadline);
    return false;
}

std::wstring Text(HWND window)
{
    wchar_t value[64]{};
    GetWindowTextW(window, value, ARRAYSIZE(value));
    return value;
}

HWND NativePanel(HWND preview)
{
    for (HWND child = GetWindow(preview, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        if (FindWindowExW(child, nullptr, TRACKBAR_CLASSW, nullptr)) return child;
    }
    return nullptr;
}

void OpenPreview(IPreviewHandler* preview, HWND host, const wchar_t* path)
{
    ComPtr<IInitializeWithFile> initialize;
    Check(SUCCEEDED(preview->QueryInterface(IID_PPV_ARGS(&initialize))) &&
          SUCCEEDED(initialize->Initialize(path, STGM_READ)) &&
          SUCCEEDED(preview->SetWindow(host, nullptr)), "initialize preview input");
    RECT bounds{ 100, 0, 680, 420 };
    Check(SUCCEEDED(preview->SetRect(&bounds)) && SUCCEEDED(preview->DoPreview()), "start preview");
}

RECT CheckCenteredVideo(HWND panel, HWND surface, HWND timeline, const char* description)
{
    RECT area{}, video{}, track{};
    Check(GetWindowRect(panel, &area) && GetWindowRect(surface, &video) &&
          GetWindowRect(timeline, &track), "read player geometry");
    const LONG left = video.left - area.left;
    const LONG right = area.right - video.right;
    const LONG top = video.top - area.top;
    const LONG bottom = track.top - video.bottom;
    Check(left >= 0 && right >= 0 && top >= 0 && bottom >= 0 &&
          std::abs(left - right) <= 1 && std::abs(top - bottom) <= 1 &&
          (left <= 1 || top <= 1), description);
    return video;
}

bool Key(IPreviewHandler* preview, HWND target, UINT key)
{
    MSG message{};
    message.hwnd = target;
    message.message = WM_KEYDOWN;
    message.wParam = key;
    const bool handled = preview->TranslateAccelerator(&message) == S_OK;
    message.message = WM_KEYUP;
    preview->TranslateAccelerator(&message);
    return handled;
}
}

int wmain(int argc, wchar_t** argv)
{
    if (argc != 4 && argc != 5) {
        std::cerr << "Usage: NativeFallbackCheck.exe <candidate DLL> <MP4V video> <H.264 video> [<audio-only MP4>]\n";
        return 2;
    }
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 2;
    const HMODULE dll = LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    const HWND host = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"Preview test host",
                                      WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN, -12000, -12000, 680, 420,
                                      nullptr, nullptr, nullptr, nullptr);
    const HWND files = CreateWindowExW(0, L"BUTTON", L"Files", WS_VISIBLE | WS_CHILD | WS_TABSTOP,
                                       0, 0, 100, 250, host, nullptr, nullptr, nullptr);
    ComPtr<IPreviewHandler> preview;
    int result = 1;
    try {
        CheckSeekTiming();
        using GetFactory = HRESULT (STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);
        const auto create = dll ? reinterpret_cast<GetFactory>(GetProcAddress(dll, "DllGetClassObject")) : nullptr;
        ComPtr<IClassFactory> factory;
        Check(host && files && create && SUCCEEDED(create(PreviewClass, IID_PPV_ARGS(&factory))) &&
              SUCCEEDED(factory->CreateInstance(nullptr, IID_PPV_ARGS(&preview))), "load candidate DLL");
        OpenPreview(preview.Get(), host, argv[2]);
        ComPtr<IOleWindow> owner;
        HWND pane = nullptr;
        Check(SUCCEEDED(preview.As(&owner)) && SUCCEEDED(owner->GetWindow(&pane)) && pane, "get preview pane");

        HWND panel = nullptr;
        Check(WaitFor([&] { return (panel = NativePanel(pane)) != nullptr; }), "unsupported WebView2 video activates native fallback");
        const HWND timeline = FindWindowExW(panel, nullptr, TRACKBAR_CLASSW, nullptr);
        const HWND playback = FindWindowExW(panel, nullptr, L"BUTTON", nullptr);
        Check(WaitFor([&] {
            return IsWindowEnabled(timeline) && Text(playback) == L"暂停" &&
                   SendMessageW(timeline, TBM_GETPOS, 0, 0) > 0;
        }), "native renderer plays the original file and advances");

        Check(!Key(preview.Get(), files, VK_RIGHT) && !Key(preview.Get(), files, VK_SPACE),
              "file-list input remains available to Explorer");
        Check(Key(preview.Get(), pane, VK_SPACE) && WaitFor([&] { return Text(playback) == L"播放"; }),
              "Space pauses native playback");
        const HWND surface = FindWindowExW(panel, nullptr, L"STATIC", L"");
        Check(surface != nullptr, "native rendering surface exists");
        const auto wide = CheckCenteredVideo(panel, surface, timeline, "video is centered in a landscape pane");
        RECT narrowPane{ 100, 0, 355, 420 };
        Check(SUCCEEDED(preview->SetRect(&narrowPane)), "resize to a narrower pane");
        const auto narrow = CheckCenteredVideo(panel, surface, timeline, "video stays centered in a narrow pane");
        const LONG wideWidth = wide.right - wide.left;
        const LONG wideHeight = wide.bottom - wide.top;
        const LONG narrowWidth = narrow.right - narrow.left;
        const LONG narrowHeight = narrow.bottom - narrow.top;
        Check(wideWidth > 0 && wideHeight > 0 && narrowWidth > 0 && narrowHeight > 0 &&
              std::abs(wideWidth * narrowHeight - wideHeight * narrowWidth) <= wideWidth + wideHeight,
              "resizing preserves the video aspect ratio");
        SendMessageW(surface, WM_LBUTTONUP, 0, 0);
        Check(WaitFor([&] { return Text(playback) == L"暂停"; }), "clicking the native video resumes playback");
        Check(Key(preview.Get(), pane, VK_SPACE) && WaitFor([&] { return Text(playback) == L"播放"; }),
              "native playback pauses again");

        constexpr int midpoint = 5000;
        SendMessageW(timeline, TBM_SETPOS, TRUE, midpoint);
        SendMessageW(panel, WM_HSCROLL, TB_THUMBTRACK, reinterpret_cast<LPARAM>(timeline));
        SendMessageW(panel, WM_HSCROLL, TB_ENDTRACK, reinterpret_cast<LPARAM>(timeline));
        Check(WaitFor([&] { const auto pos = SendMessageW(timeline, TBM_GETPOS, 0, 0); return pos >= midpoint - 2 && pos <= midpoint + 2; }),
              "timeline seeks to the middle");
        const auto before = SendMessageW(timeline, TBM_GETPOS, 0, 0);
        Check(Key(preview.Get(), pane, VK_RIGHT) && WaitFor([&] { return SendMessageW(timeline, TBM_GETPOS, 0, 0) > before + 5; }),
              "Right advances native playback");
        Check(Key(preview.Get(), pane, VK_LEFT) && WaitFor([&] { return SendMessageW(timeline, TBM_GETPOS, 0, 0) < before + 5; }),
              "Left rewinds native playback");
        ::SetFocus(pane);
        Check(::GetFocus() == pane, "focus the preview for hold input");
        const auto start = SendMessageW(timeline, TBM_GETPOS, 0, 0);
        SendMessageW(pane, WM_KEYDOWN, VK_RIGHT, 1);
        Check(WaitFor([&] { return SendMessageW(timeline, TBM_GETPOS, 0, 0) > start + 5; }),
              "the first press still seeks");
        const auto first = SendMessageW(timeline, TBM_GETPOS, 0, 0);
        constexpr LPARAM repeatedKeyDown = 1 | (1L << 30);
        WaitFor([&] {
            SendMessageW(pane, WM_KEYDOWN, VK_RIGHT, repeatedKeyDown);
            return false;
        }, 1050);
        SendMessageW(pane, WM_KEYUP, VK_RIGHT, 1);
        WaitFor([] { return false; }, 300);
        const auto held = SendMessageW(timeline, TBM_GETPOS, 0, 0);
        Check(held > first + (first - start), "holding Right advances by more than a single tap");
        WaitFor([&] {
            SendMessageW(pane, WM_KEYDOWN, VK_RIGHT, repeatedKeyDown);
            return false;
        }, 330);
        Check(std::abs(SendMessageW(timeline, TBM_GETPOS, 0, 0) - held) <= 1,
              "release cancels further seek input");

        SendMessageW(pane, WM_KEYDOWN, VK_LEFT, 1);
        WaitFor([&] {
            SendMessageW(pane, WM_KEYDOWN, VK_LEFT, repeatedKeyDown);
            return false;
        }, 1050);
        SendMessageW(pane, WM_KEYUP, VK_LEFT, 1);
        WaitFor([] { return false; }, 300);
        Check(SendMessageW(timeline, TBM_GETPOS, 0, 0) < held - 2 * (first - start),
              "holding Left rewinds by more than a single tap");
        Check(Text(playback) == L"播放", "seeking preserves paused playback");

        MSG fullscreen{};
        Check(Key(preview.Get(), pane, VK_RETURN) &&
              PeekMessageW(&fullscreen, pane, WM_APP + 1, WM_APP + 1, PM_REMOVE),
              "Enter requests the existing fullscreen window");

        Check(SUCCEEDED(preview->Unload()) && !IsWindow(panel), "unloading destroys the native renderer");
        OpenPreview(preview.Get(), host, argv[3]);
        WaitFor([] { return false; }, 1200);
        Check(NativePanel(pane) == nullptr, "compatible replacement video stays on WebView2");
        if (argc == 5) {
            Check(SUCCEEDED(preview->Unload()), "unload compatible video");
            OpenPreview(preview.Get(), host, argv[4]);
            WaitFor([] { return false; }, 1200);
            Check(NativePanel(pane) == nullptr, "an MP4 with only audio does not trigger native video fallback");
        }
        result = 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
    }
    if (preview) preview->Unload();
    preview.Reset();
    if (host) DestroyWindow(host);
    // Leave the DLL loaded until process exit. WebView2 callbacks may still be draining.
    CoUninitialize();
    return result;
}