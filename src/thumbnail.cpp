#include "thumbnail.hpp"

#ifdef _WIN32
#include <windows.h>
#include <wincodec.h>

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace {
template <typename Interface>
class ComPtr {
public:
    ~ComPtr() { if (pointer_) pointer_->Release(); }
    Interface** out() { return &pointer_; }
    Interface* operator->() const { return pointer_; }
    Interface* get() const { return pointer_; }

private:
    Interface* pointer_ = nullptr;
};

struct ComSession {
    const HRESULT status = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~ComSession() { if (SUCCEEDED(status)) CoUninitialize(); }
};
}  // namespace

std::optional<std::string> thumbnail(const std::filesystem::path& path) {
    std::error_code error;
    if (std::filesystem::file_size(path, error) > 48 * 1024 * 1024 || error) return {};
    const ComSession session;
    if (FAILED(session.status)) return {};
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IWICImagingFactory, reinterpret_cast<void**>(factory.out()))) ||
        FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                   WICDecodeMetadataCacheOnDemand, decoder.out())) ||
        FAILED(decoder->GetFrame(0, frame.out()))) return {};
    UINT width = 0, height = 0;
    if (FAILED(frame->GetSize(&width, &height)) || !width || !height ||
        std::uint64_t(width) * height > 48'000'000) return {};
    constexpr UINT edge = 128;
    const auto largest = std::max(width, height);
    if (largest > edge) {
        width = std::max<UINT>(1, static_cast<UINT>(std::uint64_t(width) * edge / largest));
        height = std::max<UINT>(1, static_cast<UINT>(std::uint64_t(height) * edge / largest));
    }
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateBitmapScaler(scaler.out())) ||
        FAILED(scaler->Initialize(frame.get(), width, height, WICBitmapInterpolationModeFant)) ||
        FAILED(factory->CreateFormatConverter(converter.out())) ||
        FAILED(converter->Initialize(scaler.get(), GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone,
                                     nullptr, 0.0, WICBitmapPaletteTypeCustom))) return {};

    const auto stride = (width * 3 + 3) & ~3U;
    constexpr auto offset = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    std::string bmp(offset + stride * height, '\0');
    BITMAPFILEHEADER file{};
    file.bfType = 0x4d42;
    file.bfSize = static_cast<DWORD>(bmp.size());
    file.bfOffBits = offset;
    BITMAPINFOHEADER info{};
    info.biSize = sizeof(info);
    info.biWidth = width;
    info.biHeight = -static_cast<LONG>(height);
    info.biPlanes = 1;
    info.biBitCount = 24;
    info.biSizeImage = stride * height;
    std::memcpy(bmp.data(), &file, sizeof file);
    std::memcpy(bmp.data() + sizeof file, &info, sizeof info);
    if (FAILED(converter->CopyPixels(nullptr, stride, stride * height, reinterpret_cast<BYTE*>(bmp.data() + offset)))) return {};
    return bmp;
}
#else
std::optional<std::string> thumbnail(const std::filesystem::path&) { return {}; }
#endif
