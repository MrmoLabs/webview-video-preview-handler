#include "Av1PreviewCompatibility.h"

#include <wrl.h>
#include <algorithm>
#include <array>
#include <fstream>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

using namespace Microsoft::WRL;

namespace
{
constexpr uint32_t Type(char a, char b, char c, char d)
{
    return (static_cast<uint32_t>(a) << 24) | (static_cast<uint32_t>(b) << 16) |
        (static_cast<uint32_t>(c) << 8) | static_cast<uint32_t>(d);
}

uint64_t ReadBigEndian(const unsigned char* bytes, size_t count)
{
    uint64_t result = 0;
    for (size_t index = 0; index < count; ++index) result = (result << 8) | bytes[index];
    return result;
}

struct Box
{
    uint64_t payload;
    uint64_t end;
    uint32_t type;
};

class Mp4PreviewReader
{
public:
    explicit Mp4PreviewReader(const std::filesystem::path& path) : m_file(path, std::ios::binary | std::ios::ate)
    {
    }

    Mp4PreviewInfo Read()
    {
        if (!m_file) return {};
        const auto size = m_file.tellg();
        if (size < 8) return {};
        m_info.av1Color.fileSize = static_cast<uint64_t>(size);
        FindSampleDescriptions(0, m_info.av1Color.fileSize, 0);
        return std::move(m_info);
    }

private:
    bool ReadAt(uint64_t offset, unsigned char* bytes, size_t size)
    {
        m_file.seekg(static_cast<std::streamoff>(offset));
        return static_cast<bool>(m_file.read(reinterpret_cast<char*>(bytes), size));
    }

    bool ReadBox(uint64_t offset, uint64_t limit, Box& box)
    {
        if (!m_boxBudget || limit - offset < 8) return false;
        --m_boxBudget;
        unsigned char bytes[8];
        if (!ReadAt(offset, bytes, sizeof(bytes))) return false;

        auto size = ReadBigEndian(bytes, 4);
        box.type = static_cast<uint32_t>(ReadBigEndian(bytes + 4, 4));
        uint64_t header = 8;
        if (size == 1) {
            if (limit - offset < 16 || !ReadAt(offset + 8, bytes, sizeof(bytes))) return false;
            size = ReadBigEndian(bytes, 8);
            header = 16;
        } else if (size == 0) {
            size = limit - offset;
        }
        if (size < header || size > limit - offset) return false;
        box.payload = offset + header;
        box.end = offset + size;
        return true;
    }

    void FindSampleDescriptions(uint64_t start, uint64_t end, size_t level)
    {
        constexpr std::array hierarchy{
            Type('m','o','o','v'), Type('t','r','a','k'), Type('m','d','i','a'),
            Type('m','i','n','f'), Type('s','t','b','l'), Type('s','t','s','d')
        };
        Box box{};
        for (auto offset = start; offset < end && ReadBox(offset, end, box); offset = box.end) {
            if (box.type != hierarchy[level]) continue;
            if (level + 1 == hierarchy.size()) ReadSampleDescriptions(box);
            else FindSampleDescriptions(box.payload, box.end, level + 1);
        }
    }

    void ReadSampleDescriptions(const Box& container)
    {
        unsigned char count[4];
        if (container.end - container.payload < 8 || !ReadAt(container.payload + 4, count, sizeof(count))) return;
        auto entries = ReadBigEndian(count, sizeof(count));
        auto offset = container.payload + 8;
        Box sample{};
        for (; entries && offset < container.end && ReadBox(offset, container.end, sample); --entries, offset = sample.end) {
            constexpr uint64_t visualSampleHeader = 78;
            if (sample.end - sample.payload < visualSampleHeader) continue;
            if (sample.type == Type('m','p','4','v')) m_info.hasMpeg4Part2Video = true;
            if (sample.type != Type('a','v','0','1')) continue;
            Box child{};
            for (auto at = sample.payload + visualSampleHeader; at < sample.end && ReadBox(at, sample.end, child);
                 at = child.end) {
                unsigned char color[11];
                if (child.type != Type('c','o','l','r') || child.end - child.payload < sizeof(color) ||
                    !ReadAt(child.payload, color, sizeof(color))) continue;
                // BT.709 transfer and matrix with the reserved primaries value 0.
                if (ReadBigEndian(color, 4) == Type('n','c','l','x') && ReadBigEndian(color + 4, 2) == 0 &&
                    ReadBigEndian(color + 6, 2) == 1 && ReadBigEndian(color + 8, 2) == 1) {
                    m_info.av1Color.primariesOffsets.push_back(child.payload + 5);
                }
            }
        }
    }

