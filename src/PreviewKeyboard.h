#pragma once

#include <windows.h>

namespace PreviewKeyboard
{
inline constexpr wchar_t WindowProperty[] = L"MrmoLabs.ExplorerVideoPreview.KeyboardTarget.v2";
inline constexpr wchar_t SessionMutex[] = L"Local\\MrmoLabs.ExplorerVideoPreview.KeyboardRelay";
inline constexpr UINT RelayMessage = WM_APP + 3;
inline constexpr LPARAM RelayTag = 0x5649444b;
inline constexpr WPARAM KeepAlive = 0;

inline bool IsShortcut(UINT key)
{
    return key == VK_LEFT || key == VK_RIGHT || key == VK_SPACE || key == VK_RETURN;
}

inline HANDLE WindowMarker(bool fullscreen)
{
    return reinterpret_cast<HANDLE>(static_cast<INT_PTR>(fullscreen ? 2 : 1));
}
}
