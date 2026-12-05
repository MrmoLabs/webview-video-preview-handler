#include "WebViewVideoPreviewHandler.h"
#include "PreviewPlayer.h"
#include "NativePreviewPlayer.h"
#include "VideoSubtitles.h"
#include <commctrl.h>
#include <shlobj.h>
#include <windowsx.h>
#include <filesystem>
#include <algorithm>
#include <cwctype>
#include <WebView2EnvironmentOptions.h>

#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "dcomp.lib")

extern HMODULE g_hModule;

using namespace Microsoft::WRL;

namespace
{
constexpr UINT PlayerFullscreenMessage = WM_APP + 1;
constexpr UINT PlayerFocusMessage = WM_APP + 2;

HWND QueryPreviewFocus(HWND window)
{
    GUITHREADINFO input{ sizeof(GUITHREADINFO) };
    if (GetForegroundWindow() == GetAncestor(window, GA_ROOT) && GetGUIThreadInfo(0, &input)) {
        return input.hwndFocus;
    }
    return ::GetFocus();
}

bool FocusNativeWindow(HWND window)
{
    if (QueryPreviewFocus(window) == window) return true;
    ::SetFocus(window);
    if (QueryPreviewFocus(window) == window) return true;

    // Explorer can still be using a different input queue while the preview is being activated.
    const HWND root = GetAncestor(window, GA_ROOT);
    if (!root || root != GetForegroundWindow()) return false;
    const DWORD thread = GetCurrentThreadId();
    const DWORD rootThread = GetWindowThreadProcessId(root, nullptr);
    if (!rootThread || rootThread == thread || !AttachThreadInput(thread, rootThread, TRUE)) return false;

    ::SetFocus(window);
    AttachThreadInput(thread, rootThread, FALSE);
    return QueryPreviewFocus(window) == window;
}
}

WebViewVideoPreviewHandler::WebViewVideoPreviewHandler() = default;

WebViewVideoPreviewHandler::~WebViewVideoPreviewHandler()
{
    m_nativePlayer.reset();
    ResetComposition();
    if (m_controller) m_controller->Close();
    if (m_hwndFullscreen) DestroyWindow(m_hwndFullscreen);
    if (m_hwndPreview) DestroyWindow(m_hwndPreview);
    if (m_hwndFallback) DestroyWindow(m_hwndFallback);
}

// --- IInitializeWithFile ---

IFACEMETHODIMP WebViewVideoPreviewHandler::Initialize(LPCWSTR pszFilePath, DWORD grfMode)
{
    if (!pszFilePath) return E_INVALIDARG;
    m_filePath = pszFilePath;
    return S_OK;
}

// --- IPreviewHandler ---

IFACEMETHODIMP WebViewVideoPreviewHandler::SetWindow(HWND hwnd, const RECT* prc)
{
    m_hwndParent = hwnd;
    if (prc) m_rc = *prc;

    if (m_hwndPreview && hwnd) {
        if (GetParent(m_hwndPreview) != hwnd) SetParent(m_hwndPreview, hwnd);
        MoveWindow(m_hwndPreview, m_rc.left, m_rc.top,
                   m_rc.right - m_rc.left, m_rc.bottom - m_rc.top, TRUE);
    }
    if (m_hwndFallback) {
        MoveWindow(m_hwndFallback, m_rc.left, m_rc.top,
                   m_rc.right - m_rc.left, m_rc.bottom - m_rc.top, TRUE);
    }
    return S_OK;
}

IFACEMETHODIMP WebViewVideoPreviewHandler::SetRect(const RECT* prc)
{
    if (!prc) return E_POINTER;
    m_rc = *prc;

    if (m_hwndPreview) {
        MoveWindow(m_hwndPreview, m_rc.left, m_rc.top,
                   m_rc.right - m_rc.left, m_rc.bottom - m_rc.top, TRUE);
    }
    if (m_hwndFallback) {
        MoveWindow(m_hwndFallback, m_rc.left, m_rc.top,
                   m_rc.right - m_rc.left, m_rc.bottom - m_rc.top, TRUE);
    }
    return S_OK;
}


IFACEMETHODIMP WebViewVideoPreviewHandler::Unload()
{
    m_spaceKeyHandled = false;
    m_keyboardRelayUntil = 0;
    ResetSeekKeys();
    m_playerMedia.clear();
    m_unsupportedMessage.clear();
    m_missingVideoMessage.clear();
    m_av1ResourceUrl.clear();
    m_av1Color = {};
    if (m_controller) {
        if (m_hwndFullscreen) {
            if (!m_nativePlayer) m_webView->ExecuteScript(L"if (document.fullscreenElement) document.exitFullscreen();", nullptr);
            LeaveFullscreen(false);
        }
        // Pause video and stop any network activity
        if (m_webView && m_playerReady) m_webView->PostWebMessageAsString(L"");
        // Hide but keep alive for reuse on next DoPreview
        if (m_controller) m_controller->put_IsVisible(FALSE);
    }
    m_nativePlayer.reset();
    if (m_hwndPreview) ShowWindow(m_hwndPreview, SW_HIDE);

    if (m_hwndFallback) {
        DestroyWindow(m_hwndFallback);
        m_hwndFallback = nullptr;
    }

    m_hwndParent = nullptr;
    m_filePath.clear();
    return S_OK;
}

IFACEMETHODIMP WebViewVideoPreviewHandler::SetFocus()
{
    if (!m_controller || m_filePath.empty()) return S_FALSE;
    const HWND window = m_hwndFullscreen ? m_hwndFullscreen : m_hwndPreview;
    if (!window) return S_FALSE;
    if (m_composition || m_nativePlayer) {
        return FocusNativeWindow(window) ? S_OK : S_FALSE;
    }
    if (!HasPlayerFocus()) FocusNativeWindow(window);
    return m_controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
}

