#include "background.h"

#include "../res/jax_resources.h"

#include <initguid.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;

struct ComScope {
    HRESULT hr = E_FAIL;
    bool uninitialize = false;

    ComScope() {
        hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (hr == S_OK || hr == S_FALSE) {
            uninitialize = true;
        }
    }
    ~ComScope() {
        if (uninitialize) {
            CoUninitialize();
        }
    }
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;
};

}

HBITMAP LoadEmbeddedBackground(int width, int height, COLORREF top, COLORREF bottom) {
    if (width <= 0 || height <= 0) {
        return nullptr;
    }

    HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_BACKGROUND), RT_RCDATA);
    if (resource == nullptr) {
        return nullptr;
    }
    const DWORD resourceSize = SizeofResource(nullptr, resource);
    if (resourceSize == 0) {
        return nullptr;
    }
    HGLOBAL loaded = LoadResource(nullptr, resource);
    if (loaded == nullptr) {
        return nullptr;
    }
    void* data = LockResource(loaded);
    if (data == nullptr) {
        return nullptr;
    }

    const ComScope com;
    if (FAILED(com.hr)) {
        return nullptr;
    }

    HBITMAP result = nullptr;
    const auto decode = [&]() {
        ComPtr<IWICImagingFactory> factory;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) {
            return;
        }
        ComPtr<IWICStream> stream;
        if (FAILED(factory->CreateStream(&stream)) ||
            FAILED(stream->InitializeFromMemory(static_cast<BYTE*>(data), resourceSize))) {
            return;
        }
        ComPtr<IWICBitmapDecoder> decoder;
        if (FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder))) {
            return;
        }
        ComPtr<IWICBitmapFrameDecode> frame;
        if (FAILED(decoder->GetFrame(0, &frame))) {
            return;
        }
        UINT sourceWidth = 0;
        UINT sourceHeight = 0;
        if (FAILED(frame->GetSize(&sourceWidth, &sourceHeight)) || sourceWidth == 0 || sourceHeight == 0) {
            return;
        }

        const double scale =
            (std::min)(static_cast<double>(width) / static_cast<double>(sourceWidth),
                       static_cast<double>(height) / static_cast<double>(sourceHeight));
        UINT scaledWidth = static_cast<UINT>(static_cast<double>(sourceWidth) * scale + 0.5);
        UINT scaledHeight = static_cast<UINT>(static_cast<double>(sourceHeight) * scale + 0.5);
        if (scaledWidth < 1) scaledWidth = 1;
        if (scaledHeight < 1) scaledHeight = 1;
        if (scaledWidth > static_cast<UINT>(width)) scaledWidth = static_cast<UINT>(width);
        if (scaledHeight > static_cast<UINT>(height)) scaledHeight = static_cast<UINT>(height);

        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(frame.Get(), scaledWidth, scaledHeight,
                                      WICBitmapInterpolationModeHighQualityCubic))) {
            return;
        }
        ComPtr<IWICFormatConverter> converter;
        if (FAILED(factory->CreateFormatConverter(&converter)) ||
            FAILED(converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr,
                                         0.0, WICBitmapPaletteTypeCustom))) {
            return;
        }

        const size_t sourceStride = static_cast<size_t>(scaledWidth) * 4;
        std::vector<uint8_t> scaled(sourceStride * static_cast<size_t>(scaledHeight));
        if (FAILED(converter->CopyPixels(nullptr, static_cast<UINT>(sourceStride), static_cast<UINT>(scaled.size()),
                                         scaled.data()))) {
            return;
        }

        const size_t canvasStride = static_cast<size_t>(width) * 4;
        std::vector<uint8_t> pixels(canvasStride * static_cast<size_t>(height), 0xFF);
        const int topR = GetRValue(top);
        const int topG = GetGValue(top);
        const int topB = GetBValue(top);
        const int bottomR = GetRValue(bottom);
        const int bottomG = GetGValue(bottom);
        const int bottomB = GetBValue(bottom);
        for (int y = 0; y < height; ++y) {
            const double t = height > 1 ? static_cast<double>(y) / static_cast<double>(height - 1) : 0.0;
            const uint8_t r = static_cast<uint8_t>(topR + (bottomR - topR) * t + 0.5);
            const uint8_t g = static_cast<uint8_t>(topG + (bottomG - topG) * t + 0.5);
            const uint8_t b = static_cast<uint8_t>(topB + (bottomB - topB) * t + 0.5);
            uint8_t* row = pixels.data() + static_cast<size_t>(y) * canvasStride;
            for (int x = 0; x < width; ++x) {
                row[x * 4 + 0] = b;
                row[x * 4 + 1] = g;
                row[x * 4 + 2] = r;
                row[x * 4 + 3] = 255;
            }
        }
        const size_t offsetX = (static_cast<size_t>(width) - scaledWidth) / 2;
        const size_t offsetY = (static_cast<size_t>(height) - scaledHeight) / 2;
        for (size_t y = 0; y < scaledHeight; ++y) {
            const uint8_t* source = scaled.data() + y * sourceStride;
            uint8_t* destination = pixels.data() + (offsetY + y) * canvasStride + offsetX * 4;
            for (size_t x = 0; x < scaledWidth; ++x) {
                const uint8_t* s = source + x * 4;
                uint8_t* d = destination + x * 4;
                const uint32_t inverseAlpha = 255u - s[3];
                d[0] = static_cast<uint8_t>((std::min)(255u, s[0] + d[0] * inverseAlpha / 255u));
                d[1] = static_cast<uint8_t>((std::min)(255u, s[1] + d[1] * inverseAlpha / 255u));
                d[2] = static_cast<uint8_t>((std::min)(255u, s[2] + d[2] * inverseAlpha / 255u));
                d[3] = 255;
            }
        }

        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP dib = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (dib == nullptr) {
            return;
        }
        if (bits == nullptr) {
            DeleteObject(dib);
            return;
        }
        std::memcpy(bits, pixels.data(), pixels.size());
        result = dib;
    };
    decode();
    return result;
}