    std::ifstream m_file;
    size_t m_boxBudget = 16384;
    Mp4PreviewInfo m_info;
};

struct ByteRange
{
    uint64_t start;
    uint64_t length;
};

std::optional<uint64_t> ParseUnsigned(std::wstring_view text)
{
    if (text.empty()) return std::nullopt;
    uint64_t value = 0;
    for (const auto digit : text) {
        if (digit < L'0' || digit > L'9' || value > ((std::numeric_limits<uint64_t>::max)() - (digit - L'0')) / 10)
            return std::nullopt;
        value = value * 10 + (digit - L'0');
    }
    return value;
}

std::optional<ByteRange> ParseRange(std::wstring_view header, uint64_t size)
{
    if (!size || header.substr(0, 6) != L"bytes=") return std::nullopt;
    header.remove_prefix(6);
    const auto dash = header.find(L'-');
    if (dash == std::wstring_view::npos) return std::nullopt;
    const auto last = ParseUnsigned(header.substr(dash + 1));
    if (dash == 0) {
        if (!last || !*last) return std::nullopt;
        const auto length = (std::min)(*last, size);
        return ByteRange{ size - length, length };
    }

    const auto start = ParseUnsigned(header.substr(0, dash));
    if (!start || *start >= size) return std::nullopt;
    if (dash + 1 == header.size()) return ByteRange{ *start, size - *start };
    if (!last || *last < *start) return std::nullopt;
    return ByteRange{ *start, (std::min)(*last, size - 1) - *start + 1 };
}

class PreviewRangeStream final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IStream, FtmBase>
{
public:
    ~PreviewRangeStream() override
    {
        if (m_file != INVALID_HANDLE_VALUE) CloseHandle(m_file);
    }

    HRESULT RuntimeClassInitialize(const std::filesystem::path& path, ByteRange range, const Av1ColorOverride& color)
    {
        m_file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, nullptr);
        if (m_file == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(m_file, &size) || static_cast<uint64_t>(size.QuadPart) != color.fileSize) return STG_E_READFAULT;
        m_range = range;
        m_offsets = color.primariesOffsets;
        return S_OK;
    }

    IFACEMETHODIMP Read(void* buffer, ULONG count, ULONG* received) override
    {
        if (received) *received = 0;
        if (!count) return S_OK;
        if (!buffer) return STG_E_INVALIDPOINTER;

        std::lock_guard lock(m_mutex);
        if (m_position >= m_range.length) return S_FALSE;
        const auto absolute = m_range.start + m_position;
        LARGE_INTEGER position{};
        position.QuadPart = static_cast<LONGLONG>(absolute);
        if (!SetFilePointerEx(m_file, position, nullptr, FILE_BEGIN)) return HRESULT_FROM_WIN32(GetLastError());
        DWORD read = 0;
        const auto amount = static_cast<DWORD>((std::min)(uint64_t(count), m_range.length - m_position));
        if (!ReadFile(m_file, buffer, amount, &read, nullptr)) return HRESULT_FROM_WIN32(GetLastError());
        for (const auto offset : m_offsets) {
            if (offset >= absolute && offset - absolute < read) static_cast<unsigned char*>(buffer)[offset - absolute] = 1;
        }
        m_position += read;
        if (received) *received = read;
        return read == count ? S_OK : S_FALSE;
    }

    IFACEMETHODIMP Seek(LARGE_INTEGER displacement, DWORD origin, ULARGE_INTEGER* position) override
    {
        std::lock_guard lock(m_mutex);
        LONGLONG base = 0;
        if (origin == STREAM_SEEK_CUR) base = static_cast<LONGLONG>(m_position);
        else if (origin == STREAM_SEEK_END) base = static_cast<LONGLONG>(m_range.length);
        else if (origin != STREAM_SEEK_SET) return STG_E_INVALIDFUNCTION;

        if (displacement.QuadPart < -base ||
            displacement.QuadPart > (std::numeric_limits<LONGLONG>::max)() - base) return STG_E_INVALIDFUNCTION;
        m_position = static_cast<uint64_t>(base + displacement.QuadPart);
        if (position) position->QuadPart = m_position;
        return S_OK;
    }

