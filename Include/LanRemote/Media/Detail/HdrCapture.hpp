#pragma once

#include <LanRemote/Core/Protocol.hpp>

#include <memory>

typedef struct _GstElement GstElement;

namespace lr::media
{

    class WgcCapture
    {
    public:
        WgcCapture(GstElement* Source, GstElement* Pipeline, std::uintptr_t Monitor,
            std::optional<std::int64_t> Adapter, VideoConfig Config, std::optional<float> HdrWhiteNits);
        ~WgcCapture();

        void Start();
        void Stop();
        void ReplayLastFrame();
        void UpdateFormat(unsigned Fps, bool SizeChanged);
        void SetThrottleFps(unsigned Fps);
        void SetConstantFps(bool Enabled);
        bool SwitchMonitor(std::uintptr_t Monitor, unsigned Width, unsigned Height);
        bool SetCursorCapture(bool Visible);
        [[nodiscard]] bool UsesDxgiDirtyRects() const noexcept;

    private:
        struct CaptureState;
        std::shared_ptr<CaptureState> State;
        bool Apartment = false;
    };

} // namespace lr::media
