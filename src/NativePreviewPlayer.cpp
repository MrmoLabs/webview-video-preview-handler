#include "NativePreviewPlayer.h"

#include <commctrl.h>
#include <mfapi.h>
#include <shlwapi.h>
#include <windowsx.h>
#include <wrl/implements.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <vector>

using namespace Microsoft::WRL;

namespace
{
constexpr UINT_PTR PlaybackTimer = 1;
constexpr int TimelineRange = 10000;
constexpr COLORREF StageColor = RGB(9, 10, 12);
constexpr COLORREF ControlColor = RGB(21, 23, 27);
constexpr COLORREF ButtonColor = RGB(36, 40, 47);
constexpr COLORREF ButtonActive = RGB(52, 61, 71);
constexpr COLORREF Foreground = RGB(239, 243, 249);
constexpr COLORREF Muted = RGB(166, 174, 188);
constexpr COLORREF TrackColor = RGB(69, 76, 88);
constexpr COLORREF Accent = RGB(116, 209, 233);

int Scale(int value, UINT dpi)
{
    return MulDiv(value, dpi ? dpi : 96, 96);
}

void PaintFill(HDC dc, const RECT& rect, COLORREF color)
{
    const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
    const auto previous = SetDCBrushColor(dc, color);
    FillRect(dc, &rect, brush);
    SetDCBrushColor(dc, previous);
}

void PaintRound(HDC dc, const RECT& rect, COLORREF color, int radius)
{
    const auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
    const auto pen = SelectObject(dc, GetStockObject(NULL_PEN));
    const auto previous = SetDCBrushColor(dc, color);
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius, radius);
    SetDCBrushColor(dc, previous);
    SelectObject(dc, pen);
    SelectObject(dc, brush);
}

RECT TimelineChannel(HWND timeline, UINT dpi)
{
    RECT bounds{};
    GetClientRect(timeline, &bounds);
    const int inset = (std::min)(static_cast<int>(bounds.right / 2), Scale(8, dpi));
    const int middle = bounds.bottom / 2;
    const int thickness = (std::max)(1, Scale(4, dpi));
    return { inset, middle - thickness / 2, bounds.right - inset, middle + (thickness + 1) / 2 };
}

class MediaEngineNotify final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IMFMediaEngineNotify, FtmBase>
{
public:
    STDMETHODIMP EventNotify(DWORD event, DWORD_PTR parameter, DWORD) override
    {
        // Playback state is read on the window thread. No window state is used on MF threads.
        if (event == MF_MEDIA_ENGINE_EVENT_NOTIFYSTABLESTATE) SetEvent(reinterpret_cast<HANDLE>(parameter));
        return S_OK;
    }
};

void FormatTime(wchar_t (&buffer)[24], double value)
{
    const auto seconds = static_cast<unsigned long long>(std::clamp(value, 0.0, 99999999.0));
    if (seconds >= 3600) {
        swprintf_s(buffer, L"%llu:%02llu:%02llu", seconds / 3600, seconds / 60 % 60, seconds % 60);
    } else {
        swprintf_s(buffer, L"%llu:%02llu", seconds / 60, seconds % 60);
    }
}
}

NativePreviewPlayer::~NativePreviewPlayer()
{
    if (m_panel) KillTimer(m_panel, PlaybackTimer);
    if (m_engine) m_engine->Shutdown();
    m_renderer.Reset();
    m_engine.Reset();
    if (m_panel) DestroyWindow(m_panel);
    if (m_font) DeleteObject(m_font);
    if (m_started) MFShutdown();
}

bool NativePreviewPlayer::Open(HWND parent, const std::wstring& path, double volume, bool autoplay)
{
    if (!CreateControls(parent)) return false;
    if (FAILED(CreateEngine(path, volume, autoplay)) || !SetTimer(m_panel, PlaybackTimer, 125, nullptr)) {
        ReportError();
    }
    return true;
}