IFACEMETHODIMP WebViewVideoPreviewHandler::QueryFocus(HWND* phwnd)
{
    if (!phwnd) return E_POINTER;
    *phwnd = ::GetFocus();
    return S_OK;
}

IFACEMETHODIMP WebViewVideoPreviewHandler::TranslateAccelerator(MSG* pmsg)
{
    if (!pmsg) return E_POINTER;
    const bool forPlayer = pmsg->hwnd ? IsPlayerWindow(pmsg->hwnd) : HasPlayerFocus();
    if (forPlayer &&
        HandlePlayerKeyMessage(pmsg->message, static_cast<UINT>(pmsg->wParam), (pmsg->lParam & (1L << 30)) != 0)) {
        return S_OK;
    }
    return m_frame ? m_frame->TranslateAccelerator(pmsg) : S_FALSE;
}

// --- IOleWindow ---

IFACEMETHODIMP WebViewVideoPreviewHandler::GetWindow(HWND* phwnd)
{
    if (!phwnd) return E_POINTER;
    *phwnd = m_hwndPreview ? m_hwndPreview : m_hwndFallback;
    return *phwnd ? S_OK : E_FAIL;
}

IFACEMETHODIMP WebViewVideoPreviewHandler::ContextSensitiveHelp(BOOL fEnterMode) { return E_NOTIMPL; }

// --- IObjectWithSite ---

IFACEMETHODIMP WebViewVideoPreviewHandler::SetSite(IUnknown* pUnkSite)
{
    m_site = pUnkSite;
    m_frame.Reset();
    if (m_site) m_site.As(&m_frame);
    return S_OK;
}

IFACEMETHODIMP WebViewVideoPreviewHandler::GetSite(REFIID riid, void** ppvSite)
{
    if (!ppvSite) return E_POINTER;
    if (!m_site) return E_FAIL;
    return m_site->QueryInterface(riid, ppvSite);
}



IFACEMETHODIMP WebViewVideoPreviewHandler::DoPreview()
{
    if (!m_hwndParent || m_filePath.empty()) return E_FAIL;

    if (!m_hwndPreview) {
        m_hwndPreview = CreateVideoWindow(WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPCHILDREN,
                                          0, m_hwndParent);
        if (!m_hwndPreview) return E_FAIL;
        MoveWindow(m_hwndPreview, m_rc.left, m_rc.top,
                   m_rc.right - m_rc.left, m_rc.bottom - m_rc.top, TRUE);
    }
    ShowWindow(m_hwndPreview, SW_SHOWNA);

    // FAST PATH: WebView already exists from a previous preview. Reparent, remap, reload.
    if (m_webView) {
        m_nativePlayer.reset();
        if (FAILED(SetPlayerWindow(m_hwndPreview))) return E_FAIL;
        ResizePlayer();
        LoadVideoIntoWebView();
        m_controller->put_IsVisible(TRUE);
        return S_OK;
    }

    // COLD START: First preview ever on this instance.
    if (m_isInitializing) return S_OK;
    m_isInitializing = true;

    LoadSettings();

    PWSTR localLowPath = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppDataLow, 0, NULL, &localLowPath))) {
        m_isInitializing = false;
        return E_FAIL;
    }

    std::wstring userDataFolder = std::wstring(localLowPath) + L"\\WebView2VideoPreview";
    CoTaskMemFree(localLowPath);

    auto options = Make<CoreWebView2EnvironmentOptions>();
    options->put_AdditionalBrowserArguments(L"--autoplay-policy=no-user-gesture-required");

    ComPtr<IPreviewHandler> self(this);

    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr, userDataFolder.c_str(), options.Get(),
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this, self](HRESULT res, ICoreWebView2Environment* env) -> HRESULT {
                if (FAILED(res)) { m_isInitializing = false; return res; }
                if (!m_hwndPreview || m_filePath.empty()) {
                    m_isInitializing = false;
                    return S_OK;
                }
                m_env = env;
                return CreatePlayerController();
            }).Get());

    if (FAILED(hr)) {
        m_isInitializing = false;
        CreateFallbackWindow(L"WebView2 failed to initialize.");
    }
    return S_OK;
}

HRESULT WebViewVideoPreviewHandler::CreatePlayerController()
{
    ComPtr<ICoreWebView2Environment3> environment;
    if (FAILED(m_env.As(&environment)) ||
        FAILED(DCompositionCreateDevice(nullptr, IID_PPV_ARGS(&m_compositionDevice))) ||
        FAILED(m_compositionDevice->CreateVisual(&m_playerVisual))) {
        ResetComposition();
        return CreateWindowedController();
    }

    ComPtr<IPreviewHandler> self(this);
    const HRESULT result = environment->CreateCoreWebView2CompositionController(
        m_hwndPreview, Callback<ICoreWebView2CreateCoreWebView2CompositionControllerCompletedHandler>(
            [this, self](HRESULT status, ICoreWebView2CompositionController* composition) -> HRESULT {
                ComPtr<ICoreWebView2Controller> controller;
                if (SUCCEEDED(status) && composition &&
                    SUCCEEDED(composition->QueryInterface(IID_PPV_ARGS(&controller)))) {
                    if (!m_hwndPreview || m_filePath.empty()) {
                        controller->Close();
                        ResetComposition();
                        m_isInitializing = false;
                        return S_OK;
                    }
                    m_composition = composition;
                    if (SUCCEEDED(composition->put_RootVisualTarget(m_playerVisual.Get())) &&
                        SUCCEEDED(StartPlayer(controller.Get()))) return S_OK;
                    controller->Close();
                    m_controller.Reset();
                }
                ResetComposition();
                return CreateWindowedController();
            }).Get());
    if (SUCCEEDED(result)) return result;
    ResetComposition();
    return CreateWindowedController();
}

