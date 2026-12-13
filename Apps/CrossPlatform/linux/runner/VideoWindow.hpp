#pragma once

#include <LanRemote/Core/Input.hpp>

#include <gst/gst.h>
#include <gtk/gtk.h>

#include <bitset>
#include <functional>

namespace lanremote
{

    class VideoWindow
    {
    public:
        using InputSender = std::function<void(lr::Input, std::uint64_t)>;
        VideoWindow(GtkWindow* Workspace, const std::string& Peer, InputSender OnInput,
            std::function<void()> OnClose);
        ~VideoWindow();
        VideoWindow(const VideoWindow&) = delete;
        VideoWindow& operator=(const VideoWindow&) = delete;

        GstElement* Sink() const
        {
            return SinkElement;
        }

        GtkWindow* Window() const
        {
            return GTK_WINDOW(WindowWidget);
        }

        void Update(lr::Phase Phase, std::uint64_t Generation);
        void BlockInput(bool Block);
        void Hide();

    private:
        bool Focused() const;
        void Release();
        std::optional<std::array<std::uint16_t, 2>> Position(double X, double Y);
        void Move(double X, double Y);
        void Button(const GdkEventButton& Event);
        void Scroll(const GdkEventScroll& Event);
        bool Key(const GdkEventKey& Event);
        void Ordered(lr::Input Input);

        InputSender Send;
        std::function<void()> Close;
        const std::string Peer;
        GtkWidget* WindowWidget = nullptr;
        GtkWidget* Surface = nullptr;
        GstElement* SinkElement = nullptr;
        GstPad* Pad = nullptr;
        GstCaps* CurrentCaps = nullptr;
        unsigned AspectWidth = 0, AspectHeight = 0;
        std::uint64_t Generation = 0;
        lr::InputOrder Order;
        guint MoveSource = 0;
        std::bitset<256> Keys;
        std::bitset<6> Buttons;
        double WheelX = 0, WheelY = 0;
        bool Blocked = false;
    };

} // namespace lanremote
