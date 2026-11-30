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

Av1ColorOverride FindAv1ColorOverride(const std::filesystem::path& path);

HRESULT ServeAv1PreviewResource(ICoreWebView2Environment* environment,
                                ICoreWebView2WebResourceRequestedEventArgs* args,
                                const std::filesystem::path& path,
                                const Av1ColorOverride& color);