HRESULT WebViewVideoPreviewHandler::CreateWindowedController()
{
    m_isInitializing = true;
    ComPtr<IPreviewHandler> self(this);
    const HRESULT result = m_env->CreateCoreWebView2Controller(
        m_hwndPreview, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
            [this, self](HRESULT status, ICoreWebView2Controller* controller) -> HRESULT {
                m_isInitializing = false;
                if (SUCCEEDED(status) && controller) status = StartPlayer(controller);
                if (FAILED(status) && m_hwndPreview && !m_filePath.empty())
                    CreateFallbackWindow(L"WebView2 failed to initialize.");
                return status;
            }).Get());
    if (FAILED(result)) {
        m_isInitializing = false;
        CreateFallbackWindow(L"WebView2 failed to initialize.");
    }
    return result;
}

HRESULT WebViewVideoPreviewHandler::StartPlayer(ICoreWebView2Controller* controller)
{
    m_isInitializing = false;
    if (!m_hwndPreview || m_filePath.empty()) {
        controller->Close();
        return S_OK;
    }

    m_controller = controller;
    HRESULT result = SetPlayerWindow(m_hwndPreview);
    if (SUCCEEDED(result)) result = m_controller->get_CoreWebView2(&m_webView);
    if (FAILED(result)) {
        controller->Close();
        m_controller.Reset();
        return result;
    }

    ResizePlayer();
    m_controller->put_IsVisible(TRUE);
    ComPtr<ICoreWebView2Settings> settings;
    if (SUCCEEDED(m_webView->get_Settings(&settings))) {
        settings->put_AreDefaultContextMenusEnabled(FALSE);
        settings->put_IsScriptEnabled(TRUE);
        settings->put_IsWebMessageEnabled(TRUE);
    }
    ConnectPlayerEvents();
    LoadVideoIntoWebView();
    return S_OK;
}

void WebViewVideoPreviewHandler::LoadVideoIntoWebView()
{
    if (!m_webView) return;
    ResetSeekKeys();

    try {
        std::filesystem::path path(m_filePath);
        std::wstring directory = path.parent_path().wstring();
        std::wstring filename = path.filename().wstring();
        std::wstring encodedFilename = UrlEncodeFilename(filename);
        if (encodedFilename.empty() && !filename.empty()) {
            CreateFallbackWindow(L"Filename contains invalid characters.");
            return;
        }
        auto mp4 = InspectMp4ForPreview(path);
        m_av1Color = m_av1RequestsIntercepted ? std::move(mp4.av1Color) : Av1ColorOverride{};
        m_av1ResourceUrl.clear();
        if (!m_av1Color.primariesOffsets.empty()) {
            m_av1ResourceUrl = L"http://preview-av1.local/" + std::to_wstring(++m_av1ResourceSequence) + L".mp4";
        }
        const auto mediaId = std::to_wstring(++m_mediaSequence);
        m_unsupportedMessage = L"media-unsupported:" + mediaId;
        m_missingVideoMessage = mp4.hasMpeg4Part2Video ? L"media-without-picture:" + mediaId : std::wstring{};
        m_playerMedia = (m_av1ResourceUrl.empty() ? L"http://preview.local/" + encodedFilename : m_av1ResourceUrl) +
                        L"\n" + mediaId + L"\n" + ReadVideoSubtitle(FindVideoSubtitle(path));
        const bool sameFolder = directory == m_lastDirectory;

        if (!sameFolder) {
            // Remap virtual host to the new directory
            ComPtr<ICoreWebView2_3> webView3;
            if (SUCCEEDED(m_webView.As(&webView3))) {
                webView3->SetVirtualHostNameToFolderMapping(
                    L"preview.local", directory.c_str(),
                    COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY_CORS);
            }
            m_lastDirectory = directory;
        }

        if (sameFolder && m_playerReady) {
            m_webView->PostWebMessageAsString(m_playerMedia.c_str());
            return;
        }
        m_playerReady = false;
        const std::wstring htmlPayload =
            L"<!DOCTYPE html><html style='margin:0;padding:0;overflow:hidden;background:#000;'>"
            L"<meta charset='utf-8'><style>"
            L"#video-surface { position:absolute; inset:0 0 64px; padding:0; border:0;"
            L"background:transparent; cursor:pointer; }"
            L"#fullscreen { position:absolute; top:8px; right:8px; padding:5px 9px;"
            L"font:12px system-ui; color:white; background:#181818d9; border:1px solid #ffffff80;"
            L"border-radius:4px; cursor:pointer; }"
            L"</style>"
            L"<body style='margin:0;padding:0;background:#000;'>"
            L"<video id='player' tabindex='0' style='width:100vw;height:100vh;object-fit:contain;' "
            L"controls controlslist='nofullscreen' loop></video>"
            L"<button id='video-surface' type='button' aria-label='播放或暂停'></button>"
            L"<button id='fullscreen' type='button' title='全屏 (Enter)' aria-pressed='false'>全屏</button>"
            L"<script>const player = document.getElementById('player');"
            L"const videoSurface = document.getElementById('video-surface');"
            L"const fullscreenButton = document.getElementById('fullscreen'); const nativeInput = " +
            std::wstring(m_composition ? L"true" : L"false") + L"; const autoplay = " +
            std::wstring(m_autoplay ? L"true" : L"false") + L"; player.volume = " +
            std::to_wstring(m_volume) + L" / 100; const seekStepSeconds = " +
            std::to_wstring(PreviewKeyboard::SeekStepSeconds) + L"; const seekRepeatSeconds = " +
            std::to_wstring(PreviewKeyboard::SeekRepeatSeconds) + L"; const seekHoldDelay = " +
            std::to_wstring(PreviewKeyboard::SeekHoldDelayMs) + L"; const seekRepeatInterval = " +
            std::to_wstring(PreviewKeyboard::SeekRepeatIntervalMs) + L";" + PreviewPlayerScript + L"</script></body></html>";
        m_webView->NavigateToString(htmlPayload.c_str());
    } catch (...) {
        CreateFallbackWindow(L"Error loading file path.");
    }
}

