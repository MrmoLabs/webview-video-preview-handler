#pragma once

#include <WebView2.h>
#include <cstdint>
#include <filesystem>
#include <vector>

struct Av1ColorOverride
{
    uint64_t fileSize = 0;
    std::vector<uint64_t> primariesOffsets;
};

struct Mp4PreviewInfo
{
    Av1ColorOverride av1Color;
    bool hasMpeg4Part2Video = false;
};

Mp4PreviewInfo InspectMp4ForPreview(const std::filesystem::path& path);

HRESULT ServeAv1PreviewResource(ICoreWebView2Environment* environment,
                                ICoreWebView2WebResourceRequestedEventArgs* args,
                                const std::filesystem::path& path,
                                const Av1ColorOverride& color);
