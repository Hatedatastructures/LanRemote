#pragma once

#include <LanRemote/Core/Input.hpp>

#include <memory>
#include <string>

namespace lr::windows
{

    struct DisplayInfo
    {
        std::uintptr_t Monitor = 0;
        Rect Bounds{};
        unsigned Refresh = 0;
        bool Hdr = false;
        float SdrWhiteNits = 80.f;
        unsigned Id = 0;
        bool Primary = false;
        bool IsVirtual = false;
        std::string Name;

        [[nodiscard]] DisplayMode Mode() const;
    };

    DisplayInfo ReadDisplayInfo(std::uintptr_t Monitor = 0);
    std::vector<DisplayInfo> ActiveDisplays();

    class ScreenModeLease
    {
    public:
        ScreenModeLease();
        ~ScreenModeLease();
        ScreenModeLease(const ScreenModeLease&) = delete;
        ScreenModeLease& operator=(const ScreenModeLease&) = delete;
        [[nodiscard]] ScreenModes Modes(const DisplayInfo& Display) const;
        [[nodiscard]] std::optional<ScreenScales> Scales(const DisplayInfo& Display) const;
        bool Apply(const DisplayInfo& Display, ScreenSize Size);
        bool Scale(const DisplayInfo& Display, unsigned Percent);
        bool Restore(unsigned Id);
        [[nodiscard]] bool Changed() const;

    private:
        struct State;
        std::unique_ptr<State> Implementation;
    };

    class DisplayExtension
    {
    public:
        virtual ~DisplayExtension() = default;
        [[nodiscard]] virtual std::optional<DisplayInfo> Ready() = 0;
        [[nodiscard]] virtual std::optional<DisplayInfo> Active() const = 0;
        [[nodiscard]] virtual bool Remove() = 0;
        [[nodiscard]] virtual bool IsPresent() const = 0;
    };

    enum class VirtualDisplayRole : std::uint8_t
    {
        Extend = 0,
        PrimaryTakeover = 1,
    };

    class VirtualDisplay final : public DisplayExtension
    {
    public:
        explicit VirtualDisplay(VideoConfig Mode, VirtualDisplayRole Role = VirtualDisplayRole::Extend);
        ~VirtualDisplay() override;
        VirtualDisplay(const VirtualDisplay&) = delete;
        VirtualDisplay& operator=(const VirtualDisplay&) = delete;

        // Arrival is asynchronous. Poll until Windows has assigned this target a desktop source.
        [[nodiscard]] std::optional<DisplayInfo> Ready() override;
        [[nodiscard]] std::optional<DisplayInfo> Active() const override;
        [[nodiscard]] bool Remove() override;
        [[nodiscard]] bool IsPresent() const override;

    private:
        struct State;
        std::unique_ptr<State> Implementation;
    };

    class VirtualDisplayError : public std::runtime_error
    {
    public:
        explicit VirtualDisplayError(DisplayStatus Status)
            : std::runtime_error("virtual display driver is unavailable"), Status(Status)
        {
        }

        DisplayStatus Status;
    };

    DisplayStatus ProbeVirtualDisplay();
    bool VirtualDisplayAvailable();

} // namespace lr::windows