HWND WebViewVideoPreviewHandler::CreateVideoWindow(DWORD style, DWORD exStyle, HWND parent)
{
    HWND window = CreateWindowExW(exStyle, L"STATIC", L"Video Preview", style,
                                  0, 0, 0, 0, parent, nullptr, g_hModule, nullptr);
    if (window && !SetWindowSubclass(window, VideoWindowProc, 1, reinterpret_cast<DWORD_PTR>(this))) {
        DestroyWindow(window);
        return nullptr;
    }
    return window;
}

void WebViewVideoPreviewHandler::ResetComposition()
{
    if (m_composition) m_composition->put_RootVisualTarget(nullptr);
    if (m_compositionTarget) m_compositionTarget->SetRoot(nullptr);
    if (m_compositionDevice) m_compositionDevice->Commit();
    m_composition.Reset();
    m_compositionTarget.Reset();
    m_playerVisual.Reset();
    m_compositionDevice.Reset();
    m_trackingMouse = false;
}

HRESULT WebViewVideoPreviewHandler::SetPlayerWindow(HWND window)
{
    if (m_nativePlayer) {
        const HWND previous = GetParent(m_nativePlayer->Window());
        if (!m_nativePlayer->Attach(window)) return E_FAIL;
        MarkPlayerKeyboardWindow(window, previous);
        return S_OK;
    }
    if (!m_composition) return m_controller->put_ParentWindow(window);

    HWND previous = nullptr;
    m_controller->get_ParentWindow(&previous);
    if (previous == window && m_compositionTarget) return S_OK;

    ComPtr<IDCompositionTarget> target;
    HRESULT result = m_compositionDevice->CreateTargetForHwnd(window, TRUE, &target);
    if (FAILED(result)) return result;

    if (m_compositionTarget) m_compositionTarget->SetRoot(nullptr);
    result = target->SetRoot(m_playerVisual.Get());
    if (SUCCEEDED(result)) result = m_controller->put_ParentWindow(window);
    if (SUCCEEDED(result)) result = m_compositionDevice->Commit();
    if (FAILED(result)) {
        target->SetRoot(nullptr);
        if (m_compositionTarget) m_compositionTarget->SetRoot(m_playerVisual.Get());
        if (previous) m_controller->put_ParentWindow(previous);
        m_compositionDevice->Commit();
        return result;
    }

    m_compositionTarget = std::move(target);
    MarkPlayerKeyboardWindow(window, previous);
    m_trackingMouse = false;
    return S_OK;
}

void WebViewVideoPreviewHandler::MarkPlayerKeyboardWindow(HWND window, HWND previous)
{
    if (previous && previous != window) RemovePropW(previous, PreviewKeyboard::WindowProperty);
    SetPropW(window, PreviewKeyboard::WindowProperty, PreviewKeyboard::WindowMarker(window != m_hwndPreview));
    m_keyboardRelayUntil = 0;
    ResetSeekKeys();
}

void WebViewVideoPreviewHandler::StartNativeFallback()
{
    m_unsupportedMessage.clear();
    m_missingVideoMessage.clear();
    const HWND parent = m_hwndFullscreen ? m_hwndFullscreen : m_hwndPreview;
    if (!parent || m_filePath.empty() || m_nativePlayer || !m_controller) return;

    auto native = std::make_unique<NativePreviewPlayer>();
    const auto file = m_filePath;
    if (!native->Open(parent, file, m_volume / 100.0, m_autoplay) || file != m_filePath ||
        parent != (m_hwndFullscreen ? m_hwndFullscreen : m_hwndPreview)) return;
    m_nativePlayer = std::move(native);
    m_controller->put_IsVisible(FALSE);
    // The composition target sits above child HWNDs. Detach it before showing the native controls.
    if (m_compositionTarget) {
        m_compositionTarget->SetRoot(nullptr);
        m_compositionDevice->Commit();
        m_compositionTarget.Reset();
    }
    if (m_playerReady) m_webView->PostWebMessageAsString(L"");
    MarkPlayerKeyboardWindow(parent, nullptr);
    ResizePlayer();
}