bool NativePreviewPlayer::CreateControls(HWND parent)
{
    INITCOMMONCONTROLSEX common{ sizeof(common), ICC_BAR_CLASSES };
    if (!InitCommonControlsEx(&common)) return false;

    m_panel = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                              0, 0, 0, 0, parent, nullptr, nullptr, nullptr);
    if (!m_panel || !SetWindowSubclass(m_panel, PanelProc, 1, reinterpret_cast<DWORD_PTR>(this))) return false;

    const auto control = [this](PCWSTR type, PCWSTR title, DWORD style) {
        HWND window = CreateWindowExW(0, type, title, WS_CHILD | style, 0, 0, 0, 0,
                                      m_panel, nullptr, nullptr, nullptr);
        if (window) SendMessageW(window, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), FALSE);
        return window;
    };
    m_surface = control(L"STATIC", L"", WS_VISIBLE | WS_CLIPSIBLINGS);
    m_play = control(L"BUTTON", L"播放", WS_VISIBLE | BS_OWNERDRAW | WS_DISABLED);
    m_seek = control(TRACKBAR_CLASSW, L"播放进度", WS_VISIBLE | TBS_HORZ | TBS_NOTICKS | WS_DISABLED);
    m_time = control(L"STATIC", L"0:00 / 0:00", WS_VISIBLE | SS_CENTERIMAGE | SS_LEFT);
    m_fullscreen = control(L"BUTTON", L"全屏", WS_VISIBLE | BS_OWNERDRAW | WS_DISABLED);
    m_status = control(L"STATIC", L"正在尝试 Windows 原生播放…", WS_VISIBLE | SS_CENTERIMAGE | SS_CENTER);
    if (!m_surface || !m_play || !m_seek || !m_time || !m_fullscreen || !m_status ||
        !SetWindowSubclass(m_surface, SurfaceProc, 1, reinterpret_cast<DWORD_PTR>(this)) ||
        !SetWindowSubclass(m_seek, TimelineProc, 1, reinterpret_cast<DWORD_PTR>(this))) return false;

    SendMessageW(m_seek, TBM_SETRANGE, TRUE, MAKELPARAM(0, TimelineRange));
    SendMessageW(m_seek, TBM_SETPAGESIZE, 0, TimelineRange / 10);
    return true;
}

HRESULT NativePreviewPlayer::CreateEngine(const std::wstring& path, double volume, bool autoplay)
{
    HRESULT result = MFStartup(MF_VERSION);
    if (FAILED(result)) return result;
    m_started = true;

    ComPtr<IMFMediaEngineClassFactory> factory;
    result = CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (FAILED(result)) return result;

    auto notify = Make<MediaEngineNotify>();
    if (!notify) return E_OUTOFMEMORY;
    ComPtr<IMFAttributes> attributes;
    result = MFCreateAttributes(&attributes, 2);
    if (SUCCEEDED(result)) result = attributes->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, static_cast<IMFMediaEngineNotify*>(notify.Get()));
    if (SUCCEEDED(result)) result = attributes->SetUINT64(MF_MEDIA_ENGINE_PLAYBACK_HWND, reinterpret_cast<UINT_PTR>(m_surface));
    if (SUCCEEDED(result)) result = factory->CreateInstance(0, attributes.Get(), &m_engine);
    if (SUCCEEDED(result)) result = m_engine.As(&m_renderer);
    if (FAILED(result)) return result;

    m_engine->SetVolume(volume);
    m_engine->SetAutoPlay(autoplay);
    m_engine->SetLoop(TRUE);
    std::vector<wchar_t> url(32768);
    DWORD length = static_cast<DWORD>(url.size());
    result = UrlCreateFromPathW(path.c_str(), url.data(), &length, 0);
    if (result != S_OK) return FAILED(result) ? result : E_INVALIDARG;
    BSTR source = SysAllocString(url.data());
    if (!source) return E_OUTOFMEMORY;
    result = m_engine->SetSource(source);
    SysFreeString(source);
    return result;
}

bool NativePreviewPlayer::Attach(HWND parent)
{
    if (GetParent(m_panel) == parent) return true;
    return SetParent(m_panel, parent) != nullptr;
}

