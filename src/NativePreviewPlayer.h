#pragma once

#include <windows.h>
#include <mfmediaengine.h>
#include <wrl/client.h>
#include <string>

class NativePreviewPlayer
{
public:
    static constexpr UINT ActionMessage = WM_APP + 4;

    NativePreviewPlayer() = default;
    ~NativePreviewPlayer();
    NativePreviewPlayer(const NativePreviewPlayer&) = delete;
    NativePreviewPlayer& operator=(const NativePreviewPlayer&) = delete;

    bool Open(HWND parent, const std::wstring& path, double volume, bool autoplay);
    bool Attach(HWND parent);
    void Resize(bool fullscreen);
    bool IsReady() const { return m_ready; }
    HWND Window() const { return m_panel; }
    void TogglePlayback();
    void SeekBy(double seconds);

private:
    static LRESULT CALLBACK PanelProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    static LRESULT CALLBACK SurfaceProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    static LRESULT CALLBACK TimelineProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    bool CreateControls(HWND parent);
    void DrawButton(const DRAWITEMSTRUCT& item) const;
    void DrawTimeline(HDC dc) const;
    void MoveTimelineThumb(int x);
    HRESULT CreateEngine(const std::wstring& path, double volume, bool autoplay);
    void UpdateControls();
    void UpdateVideo();
    void Seek(double seconds);
    void ReportError();
    void NotifyParent(UINT key);

    Microsoft::WRL::ComPtr<IMFMediaEngine> m_engine;
    Microsoft::WRL::ComPtr<IMFMediaEngineEx> m_renderer;
    HWND m_panel = nullptr;
    HWND m_surface = nullptr;
    HWND m_play = nullptr;
    HWND m_seek = nullptr;
    HWND m_time = nullptr;
    HWND m_fullscreen = nullptr;
    HWND m_status = nullptr;
    HFONT m_font = nullptr;
    UINT m_dpi = 0;
    int m_stageHeight = 0;
    bool m_fullscreenActive = false;
    bool m_paused = true;
    bool m_started = false;
    bool m_ready = false;
    bool m_dragging = false;
};