bool WebViewVideoPreviewHandler::ForwardPlayerMouse(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (!m_composition || m_nativePlayer || window != (m_hwndFullscreen ? m_hwndFullscreen : m_hwndPreview)) return false;

    POINT point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
    UINT mouseData = 0;
    switch (message) {
    case WM_MOUSEMOVE:
        if (!m_trackingMouse) {
            TRACKMOUSEEVENT tracking{ sizeof(TRACKMOUSEEVENT), TME_LEAVE, window, 0 };
            m_trackingMouse = TrackMouseEvent(&tracking) != FALSE;
        }
        break;
    case WM_MOUSELEAVE:
        m_trackingMouse = false;
        break;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        SetCapture(window);
        break;
    case WM_LBUTTONUP:
        if (GetCapture() == window) ReleaseCapture();
        break;
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
        ScreenToClient(window, &point);
        mouseData = static_cast<UINT>(GET_WHEEL_DELTA_WPARAM(wParam));
        break;
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
        break;
    default:
        return false;
    }
    m_composition->SendMouseInput(static_cast<COREWEBVIEW2_MOUSE_EVENT_KIND>(message),
        static_cast<COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS>(GET_KEYSTATE_WPARAM(wParam)), mouseData, point);
    if (message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK || message == WM_LBUTTONUP) {
        // WebView2 may focus its input window while processing the click.
        SetFocus();
        if (message == WM_LBUTTONUP) PostMessageW(window, PlayerFocusMessage, 0, 0);
    }
    return true;
}