void NativePreviewPlayer::Resize(bool fullscreen)
{
    m_fullscreenActive = fullscreen;
    const UINT dpi = GetDpiForWindow(m_panel);
    if (dpi != m_dpi || !m_font) {
        m_dpi = dpi;
        const auto font = CreateFontW(-Scale(13, dpi), 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE,
                                      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                      CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        if (font) {
            SendMessageW(m_time, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            SendMessageW(m_status, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            if (m_font) DeleteObject(m_font);
            m_font = font;
        }
    }

    RECT bounds{};
    GetClientRect(GetParent(m_panel), &bounds);
    const int width = bounds.right;
    const int height = bounds.bottom;
    const int barHeight = (std::min)(height, Scale(60, dpi));
    m_stageHeight = height - barHeight;
    const int margin = (std::min)(width / 10, Scale(12, dpi));
    const int timelineHeight = (std::min)(barHeight / 2, Scale(18, dpi));
    const int buttonWidth = (std::min)(width / 4, Scale(36, dpi));
    const int buttonHeight = (std::min)(barHeight - timelineHeight, Scale(32, dpi));
    const int buttonTop = m_stageHeight + timelineHeight + (barHeight - timelineHeight - buttonHeight) / 2;
    const int labelLeft = margin + buttonWidth + Scale(10, dpi);
    const int labelWidth = (std::max)(0, width - margin - buttonWidth - labelLeft - Scale(6, dpi));

    int videoWidth = width;
    int videoHeight = m_stageHeight;
    DWORD aspectWidth = 0;
    DWORD aspectHeight = 0;
    if (m_ready && (FAILED(m_engine->GetVideoAspectRatio(&aspectWidth, &aspectHeight)) || !aspectWidth || !aspectHeight)) {
        m_engine->GetNativeVideoSize(&aspectWidth, &aspectHeight);
    }
    if (aspectWidth && aspectHeight && videoWidth && videoHeight) {
        const int fitWidth = MulDiv(videoHeight, aspectWidth, aspectHeight);
        if (fitWidth <= width) videoWidth = (std::max)(1, fitWidth);
        else videoHeight = (std::max)(1, MulDiv(width, aspectHeight, aspectWidth));
    }

    MoveWindow(m_panel, 0, 0, width, height, TRUE);
    MoveWindow(m_surface, (width - videoWidth) / 2, (m_stageHeight - videoHeight) / 2, videoWidth, videoHeight, TRUE);
    MoveWindow(m_seek, margin, m_stageHeight, width - 2 * margin, timelineHeight, TRUE);
    MoveWindow(m_play, margin, buttonTop, buttonWidth, buttonHeight, TRUE);
    MoveWindow(m_time, labelLeft, buttonTop, labelWidth, buttonHeight, TRUE);
    MoveWindow(m_fullscreen, width - margin - buttonWidth, buttonTop, buttonWidth, buttonHeight, TRUE);
    SetWindowTextW(m_fullscreen, fullscreen ? L"退出全屏" : L"全屏");
    const int statusHeight = Scale(32, dpi);
    MoveWindow(m_status, 0, (std::max)(0, (m_stageHeight - statusHeight) / 2), width, statusHeight, TRUE);
    SetWindowPos(m_status, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    ShowWindow(m_panel, SW_SHOWNA);
    InvalidateRect(m_panel, nullptr, TRUE);
    UpdateVideo();
}

void NativePreviewPlayer::UpdateVideo()
{
    if (!m_ready || !m_renderer) return;
    RECT destination{};
    GetClientRect(m_surface, &destination);
    if (destination.right <= 0 || destination.bottom <= 0) return;

    // The window is centered by Win32. The renderer always fills its local client area.
    const MFARGB border{ GetBValue(StageColor), GetGValue(StageColor), GetRValue(StageColor), 255 };
    m_renderer->UpdateVideoStream(nullptr, &destination, &border);
}

void NativePreviewPlayer::DrawButton(const DRAWITEMSTRUCT& item) const
{
    const bool playButton = item.hwndItem == m_play;
    const bool disabled = (item.itemState & ODS_DISABLED) != 0;
    const bool highlighted = (item.itemState & (ODS_SELECTED | ODS_HOTLIGHT | ODS_FOCUS)) != 0;
    const COLORREF background = highlighted ? ButtonActive : ButtonColor;
    const COLORREF ink = disabled ? Muted : Foreground;
    const auto dc = item.hDC;
    const auto rect = item.rcItem;
    PaintFill(dc, rect, ControlColor);
    PaintRound(dc, rect, background, Scale(10, m_dpi));

    const int x = (rect.left + rect.right) / 2;
    const int y = (rect.top + rect.bottom) / 2;
    if (playButton && m_paused) {
        const POINT triangle[] = {
            { x - Scale(4, m_dpi), y - Scale(7, m_dpi) },
            { x - Scale(4, m_dpi), y + Scale(7, m_dpi) },
            { x + Scale(7, m_dpi), y },
        };
        const auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
        const auto pen = SelectObject(dc, GetStockObject(NULL_PEN));
        const auto previous = SetDCBrushColor(dc, ink);
        Polygon(dc, triangle, ARRAYSIZE(triangle));
        SetDCBrushColor(dc, previous);
        SelectObject(dc, pen);
        SelectObject(dc, brush);
    } else if (playButton) {
        const int gap = (std::max)(1, Scale(2, m_dpi));
        const int half = Scale(6, m_dpi);
        const int height = Scale(7, m_dpi);
        PaintRound(dc, { x - half, y - height, x - gap, y + height }, ink, Scale(2, m_dpi));
        PaintRound(dc, { x + gap, y - height, x + half, y + height }, ink, Scale(2, m_dpi));
    } else {
        const auto pen = CreatePen(PS_SOLID, (std::max)(1, Scale(2, m_dpi)), ink);
        if (pen) {
            const auto previous = SelectObject(dc, pen);
            const int outside = Scale(m_fullscreenActive ? 3 : 7, m_dpi);
            const int inside = Scale(m_fullscreenActive ? 7 : 3, m_dpi);
            for (const int sx : { -1, 1 }) {
                for (const int sy : { -1, 1 }) {
                    MoveToEx(dc, x + sx * inside, y + sy * outside, nullptr);
                    LineTo(dc, x + sx * outside, y + sy * outside);
                    LineTo(dc, x + sx * outside, y + sy * inside);
                }
            }
            SelectObject(dc, previous);
            DeleteObject(pen);
        }
    }
    if (item.itemState & ODS_FOCUS) {
        RECT focus = rect;
        InflateRect(&focus, -Scale(3, m_dpi), -Scale(3, m_dpi));
        DrawFocusRect(dc, &focus);
    }
}

void NativePreviewPlayer::DrawTimeline(HDC dc) const
{
    RECT bounds{};
    GetClientRect(m_seek, &bounds);
    PaintFill(dc, bounds, ControlColor);
    const RECT track = TimelineChannel(m_seek, m_dpi);
    if (track.right <= track.left) return;

    const auto value = SendMessageW(m_seek, TBM_GETPOS, 0, 0);
    const int progress = track.left + MulDiv(static_cast<int>(value), track.right - track.left, TimelineRange);
    const int radius = Scale(4, m_dpi);
    PaintRound(dc, track, TrackColor, radius);
    if (!IsWindowEnabled(m_seek)) return;

    if (progress > track.left) {
        PaintRound(dc, { track.left, track.top, progress, track.bottom }, Accent, radius);
    }
    const int middle = (track.top + track.bottom) / 2;
    const int thumb = Scale(5, m_dpi);
    PaintRound(dc, { progress - thumb, middle - thumb, progress + thumb, middle + thumb },
               Accent, thumb * 2);
}

void NativePreviewPlayer::MoveTimelineThumb(int x)
{
    const RECT track = TimelineChannel(m_seek, m_dpi);
    if (track.right <= track.left) return;
    const int pixel = std::clamp<LONG>(x, track.left, track.right) - track.left;
    const int position = MulDiv(pixel, TimelineRange, track.right - track.left);
    SendMessageW(m_seek, TBM_SETPOS, FALSE, position);
    InvalidateRect(m_seek, nullptr, FALSE);
    SendMessageW(m_panel, WM_HSCROLL, TB_THUMBTRACK, reinterpret_cast<LPARAM>(m_seek));
}

void NativePreviewPlayer::ReportError()
{
    KillTimer(m_panel, PlaybackTimer);
    m_ready = false;
    EnableWindow(m_play, FALSE);
    EnableWindow(m_seek, FALSE);
    EnableWindow(m_fullscreen, FALSE);
    SetWindowTextW(m_status, L"Windows 原生播放器也无法打开此视频。");
    ShowWindow(m_status, SW_SHOWNA);
    if (m_engine) m_engine->Shutdown();
    m_renderer.Reset();
    m_engine.Reset();
}

void NativePreviewPlayer::UpdateControls()
{
    if (!m_engine) return;

    ComPtr<IMFMediaError> error;
    if (SUCCEEDED(m_engine->GetError(&error)) && error && error->GetErrorCode() != MF_MEDIA_ENGINE_ERR_NOERROR) {
        ReportError();
        return;
    }
    if (!m_ready) {
        if (m_engine->GetReadyState() < MF_MEDIA_ENGINE_READY_HAVE_CURRENT_DATA) return;
        if (!m_engine->HasVideo()) {
            ReportError();
            return;
        }
        m_ready = true;
        ShowWindow(m_status, SW_HIDE);
        EnableWindow(m_play, TRUE);
        EnableWindow(m_fullscreen, TRUE);
        Resize(m_fullscreenActive);
    }

    const double duration = m_engine->GetDuration();
    const bool seekable = std::isfinite(duration) && duration > 0.0;
    const double position = m_engine->GetCurrentTime();
    const bool havePosition = std::isfinite(position);
    EnableWindow(m_seek, seekable);
    const bool paused = m_engine->IsPaused();
    if (paused != m_paused) {
        m_paused = paused;
        SetWindowTextW(m_play, paused ? L"播放" : L"暂停");
        InvalidateRect(m_play, nullptr, FALSE);
    }
    if (!m_dragging && seekable && havePosition) {
        const auto ticks = static_cast<LPARAM>(std::clamp(position / duration, 0.0, 1.0) * TimelineRange);
        if (ticks != SendMessageW(m_seek, TBM_GETPOS, 0, 0)) {
            SendMessageW(m_seek, TBM_SETPOS, FALSE, ticks);
            InvalidateRect(m_seek, nullptr, FALSE);
        }
    }

    const double displayed = m_dragging && seekable
        ? duration * SendMessageW(m_seek, TBM_GETPOS, 0, 0) / TimelineRange
        : (havePosition ? position : 0.0);
    wchar_t current[24]{}, total[24]{}, text[52]{};
    FormatTime(current, displayed);
    FormatTime(total, seekable ? duration : 0.0);
    swprintf_s(text, L"%s / %s", current, total);
    wchar_t oldText[52]{};
    GetWindowTextW(m_time, oldText, ARRAYSIZE(oldText));
    if (wcscmp(oldText, text) != 0) SetWindowTextW(m_time, text);
}

void NativePreviewPlayer::TogglePlayback()
{
    if (!m_ready) return;
    if (m_engine->IsPaused()) m_engine->Play();
    else m_engine->Pause();
}

void NativePreviewPlayer::Seek(double seconds)
{
    if (!m_ready || !std::isfinite(seconds)) return;
    const double duration = m_engine->GetDuration();
    if (std::isfinite(duration) && duration > 0.0) {
        const double target = std::clamp(seconds, 0.0, duration);
        if (target != m_engine->GetCurrentTime()) m_engine->SetCurrentTime(target);
    }
}

void NativePreviewPlayer::SeekBy(double seconds)
{
    if (m_ready) Seek(m_engine->GetCurrentTime() + seconds);
}

void NativePreviewPlayer::NotifyParent(UINT key)
{
    PostMessageW(GetParent(m_panel), ActionMessage, key, reinterpret_cast<LPARAM>(m_panel));
}

LRESULT CALLBACK NativePreviewPlayer::PanelProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
                                                UINT_PTR id, DWORD_PTR state)
{
    auto* self = reinterpret_cast<NativePreviewPlayer*>(state);
    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(window, &paint);
        RECT bounds{};
        GetClientRect(window, &bounds);
        PaintFill(dc, { bounds.left, bounds.top, bounds.right, self->m_stageHeight }, StageColor);
        PaintFill(dc, { bounds.left, self->m_stageHeight, bounds.right, bounds.bottom }, ControlColor);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        const HDC dc = reinterpret_cast<HDC>(wParam);
        const bool status = reinterpret_cast<HWND>(lParam) == self->m_status;
        SetTextColor(dc, status ? Foreground : Muted);
        SetBkMode(dc, OPAQUE);
        SetBkColor(dc, status ? StageColor : ControlColor);
        SetDCBrushColor(dc, status ? StageColor : ControlColor);
        return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
    }
    case WM_DRAWITEM: {
        const auto* item = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
        if (item && (item->hwndItem == self->m_play || item->hwndItem == self->m_fullscreen)) {
            self->DrawButton(*item);
            return TRUE;
        }
        break;
    }

    case WM_TIMER:
        if (wParam == PlaybackTimer) self->UpdateControls();
        return 0;
    case WM_COMMAND:
        if (HIWORD(wParam) != BN_CLICKED) break;
        if (reinterpret_cast<HWND>(lParam) == self->m_play) {
            self->TogglePlayback();
            self->NotifyParent(0);
            return 0;
        }
        if (reinterpret_cast<HWND>(lParam) == self->m_fullscreen) {
            self->NotifyParent(VK_RETURN);
            return 0;
        }
        break;
    case WM_HSCROLL:
        if (reinterpret_cast<HWND>(lParam) == self->m_seek && self->m_ready) {
            switch (LOWORD(wParam)) {
            case TB_THUMBTRACK:
                self->m_dragging = true;
                break;
            case TB_THUMBPOSITION:
            case TB_ENDTRACK:
                if (!self->m_dragging) {
                    self->NotifyParent(0);
                    return 0;
                }
                self->m_dragging = false;
                [[fallthrough]];
            default: {
                const auto ticks = SendMessageW(self->m_seek, TBM_GETPOS, 0, 0);
                self->Seek(self->m_engine->GetDuration() * ticks / TimelineRange);
                self->NotifyParent(0);
                break;
            }
            }
            return 0;
        }
        break;
    case WM_NCDESTROY:
        KillTimer(window, PlaybackTimer);
        RemoveWindowSubclass(window, PanelProc, id);
        self->m_panel = nullptr;
        break;
    }
    return DefSubclassProc(window, message, wParam, lParam);
}

LRESULT CALLBACK NativePreviewPlayer::SurfaceProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
                                                  UINT_PTR id, DWORD_PTR state)
{
    auto* self = reinterpret_cast<NativePreviewPlayer*>(state);
    switch (message) {
    case WM_NCHITTEST:
        return HTCLIENT;
    case WM_LBUTTONUP:
        self->TogglePlayback();
        self->NotifyParent(0);
        return 0;
    case WM_PAINT:
        {
            PAINTSTRUCT paint{};
            const HDC dc = BeginPaint(window, &paint);
            if (self->m_ready) self->UpdateVideo();
            else PaintFill(dc, paint.rcPaint, StageColor);
            EndPaint(window, &paint);
            return 0;
        }
    case WM_ERASEBKGND:
        return 1;
    case WM_NCDESTROY:
        RemoveWindowSubclass(window, SurfaceProc, id);
        break;
    }
    return DefSubclassProc(window, message, wParam, lParam);
}

LRESULT CALLBACK NativePreviewPlayer::TimelineProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
                                                   UINT_PTR id, DWORD_PTR state)
{
    auto* self = reinterpret_cast<NativePreviewPlayer*>(state);
    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(window, &paint);
        self->DrawTimeline(dc);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_LBUTTONDOWN:
        if (IsWindowEnabled(window)) {
            SetCapture(window);
            self->MoveTimelineThumb(GET_X_LPARAM(lParam));
        }
        return 0;
    case WM_MOUSEMOVE:
        if (GetCapture() != window) break;
        self->MoveTimelineThumb(GET_X_LPARAM(lParam));
        return 0;
    case WM_LBUTTONUP:
        if (GetCapture() != window) break;
        self->MoveTimelineThumb(GET_X_LPARAM(lParam));
        ReleaseCapture();
        return 0;
    case WM_CAPTURECHANGED:
        if (self->m_dragging) {
            SendMessageW(self->m_panel, WM_HSCROLL, TB_ENDTRACK, reinterpret_cast<LPARAM>(window));
        }
        break;
    case WM_NCDESTROY:
        RemoveWindowSubclass(window, TimelineProc, id);
        break;
    }
    return DefSubclassProc(window, message, wParam, lParam);
}
