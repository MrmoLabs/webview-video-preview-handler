#include "VideoSubtitles.h"
#include <windows.h>
#include <algorithm>
#include <cwctype>
#include <fstream>
#include <regex>
#include <string_view>

namespace
{
std::wstring Lowercase(std::wstring name)
{
    std::transform(name.begin(), name.end(), name.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return name;
}

bool IsNameSeparator(wchar_t c)
{
    return c == L'.' || c == L' ' || c == L'_' || c == L'-';
}

struct Episode
{
    std::wstring series;
    int season = 0;
    int number = 0;
};

Episode ReadEpisode(const std::wstring& name)
{
    static const std::wregex episode(LR"(([ ._-])(?:s([0-9]{1,2}))?e([0-9]{1,3})(?=$|[ ._-]))");
    static const std::wregex year(LR"([ ._-]+(?:19|20)[0-9]{2}$)");
    std::wsmatch match;
    if (!std::regex_search(name, match, episode)) return {};

    auto series = std::regex_replace(name.substr(0, match.position()), year, L"");
    series.erase(std::remove_if(series.begin(), series.end(), IsNameSeparator), series.end());
    return { std::move(series), match[2].matched ? std::stoi(match[2]) : 0, std::stoi(match[3]) };
}

bool IsChineseSubtitle(const std::wstring& name)
{
    static const std::wregex chinese(LR"([._-](chs|sc|zh|zho|zh-cn|zh-hans|chi|简体)$)");
    return std::regex_search(name, chinese);
}

std::wstring DecodeMultibyte(std::string_view bytes, UINT codePage)
{
    const auto size = static_cast<int>(bytes.size());
    const int count = MultiByteToWideChar(codePage, MB_ERR_INVALID_CHARS, bytes.data(), size, nullptr, 0);
    if (count <= 0) return {};

    std::wstring text(count, L'\0');
    if (!MultiByteToWideChar(codePage, MB_ERR_INVALID_CHARS, bytes.data(), size, text.data(), count)) return {};
    return text;
}
}

std::filesystem::path FindVideoSubtitle(const std::filesystem::path& video)
{
    const auto videoName = Lowercase(video.stem().wstring());
    const auto videoEpisode = ReadEpisode(videoName);
    std::filesystem::path selected;
    int best = 0;
    std::error_code error;
    for (std::filesystem::directory_iterator item(video.parent_path(), error), end;
         !error && item != end; item.increment(error)) {
        const auto& candidate = item->path();
        if (Lowercase(candidate.extension().wstring()) != L".srt") continue;
        std::error_code fileError;
        if (!item->is_regular_file(fileError) || fileError) continue;

        const auto name = Lowercase(candidate.stem().wstring());
        int rank = 0;
        if (name == videoName ||
            (name.size() > videoName.size() && name.compare(0, videoName.size(), videoName) == 0 &&
             IsNameSeparator(name[videoName.size()]))) {
            rank = 4;
        } else if (!videoEpisode.series.empty()) {
            const auto episode = ReadEpisode(name);
            if (episode.series == videoEpisode.series && episode.season == videoEpisode.season &&
                episode.number == videoEpisode.number) {
                rank = 2;
            }
        }
        if (!rank) continue;
        if (IsChineseSubtitle(name)) ++rank;
        if (rank > best || (rank == best && candidate.native() < selected.native())) {
            best = rank;
            selected = candidate;
        }
    }
    return selected;
}

std::wstring ReadVideoSubtitle(const std::filesystem::path& subtitle)
{
    if (subtitle.empty()) return {};
    std::ifstream file(subtitle, std::ios::binary | std::ios::ate);
    if (!file) return {};

    const auto size = file.tellg();
    constexpr std::streamoff maxSubtitleBytes = 4 * 1024 * 1024;
    if (size <= 0 || size > maxSubtitleBytes) return {};
    std::string bytes(static_cast<size_t>(size), '\0');
    file.seekg(0);
    if (!file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) return {};

    std::string_view data(bytes);
    if (data.substr(0, 2) == "\xff\xfe" || data.substr(0, 2) == "\xfe\xff") {
        if (data.size() % 2 != 0) return {};
        const bool littleEndian = data[0] == '\xff';
        std::wstring text;
        text.reserve((data.size() - 2) / 2);
        for (size_t i = 2; i < data.size(); i += 2) {
            const auto low = static_cast<unsigned char>(data[i + (littleEndian ? 0 : 1)]);
            const auto high = static_cast<unsigned char>(data[i + (littleEndian ? 1 : 0)]);
            text.push_back(static_cast<wchar_t>((high << 8) | low));
        }
        return text;
    }

    if (data.substr(0, 3) == "\xef\xbb\xbf") data.remove_prefix(3);
    auto text = DecodeMultibyte(data, CP_UTF8);
    if (text.empty()) text = DecodeMultibyte(data, 54936); // GB18030
    return text;
}