LRESULT CALLBACK WebViewVideoPreviewHandler::VideoWindowProc(HWND hwnd, UINT message, WPARAM wParam,
                                                            LPARAM lParam, UINT_PTR id, DWORD_PTR data)
{
    auto* self = reinterpret_cast<WebViewVideoPreviewHandler*>(data);
    switch (message) {
    case WM_SIZE:
        if (hwnd == (self->m_hwndFullscreen ? self->m_hwndFullscreen : self->m_hwndPreview)) {
            self->ResizePlayer();
        }
        break;
    case WM_ERASEBKGND: {
        RECT client{};
        GetClientRect(hwnd, &client);
        FillRect(reinterpret_cast<HDC>(wParam), &client, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        return 1;
    }
    case WM_MOUSEACTIVATE:
        return MA_ACTIVATE;
    case WM_NCHITTEST:
        if (self->m_composition || self->m_nativePlayer) return HTCLIENT;
        break;
    case WM_SETCURSOR:
        if (self->m_composition && !self->m_nativePlayer && LOWORD(lParam) == HTCLIENT) {
            HCURSOR cursor = nullptr;
            if (SUCCEEDED(self->m_composition->get_Cursor(&cursor)) && cursor) {
                SetCursor(cursor);
                return TRUE;
            }
        }
        break;
    case WM_GETDLGCODE:
        return DLGC_WANTARROWS | DLGC_WANTCHARS |
            (self->IsPlayerKey(static_cast<UINT>(wParam)) ? DLGC_WANTMESSAGE : 0);
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        if (!self->m_composition) self->SetFocus();
        [[fallthrough]];
    case WM_LBUTTONUP:
    case WM_MOUSEMOVE:
    case WM_MOUSELEAVE:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
        if (self->ForwardPlayerMouse(hwnd, message, wParam, lParam)) return 0;
        break;
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_CHAR:
        if (self->HandlePlayerKeyMessage(message, static_cast<UINT>(wParam), (lParam & (1L << 30)) != 0)) {
            return 0;
        }
        break;
    case WM_KILLFOCUS:
        self->m_keyboardRelayUntil = 0;
        self->ResetSeekKeys();
        if (!reinterpret_cast<HWND>(wParam) ||
            !IsChild(hwnd, reinterpret_cast<HWND>(wParam))) self->m_spaceKeyHandled = false;
        break;
    case PreviewKeyboard::RelayMessage: {
        const bool repeated = lParam == PreviewKeyboard::RelayRepeatTag;
        if ((!repeated && lParam != PreviewKeyboard::RelayTag) || !GetPropW(hwnd, PreviewKeyboard::WindowProperty) ||
            !self->IsPlayerWindow(hwnd) || GetForegroundWindow() != GetAncestor(hwnd, GA_ROOT) ||
            QueryPreviewFocus(hwnd) != hwnd || !IsWindowVisible(hwnd)) return 0;

        const auto now = GetTickCount64();
        const UINT key = static_cast<UINT>(wParam);
        // Allow normal scheduling jitter, but collapse any repeats that queued while the UI was busy.
        constexpr auto repeatGuard = PreviewKeyboard::SeekRepeatIntervalMs * 3 / 4;
        if (repeated) {
            if (PreviewKeyboard::IsSeekKey(key) && key == self->m_relaySeekKey &&
                now < self->m_keyboardRelayUntil && now >= self->m_relayRepeatAfter) {
                self->m_relayRepeatAfter = now + repeatGuard;
                self->RunPlayerKey(key, true);
            }
        } else if (wParam == PreviewKeyboard::KeepAlive) {
            if (now >= self->m_keyboardRelayUntil) self->ResetSeekKeys();
            self->m_keyboardRelayUntil = now + 800;
        } else if (PreviewKeyboard::IsShortcut(key) || (key == VK_ESCAPE && hwnd == self->m_hwndFullscreen)) {
            if (PreviewKeyboard::IsSeekKey(key)) {
                self->m_relaySeekKey = key;
                self->m_relayRepeatAfter = now + repeatGuard;
            }
            self->RunPlayerKey(key);
        }
        return 0;
    }
    case NativePreviewPlayer::ActionMessage:
        if (self->m_nativePlayer && self->m_nativePlayer->Window() == reinterpret_cast<HWND>(lParam) &&
            hwnd == (self->m_hwndFullscreen ? self->m_hwndFullscreen : self->m_hwndPreview) &&
            GetForegroundWindow() == GetAncestor(hwnd, GA_ROOT)) {
            self->SetFocus();
            if (wParam == VK_RETURN) self->RunPlayerKey(VK_RETURN);
        }
        return 0;
    case PlayerFullscreenMessage:
        if (hwnd == self->m_hwndFullscreen) self->RequestExitFullscreen();
        else if (hwnd == self->m_hwndPreview && wParam == VK_RETURN) self->EnterFullscreen();
        return 0;
    case PlayerFocusMessage:
        if (hwnd == (self->m_hwndFullscreen ? self->m_hwndFullscreen : self->m_hwndPreview)) {
            self->FocusClickedPlayer();
        }
        return 0;
    case WM_CLOSE:
        if (hwnd == self->m_hwndFullscreen) {
            self->RequestExitFullscreen();
            return 0;
        }
        break;
    case WM_NCDESTROY:
        RemovePropW(hwnd, PreviewKeyboard::WindowProperty);
        if (hwnd == self->m_hwndPreview) self->m_hwndPreview = nullptr;
        if (hwnd == self->m_hwndFullscreen) self->m_hwndFullscreen = nullptr;
        RemoveWindowSubclass(hwnd, VideoWindowProc, id);
        break;
    }
    return DefSubclassProc(hwnd, message, wParam, lParam);
}

void WebViewVideoPreviewHandler::ResizePlayer()
{
    if (m_nativePlayer) {
        m_nativePlayer->Resize(m_hwndFullscreen != nullptr);
        return;
    }
    const HWND parent = m_hwndFullscreen ? m_hwndFullscreen : m_hwndPreview;
    RECT bounds{};
    if (m_controller && parent && GetClientRect(parent, &bounds)) {
        m_controller->put_Bounds(bounds);
        m_controller->NotifyParentWindowPositionChanged();
    }
}

void WebViewVideoPreviewHandler::EnterFullscreen()
{
    if (!m_controller || !m_hwndPreview || m_hwndFullscreen || m_filePath.empty()) return;

    MONITORINFO monitor{ sizeof(MONITORINFO) };
    if (!GetMonitorInfoW(MonitorFromWindow(m_hwndPreview, MONITOR_DEFAULTTONEAREST), &monitor)) {
        RequestExitFullscreen();
        return;
    }

    HWND window = CreateVideoWindow(WS_POPUP | WS_CLIPCHILDREN, WS_EX_TOOLWINDOW, nullptr);
    if (!window) {
        RequestExitFullscreen();
        return;
    }
    const auto& bounds = monitor.rcMonitor;
    if (!SetWindowPos(window, HWND_TOP, bounds.left, bounds.top, bounds.right - bounds.left,
                      bounds.bottom - bounds.top, SWP_NOACTIVATE) ||
        FAILED(SetPlayerWindow(window))) {
        DestroyWindow(window);
        RequestExitFullscreen();
        return;
    }

    m_hwndFullscreen = window;
    ResizePlayer();
    ShowWindow(window, SW_SHOW);
    SetForegroundWindow(window);
    SetFocus();
    if (!m_nativePlayer && m_playerReady) m_webView->PostWebMessageAsString(L"fullscreen:on");
}

void WebViewVideoPreviewHandler::LeaveFullscreen(bool restoreFocus)
{
    if (!m_hwndFullscreen) return;

    const HWND window = m_hwndFullscreen;
    const bool returnFocus = restoreFocus && GetForegroundWindow() == window;
    m_hwndFullscreen = nullptr;
    if (m_controller && m_hwndPreview && SUCCEEDED(SetPlayerWindow(m_hwndPreview))) {
        ResizePlayer();
        if (!m_nativePlayer && m_playerReady) m_webView->PostWebMessageAsString(L"fullscreen:off");
    } else if (m_controller) {
        m_nativePlayer.reset();
        ResetComposition();
        m_controller->Close();
        m_controller.Reset();
        m_webView.Reset();
        m_playerReady = false;
        m_lastDirectory.clear();
    }
    DestroyWindow(window);

    if (returnFocus && m_controller) {
        SetForegroundWindow(GetAncestor(m_hwndPreview, GA_ROOT));
        SetFocus();
    }
}

void WebViewVideoPreviewHandler::RequestExitFullscreen()
{
    if (!m_nativePlayer && m_webView) {
        m_webView->ExecuteScript(L"if (document.fullscreenElement) document.exitFullscreen();", nullptr);
    }
    LeaveFullscreen(true);
}

void WebViewVideoPreviewHandler::FocusClickedPlayer()
{
    const HWND window = m_hwndFullscreen ? m_hwndFullscreen : m_hwndPreview;
    if (!window || m_filePath.empty() || !IsWindowVisible(window)) return;

    const HWND foreground = GetForegroundWindow();
    POINT cursor{};
    RECT bounds{};
    if (!foreground || foreground != GetAncestor(window, GA_ROOT) ||
        !GetCursorPos(&cursor) || !GetWindowRect(window, &bounds) || !PtInRect(&bounds, cursor)) {
        return;
    }

    if (m_composition || !HasPlayerFocus()) SetFocus();
}

bool WebViewVideoPreviewHandler::IsPlayerWindow(HWND window) const
{
    const HWND parent = m_hwndFullscreen ? m_hwndFullscreen : m_hwndPreview;
    return parent && window && (window == parent || IsChild(parent, window));
}

bool WebViewVideoPreviewHandler::HasPlayerFocus() const
{
    const HWND parent = m_hwndFullscreen ? m_hwndFullscreen : m_hwndPreview;
    return parent && IsPlayerWindow(QueryPreviewFocus(parent));
}

bool WebViewVideoPreviewHandler::IsPlayerKey(UINT key) const
{
    if (m_filePath.empty()) return false;
    if (key == VK_ESCAPE) return m_hwndFullscreen != nullptr;
    if (m_nativePlayer ? !m_nativePlayer->IsReady() : !m_playerReady) return false;
    return PreviewKeyboard::IsShortcut(key) &&
           GetKeyState(VK_CONTROL) >= 0 && GetKeyState(VK_MENU) >= 0 && GetKeyState(VK_SHIFT) >= 0 &&
           GetKeyState(VK_LWIN) >= 0 && GetKeyState(VK_RWIN) >= 0;
}


void WebViewVideoPreviewHandler::ResetSeekKeys()
{
    m_seekRepeat.Release();
    m_relaySeekKey = 0;
    m_relayRepeatAfter = 0;
}

bool WebViewVideoPreviewHandler::HandlePlayerKeyMessage(UINT message, UINT key, bool repeated)
{
    if (message != WM_KEYDOWN && message != WM_KEYUP && message != WM_CHAR) return false;
    const bool seekKey = PreviewKeyboard::IsSeekKey(key);
    if (message == WM_KEYUP) {
        if (key == VK_SPACE) m_spaceKeyHandled = false;
        if (seekKey) m_seekRepeat.Release(key);
    }
    if (!IsPlayerKey(key)) {
        if (seekKey && message == WM_KEYDOWN) m_seekRepeat.Release();
        return false;
    }

    // The relay owns the focused player's shortcuts while its keep-alive is current.
    const auto now = GetTickCount64();
    if (now < m_keyboardRelayUntil) return message != WM_CHAR || key == VK_SPACE || key == VK_RETURN;

    if (seekKey && message == WM_KEYDOWN) {
        if (!repeated) {
            m_seekRepeat.Press(key, now);
            RunPlayerKey(key);
        } else if (m_seekRepeat.Due(key, now) && HasPlayerFocus()) {
            RunPlayerKey(key, true);
        }
        return true;
    }

    if (message == WM_CHAR) {
        if (key == VK_SPACE && !repeated && !m_spaceKeyHandled) RunPlayerKey(key);
        return key == VK_SPACE || key == VK_RETURN;
    }
    if (message == WM_KEYDOWN && !repeated) {
        if (key != VK_SPACE || !m_spaceKeyHandled) {
            if (key == VK_SPACE) m_spaceKeyHandled = true;
            RunPlayerKey(key);
        }
    }
    return true;
}

void WebViewVideoPreviewHandler::RunPlayerKey(UINT key, bool repeated)
{
    if (m_filePath.empty() || (!m_nativePlayer && (!m_webView || !m_playerReady))) return;
    if (PreviewKeyboard::IsSeekKey(key)) {
        const int step = repeated ? PreviewKeyboard::SeekRepeatSeconds : PreviewKeyboard::SeekStepSeconds;
        const int seconds = key == VK_LEFT ? -step : step;
        if (m_nativePlayer) {
            m_nativePlayer->SeekBy(seconds);
        } else {
            const auto script = L"seekBy(" + std::to_wstring(seconds) + L")";
            m_webView->ExecuteScript(script.c_str(), nullptr);
        }
        return;
    }
    if (key == VK_SPACE && m_nativePlayer) {
        m_nativePlayer->TogglePlayback();
        return;
    }
    switch (key) {
    case VK_SPACE: m_webView->ExecuteScript(L"togglePlayback()", nullptr); break;
    case VK_RETURN:
    case VK_ESCAPE:
        PostMessageW(m_hwndFullscreen ? m_hwndFullscreen : m_hwndPreview, PlayerFullscreenMessage, key, 0);
        break;
    }
}

void WebViewVideoPreviewHandler::ConnectPlayerEvents()
{
    EventRegistrationToken token{};
    m_av1RequestsIntercepted = false;
    if (SUCCEEDED(m_webView->AddWebResourceRequestedFilter(L"http://preview-av1.local/*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL))) {
        m_av1RequestsIntercepted = SUCCEEDED(m_webView->add_WebResourceRequested(
            Callback<ICoreWebView2WebResourceRequestedEventHandler>(
                [this](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                    ComPtr<ICoreWebView2WebResourceRequest> request;
                    if (FAILED(args->get_Request(&request))) return E_FAIL;
                    LPWSTR url = nullptr;
                    const HRESULT result = request->get_Uri(&url);
                    const bool forCurrentFile = SUCCEEDED(result) && url && m_av1ResourceUrl == url;
                    CoTaskMemFree(url);
                    return ServeAv1PreviewResource(m_env.Get(), args,
                        forCurrentFile ? std::filesystem::path(m_filePath) : std::filesystem::path{}, m_av1Color);
                }).Get(), &token));
    }

    m_webView->add_WebMessageReceived(
        Callback<ICoreWebView2WebMessageReceivedEventHandler>(
            [this](ICoreWebView2* sender, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                LPWSTR source = nullptr;
                const bool fromPlayer = SUCCEEDED(args->get_Source(&source)) &&
                    source && wcscmp(source, L"about:blank") == 0;
                CoTaskMemFree(source);
                if (!fromPlayer) return S_OK;

                LPWSTR message = nullptr;
                if (SUCCEEDED(args->TryGetWebMessageAsString(&message)) && message) {
                    if (wcscmp(message, L"player-ready") == 0) {
                        m_playerReady = true;
                        sender->PostWebMessageAsString(m_playerMedia.c_str());
                    } else if (wcscmp(message, L"focus-player") == 0) {
                        FocusClickedPlayer();
                    } else if (!m_nativePlayer && wcscmp(message, L"toggle-fullscreen") == 0) {
                        RunPlayerKey(VK_RETURN);
                    } else if ((!m_unsupportedMessage.empty() && m_unsupportedMessage == message) ||
                               (!m_missingVideoMessage.empty() && m_missingVideoMessage == message)) {
                        StartNativeFallback();
                    }
                }
                CoTaskMemFree(message);
                return S_OK;
            }).Get(), &token);

    m_webView->add_ContainsFullScreenElementChanged(
        Callback<ICoreWebView2ContainsFullScreenElementChangedEventHandler>(
            [this](ICoreWebView2* sender, IUnknown*) -> HRESULT {
                BOOL fullscreen = FALSE;
                if (SUCCEEDED(sender->get_ContainsFullScreenElement(&fullscreen))) {
                    if (fullscreen) EnterFullscreen();
                    else LeaveFullscreen(true);
                }
                return S_OK;
            }).Get(), &token);

    m_controller->add_AcceleratorKeyPressed(
        Callback<ICoreWebView2AcceleratorKeyPressedEventHandler>(
            [this](ICoreWebView2Controller*, ICoreWebView2AcceleratorKeyPressedEventArgs* args) -> HRESULT {
                COREWEBVIEW2_KEY_EVENT_KIND kind;
                UINT key = 0;
                if (FAILED(args->get_KeyEventKind(&kind)) || FAILED(args->get_VirtualKey(&key))) return S_OK;
                if ((kind != COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN && kind != COREWEBVIEW2_KEY_EVENT_KIND_KEY_UP) ||
                    !IsPlayerKey(key)) {
                    return S_OK;
                }
                args->put_Handled(TRUE);
                COREWEBVIEW2_PHYSICAL_KEY_STATUS status{};
                args->get_PhysicalKeyStatus(&status);
                HandlePlayerKeyMessage(kind == COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN ? WM_KEYDOWN : WM_KEYUP,
                                       key, status.WasKeyDown != FALSE);
                return S_OK;
            }).Get(), &token);

    m_controller->add_MoveFocusRequested(
        Callback<ICoreWebView2MoveFocusRequestedEventHandler>(
            [this](ICoreWebView2Controller*, ICoreWebView2MoveFocusRequestedEventArgs* args) -> HRESULT {
                if (m_frame && !m_hwndFullscreen) {
                    MSG tab{};
                    tab.hwnd = m_hwndPreview;
                    tab.message = WM_KEYDOWN;
                    tab.wParam = VK_TAB;
                    if (m_frame->TranslateAccelerator(&tab) == S_OK) args->put_Handled(TRUE);
                }
                return S_OK;
            }).Get(), &token);
}

// --- Helpers ---

void WebViewVideoPreviewHandler::LoadSettings()
{
    wchar_t modulePath[MAX_PATH];
    GetModuleFileNameW(g_hModule, modulePath, MAX_PATH);

    std::wstring iniPath = modulePath;
    size_t extPos = iniPath.find_last_of(L".");
    if (extPos != std::wstring::npos) {
        iniPath = iniPath.substr(0, extPos) + L".ini";
    }

    int vol = GetPrivateProfileIntW(L"Settings", L"Volume", 50, iniPath.c_str());
    m_volume = std::clamp(vol, 0, 100);

    wchar_t buf[16] = {0};
    GetPrivateProfileStringW(L"Settings", L"Autoplay", L"true",
                             buf, _countof(buf), iniPath.c_str());
    std::wstring val = buf;
    std::transform(val.begin(), val.end(), val.begin(),
                   [](wchar_t c){ return static_cast<wchar_t>(std::towlower(c)); });
    m_autoplay = (val != L"false" && val != L"0" && val != L"no");
}

// Percent-encodes a UTF-16 filename per RFC 3986 by first transcoding to UTF-8
// and then escaping every byte outside the unreserved ASCII set. Returning a
// string of pure ASCII keeps the result safe to drop into both HTML attribute
// and JS string-literal contexts — do not widen the safe-list to include
// quotes, angle brackets, &, or backslash without revisiting LoadVideoIntoWebView.
// Returns empty on malformed UTF-16 (e.g. lone surrogates); caller must handle.
std::wstring WebViewVideoPreviewHandler::UrlEncodeFilename(const std::wstring& filename)
{
    if (filename.empty()) return L"";

    int required = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS,
        filename.data(), static_cast<int>(filename.size()),
        nullptr, 0, nullptr, nullptr);
    if (required <= 0) return L"";

    std::string utf8(static_cast<size_t>(required), '\0');
    int written = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS,
        filename.data(), static_cast<int>(filename.size()),
        utf8.data(), required, nullptr, nullptr);
    if (written != required) return L"";

    static constexpr wchar_t kHex[] = L"0123456789ABCDEF";

    std::wstring encoded;
    encoded.reserve(utf8.size() * 3);

    for (unsigned char c : utf8) {
        const bool unreserved =
            (c >= 'A' && c <= 'Z') ||
            (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            encoded.push_back(static_cast<wchar_t>(c));
        } else {
            encoded.push_back(L'%');
            encoded.push_back(kHex[c >> 4]);
            encoded.push_back(kHex[c & 0x0F]);
        }
    }
    return encoded;
}

void WebViewVideoPreviewHandler::CreateFallbackWindow(const wchar_t* message)
{
    if (!m_hwndParent) return;

    int width = m_rc.right - m_rc.left;
    int height = m_rc.bottom - m_rc.top;

    m_hwndFallback = CreateWindowW(
        L"STATIC", message,
        SS_CENTER | SS_CENTERIMAGE | WS_CHILD | WS_VISIBLE,
        m_rc.left, m_rc.top, width, height,
        m_hwndParent, nullptr, nullptr, nullptr);

    if (m_hwndFallback) {
        HFONT hFont = CreateFontW(16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        SendMessage(m_hwndFallback, WM_SETFONT, reinterpret_cast<WPARAM>(hFont), TRUE);
    }
}
