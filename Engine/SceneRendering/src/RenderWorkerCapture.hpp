#pragma once
#include <Kite/RenderWorker.hpp>
namespace Kite::Detail {
    bool CaptureWorkerRgba8(RenderService& service, RenderCpuImage& image, RHI::RHICompletionToken& completion);
}
