/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#include <emscripten/emscripten.h>
#include <mango/webgpu/texture_decoder.hpp>

using namespace mango;
using namespace mango::webgpu;

namespace
{
    wgpu::Instance instance;
    std::unique_ptr<TextureDecoder> decoder;

    void fail(const std::string& reason)
    {
        EM_ASM({ Module.onFailure(UTF8ToString($0)); }, reason.c_str());
    }
}

// Use the same device, queue and output renderer for all four paths. The
// JS references survive release of the temporary Emdawn handles.
extern "C" EMSCRIPTEN_KEEPALIVE void startDevice()
{
    instance = wgpu::CreateInstance();
    instance.RequestAdapter(nullptr, wgpu::CallbackMode::AllowSpontaneous,
        [](wgpu::RequestAdapterStatus status, wgpu::Adapter adapter, wgpu::StringView reason)
        {
            if (status != wgpu::RequestAdapterStatus::Success)
                return fail(std::string(std::string_view(reason)));
            wgpu::DeviceDescriptor desc;
            const auto timestamp = wgpu::FeatureName::TimestampQuery;
            if (adapter.HasFeature(timestamp))
            {
                desc.requiredFeatureCount = 1;
                desc.requiredFeatures = &timestamp;
            }
            adapter.RequestDevice(&desc, wgpu::CallbackMode::AllowSpontaneous,
                [](wgpu::RequestDeviceStatus status, wgpu::Device device, wgpu::StringView reason)
                {
                    if (status != wgpu::RequestDeviceStatus::Success)
                        return fail(std::string(std::string_view(reason)));
                    decoder = std::make_unique<TextureDecoder>(device, TextureDecoder::Scheduling::Automatic);
                    EM_ASM({ Module.onDevice(WebGPU.getJsObject($0)); }, device.Get());
                });
        });
}

extern "C" EMSCRIPTEN_KEEPALIVE void decodeJpeg(const u8* bytes, size_t size, bool compute)
{
    auto request = decoder->decode({ bytes, size }, "input.jpg", [](const TextureResult& result)
    {
        if (result.status != TextureStatus::Ready)
            return fail(result.error);
        EM_ASM({
            Module.onTexture(WebGPU.getJsObject($0), UTF8ToString($1), $2);
        }, result.image.Get(), result.fallback.c_str(), double(result.gpu_ns) / 1e6);
    }, compute ? TextureDecodePath::Compute : TextureDecodePath::Cpu);
    if (!request)
        fail(request.error);
}
