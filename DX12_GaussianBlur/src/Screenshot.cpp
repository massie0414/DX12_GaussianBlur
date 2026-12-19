#include "Screenshot.h"

#include "D3D12Helpers.h"

#include <objbase.h>
#include <wincodec.h>

void SavePngBgr24(const std::wstring& path, UINT width, UINT height, const BYTE* pixels, UINT stride)
{
    ComPtr<IWICImagingFactory> factory;
    THROW_IF_FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)));

    ComPtr<IWICStream> stream;
    THROW_IF_FAILED(factory->CreateStream(&stream));
    THROW_IF_FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE));

    ComPtr<IWICBitmapEncoder> encoder;
    THROW_IF_FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder));
    THROW_IF_FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache));

    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> properties;
    THROW_IF_FAILED(encoder->CreateNewFrame(&frame, &properties));
    THROW_IF_FAILED(frame->Initialize(properties.Get()));
    THROW_IF_FAILED(frame->SetSize(width, height));

    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    THROW_IF_FAILED(frame->SetPixelFormat(&format));
    if (format != GUID_WICPixelFormat24bppBGR)
    {
        throw std::runtime_error("PNG エンコーダーが 24bit BGR に対応していません");
    }

    THROW_IF_FAILED(frame->WritePixels(height, stride, stride * height, const_cast<BYTE*>(pixels)));
    THROW_IF_FAILED(frame->Commit());
    THROW_IF_FAILED(encoder->Commit());
}
