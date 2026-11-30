#include "PreviewKeyboard.h"

#include <array>
#include <string>

namespace
{
struct PlayerTarget
{
    HWND window = nullptr;
    DWORD owner = 0;
    bool fullscreen = false;
};

PlayerTarget FocusedPlayer()
{
    GUITHREADINFO input{ sizeof(input) };
    const HWND foreground = GetForegroundWindow();
    if (!foreground || !GetGUIThreadInfo(0, &input) || !input.hwndFocus ||
        (input.flags & (GUI_INMENUMODE | GUI_SYSTEMMENUMODE | GUI_INMOVESIZE))) return {};

    const HANDLE marker = GetPropW(input.hwndFocus, PreviewKeyboard::WindowProperty);
    if ((marker != PreviewKeyboard::WindowMarker(false) && marker != PreviewKeyboard::WindowMarker(true)) ||
        GetAncestor(input.hwndFocus, GA_ROOT) != foreground || !IsWindowVisible(input.hwndFocus)) return {};

    DWORD owner = 0;
    GetWindowThreadProcessId(input.hwndFocus, &owner);
    return { input.hwndFocus, owner, marker == PreviewKeyboard::WindowMarker(true) };
}

bool IsPreviewHost(DWORD owner, const std::wstring& expectedPath)
{
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, owner);
    if (!process) return false;

    wchar_t image[MAX_PATH]{};
    DWORD length = ARRAYSIZE(image);
    const bool matches = QueryFullProcessImageNameW(process, 0, image, &length) &&
                         CompareStringOrdinal(image, length, expectedPath.c_str(), -1, TRUE) == CSTR_EQUAL;
    CloseHandle(process);
    return matches;
}

bool IsDown(int key)
{
    return GetAsyncKeyState(key) < 0;
}

void RelayKeys(const std::wstring& previewHost)
{
    constexpr std::array Keys{ VK_LEFT, VK_RIGHT, VK_SPACE, VK_RETURN, VK_ESCAPE };
    constexpr std::array Modifiers{ VK_CONTROL, VK_MENU, VK_SHIFT, VK_LWIN, VK_RWIN };
    std::array<bool, Keys.size()> held{};
    PlayerTarget previous{};
    bool verified = false;
    ULONGLONG nextKeepAlive = 0;

    for (;;) {
        const auto target = FocusedPlayer();
        const bool changed = target.window != previous.window || target.owner != previous.owner;
        if (changed) {
            verified = target.owner && IsPreviewHost(target.owner, previewHost);
            nextKeepAlive = 0;
        }

        if (verified) {
            const auto now = GetTickCount64();
            if (now >= nextKeepAlive) {
                PostMessageW(target.window, PreviewKeyboard::RelayMessage, PreviewKeyboard::KeepAlive, PreviewKeyboard::RelayTag);
                nextKeepAlive = now + 250;
            }

            bool modified = false;
            for (const int key : Modifiers) modified |= IsDown(key);
            for (size_t i = 0; i < Keys.size(); ++i) {
                const int key = Keys[i];
                const bool down = (key != VK_ESCAPE || target.fullscreen) && IsDown(key);
                if (down && !held[i] && !modified && !changed) {
                    const auto current = FocusedPlayer();
                    if (current.window == target.window && current.owner == target.owner) {
                        PostMessageW(target.window, PreviewKeyboard::RelayMessage, key, PreviewKeyboard::RelayTag);
                    }
                }
                held[i] = down;
            }
        }
        previous = target;
        Sleep(verified ? 10 : 50);
    }
}
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    // Keep one relay per interactive Windows session. The OS closes the handle on exit.
    const HANDLE singleton = CreateMutexW(nullptr, FALSE, PreviewKeyboard::SessionMutex);
    if (!singleton || GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    wchar_t systemDirectory[MAX_PATH]{};
    const UINT length = GetSystemDirectoryW(systemDirectory, ARRAYSIZE(systemDirectory));
    if (!length || length >= ARRAYSIZE(systemDirectory)) return 1;
    RelayKeys(std::wstring(systemDirectory, length) + L"\\prevhost.exe");
    return 0;
}