    IFACEMETHODIMP Stat(STATSTG* info, DWORD) override
    {
        if (!info) return STG_E_INVALIDPOINTER;
        *info = {};
        info->type = STGTY_STREAM;
        info->cbSize.QuadPart = m_range.length;
        info->grfMode = STGM_READ;
        return S_OK;
    }

    IFACEMETHODIMP Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
    IFACEMETHODIMP SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    IFACEMETHODIMP CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    IFACEMETHODIMP Commit(DWORD) override { return E_NOTIMPL; }
    IFACEMETHODIMP Revert() override { return E_NOTIMPL; }
    IFACEMETHODIMP LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    IFACEMETHODIMP UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    IFACEMETHODIMP Clone(IStream**) override { return E_NOTIMPL; }

private:
    std::mutex m_mutex;
    HANDLE m_file = INVALID_HANDLE_VALUE;
    ByteRange m_range{};
    uint64_t m_position = 0;
    std::vector<uint64_t> m_offsets;
};

HRESULT Respond(ICoreWebView2Environment* environment, ICoreWebView2WebResourceRequestedEventArgs* args,
                int code, const wchar_t* reason, const std::wstring& headers, IStream* stream = nullptr)
{
    ComPtr<ICoreWebView2WebResourceResponse> response;
    const auto result = environment->CreateWebResourceResponse(stream, code, reason, headers.c_str(), &response);
    return FAILED(result) ? result : args->put_Response(response.Get());
}
}

Mp4PreviewInfo InspectMp4ForPreview(const std::filesystem::path& path)
{
    const auto extension = path.extension().wstring();
    if (_wcsicmp(extension.c_str(), L".mp4") != 0 && _wcsicmp(extension.c_str(), L".m4v") != 0 &&
        _wcsicmp(extension.c_str(), L".mov") != 0) return {};
    return Mp4PreviewReader(path).Read();
}

HRESULT ServeAv1PreviewResource(ICoreWebView2Environment* environment,
                                ICoreWebView2WebResourceRequestedEventArgs* args,
                                const std::filesystem::path& path,
                                const Av1ColorOverride& color)
{
    const std::wstring headers = L"Content-Type: video/mp4\r\nAccept-Ranges: bytes\r\nCache-Control: no-store\r\n";
    if (path.empty() || color.primariesOffsets.empty()) return Respond(environment, args, 404, L"Not Found", headers);

    ComPtr<ICoreWebView2WebResourceRequest> request;
    ComPtr<ICoreWebView2HttpRequestHeaders> requestHeaders;
    auto result = args->get_Request(&request);
    if (SUCCEEDED(result)) result = request->get_Headers(&requestHeaders);
    if (FAILED(result)) return result;

    LPWSTR method = nullptr;
    result = request->get_Method(&method);
    const bool head = method && wcscmp(method, L"HEAD") == 0;
    const bool get = method && wcscmp(method, L"GET") == 0;
    CoTaskMemFree(method);
    if (FAILED(result)) return result;
    if (!head && !get) return Respond(environment, args, 405, L"Method Not Allowed", headers + L"Allow: GET, HEAD\r\n");

    BOOL hasRange = FALSE;
    result = requestHeaders->Contains(L"Range", &hasRange);
    if (FAILED(result)) return result;
    ByteRange range{ 0, color.fileSize };
    std::wstring responseHeaders = headers;
    if (hasRange) {
        LPWSTR requested = nullptr;
        result = requestHeaders->GetHeader(L"Range", &requested);
        const auto parsed = requested ? ParseRange(requested, color.fileSize) : std::nullopt;
        CoTaskMemFree(requested);
        if (FAILED(result)) return result;
        if (!parsed) return Respond(environment, args, 416, L"Range Not Satisfiable",
            headers + L"Content-Range: bytes */" + std::to_wstring(color.fileSize) + L"\r\n");
        range = *parsed;
        responseHeaders += L"Content-Range: bytes " + std::to_wstring(range.start) + L"-" +
            std::to_wstring(range.start + range.length - 1) + L"/" + std::to_wstring(color.fileSize) + L"\r\n";
    }
    responseHeaders += L"Content-Length: " + std::to_wstring(range.length) + L"\r\n";

    ComPtr<PreviewRangeStream> stream;
    if (!head) {
        result = MakeAndInitialize<PreviewRangeStream>(&stream, path, range, color);
        if (FAILED(result)) return Respond(environment, args, 404, L"Not Found", headers);
    }
    return Respond(environment, args, hasRange ? 206 : 200, hasRange ? L"Partial Content" : L"OK",
                   responseHeaders, stream.Get());
}
