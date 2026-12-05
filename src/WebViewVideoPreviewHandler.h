#pragma once

#include <windows.h>
#include <dcomp.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include <wrl/implements.h>
#include <wrl/event.h>
#include <WebView2.h>
#include <string>
#include <memory>
#include "Av1PreviewCompatibility.h"
#include "PreviewKeyboard.h"

// {8EBA39E2-E4AE-4C0D-9C3B-5F1D8A7E2B4C}
DEFINE_GUID(CLSID_WebViewVideoPreviewHandler,
    0x8EBA39E2, 0xE4AE, 0x4C0D, 0x9C, 0x3B, 0x5F, 0x1D, 0x8A, 0x7E, 0x2B, 0x4C);

using namespace Microsoft::WRL;

class NativePreviewPlayer;

class DECLSPEC_UUID("8EBA39E2-E4AE-4C0D-9C3B-5F1D8A7E2B4C")
WebViewVideoPreviewHandler
    : public RuntimeClass<
          RuntimeClassFlags<ClassicCom>,
          IPreviewHandler,
          IInitializeWithFile,
          IOleWindow,
          IObjectWithSite>
{
public:
    WebViewVideoPreviewHandler();
    ~WebViewVideoPreviewHandler() override;

    // IInitializeWithFile
    IFACEMETHODIMP Initialize(LPCWSTR pszFilePath, DWORD grfMode) override;

    // IPreviewHandler
    IFACEMETHODIMP SetWindow(HWND hwnd, const RECT* prc) override;
    IFACEMETHODIMP SetRect(const RECT* prc) override;
    IFACEMETHODIMP DoPreview() override;
    IFACEMETHODIMP Unload() override;
    IFACEMETHODIMP SetFocus() override;
    IFACEMETHODIMP QueryFocus(HWND* phwnd) override;
    IFACEMETHODIMP TranslateAccelerator(MSG* pmsg) override;

    // IOleWindow
    IFACEMETHODIMP GetWindow(HWND* phwnd) override;
    IFACEMETHODIMP ContextSensitiveHelp(BOOL fEnterMode) override;

    // IObjectWithSite
    IFACEMETHODIMP SetSite(IUnknown* pUnkSite) override;
    IFACEMETHODIMP GetSite(REFIID riid, void** ppvSite) override;

private:
    // --- WebView2 Instance Members ---
    ComPtr<ICoreWebView2Environment> m_env;
    ComPtr<ICoreWebView2Controller>  m_controller;
    ComPtr<ICoreWebView2>            m_webView;
    ComPtr<ICoreWebView2CompositionController> m_composition;
    ComPtr<IDCompositionDevice> m_compositionDevice;
    ComPtr<IDCompositionTarget> m_compositionTarget;
    ComPtr<IDCompositionVisual> m_playerVisual;

    // --- State Management ---
    HWND          m_hwndParent = nullptr;
    HWND          m_hwndPreview = nullptr;
    HWND          m_hwndFullscreen = nullptr;
    HWND          m_hwndFallback = nullptr;
    RECT          m_rc = { 0 };
    std::wstring  m_filePath;
    ComPtr<IUnknown> m_site;
    ComPtr<IPreviewHandlerFrame> m_frame;

    bool m_isInitializing = false;
    bool m_playerReady = false;
    bool m_trackingMouse = false;
    bool m_spaceKeyHandled = false;
    ULONGLONG m_keyboardRelayUntil = 0;
    PreviewKeyboard::SeekRepeat m_seekRepeat;
    UINT m_relaySeekKey = 0;
    ULONGLONG m_relayRepeatAfter = 0;
    std::wstring m_lastDirectory;
    std::wstring m_playerMedia;
    std::wstring m_unsupportedMessage;
    std::wstring m_missingVideoMessage;
    uint64_t m_mediaSequence = 0;
    std::unique_ptr<NativePreviewPlayer> m_nativePlayer;
    Av1ColorOverride m_av1Color;
    std::wstring m_av1ResourceUrl;
    uint64_t m_av1ResourceSequence = 0;
    bool m_av1RequestsIntercepted = false;

    // --- Settings (loaded from INI on cold start) ---
    int  m_volume = 50;
    bool m_autoplay = true;

    // --- Private Internal Methods ---
    HWND CreateVideoWindow(DWORD style, DWORD exStyle, HWND parent);
    static LRESULT CALLBACK VideoWindowProc(HWND hwnd, UINT message, WPARAM wParam,
                                            LPARAM lParam, UINT_PTR id, DWORD_PTR data);
    HRESULT CreatePlayerController();
    HRESULT CreateWindowedController();
    HRESULT StartPlayer(ICoreWebView2Controller* controller);
    void ResetComposition();
    HRESULT SetPlayerWindow(HWND window);
    void MarkPlayerKeyboardWindow(HWND window, HWND previous);
    void StartNativeFallback();
    bool ForwardPlayerMouse(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    void ResizePlayer();
    void EnterFullscreen();
    void LeaveFullscreen(bool restoreFocus);
    void RequestExitFullscreen();
    void FocusClickedPlayer();
    bool IsPlayerWindow(HWND window) const;
    bool HasPlayerFocus() const;
    bool IsPlayerKey(UINT key) const;
    void ResetSeekKeys();
    bool HandlePlayerKeyMessage(UINT message, UINT key, bool repeated);
    void RunPlayerKey(UINT key, bool repeated = false);
    void ConnectPlayerEvents();
    void LoadSettings();
    void LoadVideoIntoWebView();
    void CreateFallbackWindow(const wchar_t* message);
    std::wstring UrlEncodeFilename(const std::wstring& filename);
};
