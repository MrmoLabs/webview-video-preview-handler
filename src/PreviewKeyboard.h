#pragma once

#include <windows.h>

namespace PreviewKeyboard
{
inline constexpr wchar_t WindowProperty[] = L"MrmoLabs.ExplorerVideoPreview.KeyboardTarget.v2";
inline constexpr wchar_t SessionMutex[] = L"Local\\MrmoLabs.ExplorerVideoPreview.KeyboardRelay";
inline constexpr UINT RelayMessage = WM_APP + 3;
inline constexpr LPARAM RelayTag = 0x5649444b;
inline constexpr LPARAM RelayRepeatTag = 0x56494452;
inline constexpr ULONGLONG SeekHoldDelayMs = 400;
inline constexpr ULONGLONG SeekRepeatIntervalMs = 160;
inline constexpr int SeekStepSeconds = 5;
inline constexpr int SeekRepeatSeconds = 2;
inline constexpr WPARAM KeepAlive = 0;

inline bool IsSeekKey(UINT key)
{
    return key == VK_LEFT || key == VK_RIGHT;
}

inline bool IsShortcut(UINT key)
{
    return IsSeekKey(key) || key == VK_SPACE || key == VK_RETURN;
}

class SeekRepeat
{
public:
    void Press(UINT key, ULONGLONG now)
    {
        m_key = key;
        m_next = now + SeekHoldDelayMs;
    }

    void Release(UINT key = 0)
    {
        if (!key || key == m_key) m_key = 0;
    }

    UINT Key() const { return m_key; }

    bool Due(UINT key, ULONGLONG now)
    {
        if (!key || key != m_key || now < m_next) return false;
        m_next = now + SeekRepeatIntervalMs;
        return true;
    }

private:
    UINT m_key = 0;
    ULONGLONG m_next = 0;
};

inline HANDLE WindowMarker(bool fullscreen)
{
    return reinterpret_cast<HANDLE>(static_cast<INT_PTR>(fullscreen ? 2 : 1));
}
}
