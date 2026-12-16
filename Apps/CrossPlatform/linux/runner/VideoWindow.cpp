#include "VideoWindow.hpp"

#include <LanRemote/Media/Endpoint.hpp>

#include <gst/video/video.h>
#include <linux/input-event-codes.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace lanremote
{
    namespace
    {

        // Both GTK Wayland and evdev-backed Xorg expose XKB keycodes (evdev + 8).
        // LR1 carries the Windows set-1 scan code, with E0 in bit 1 of the flags.
        unsigned ScanCode(guint Keycode)
        {
            if (Keycode < 8)
                return 0;
            const auto Key = Keycode - 8;
            if ((Key >= KEY_ESC && Key <= KEY_KPDOT) || Key == KEY_102ND || Key == KEY_F11 || Key == KEY_F12)
                return Key;
            constexpr unsigned E0 = 0x80;
            switch (Key)
            {
            case KEY_KPENTER:
                return E0 | 0x1c;
            case KEY_RIGHTCTRL:
                return E0 | 0x1d;
            case KEY_KPSLASH:
                return E0 | 0x35;
            case KEY_SYSRQ:
                return E0 | 0x37;
            case KEY_RIGHTALT:
                return E0 | 0x38;
            case KEY_HOME:
                return E0 | 0x47;
            case KEY_UP:
                return E0 | 0x48;
            case KEY_PAGEUP:
                return E0 | 0x49;
            case KEY_LEFT:
                return E0 | 0x4b;
            case KEY_RIGHT:
                return E0 | 0x4d;
            case KEY_END:
                return E0 | 0x4f;
            case KEY_DOWN:
                return E0 | 0x50;
            case KEY_PAGEDOWN:
                return E0 | 0x51;
            case KEY_INSERT:
                return E0 | 0x52;
            case KEY_DELETE:
                return E0 | 0x53;
            case KEY_LEFTMETA:
                return E0 | 0x5b;
            case KEY_RIGHTMETA:
                return E0 | 0x5c;
            case KEY_COMPOSE:
                return E0 | 0x5d;
            default:
                return 0;
            }
        }

        unsigned RemoteButton(guint Button)
        {
            switch (Button)
            {
            case 1:
                return 1;
            case 2:
                return 3;
            case 3:
                return 2;
            case 8:
                return 4;
            case 9:
                return 5;
            default:
                return 0;
            }
        }

    } // namespace

    VideoWindow::VideoWindow(GtkWindow* Workspace, const std::string& PeerName, InputSender OnInput,
        std::function<void()> OnClose)
        : Send(std::move(OnInput)), Close(std::move(OnClose)), Peer(PeerName)
    {
        lr::media::Initialize({});
        g_autoptr(GstElement) Sink = gst_element_factory_make("gtksink", nullptr);
        if (!Sink)
            throw std::runtime_error("缺少 GStreamer gtksink。请安装 gstreamer1.0-gtk3 后重试。");
        gst_object_ref_sink(Sink);
        g_object_set(Sink, "force-aspect-ratio", TRUE, nullptr);
        gst_util_set_object_arg(G_OBJECT(Sink), "pixel-aspect-ratio", "1/1");
        GtkWidget* Pixels = nullptr;
        g_object_get(Sink, "widget", &Pixels, nullptr); // GTK main thread, transfer full.
        if (!Pixels)
            throw std::runtime_error("无法创建 GTK 视频表面，请检查图形桌面会话。");
        SinkElement = g_steal_pointer(&Sink);
        Pad = gst_element_get_static_pad(SinkElement, "sink");

        WindowWidget = gtk_application_window_new(gtk_window_get_application(Workspace));
        gtk_window_set_default_size(Window(), 1000, 600);
        Surface = gtk_event_box_new();
        gtk_event_box_set_above_child(GTK_EVENT_BOX(Surface), TRUE);
        gtk_widget_set_can_focus(Surface, TRUE);
        gtk_widget_add_events(Surface,
            GDK_POINTER_MOTION_MASK | GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_SCROLL_MASK |
                GDK_SMOOTH_SCROLL_MASK | GDK_FOCUS_CHANGE_MASK);
        gtk_container_add(GTK_CONTAINER(Surface), Pixels);
        g_object_unref(Pixels);
        gtk_container_add(GTK_CONTAINER(WindowWidget), Surface);

        g_signal_connect(WindowWidget, "delete-event",
            G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer P) -> gboolean
                {
                    static_cast<VideoWindow*>(P)->Close();
                    return TRUE; // The bridge owns this surface until the viewer has stopped using it.
                }),
            this);
        auto LoseFocus = +[](GtkWidget*, GdkEvent*, gpointer P) -> gboolean
        {
            static_cast<VideoWindow*>(P)->Release();
            return FALSE;
        };
        g_signal_connect(WindowWidget, "focus-out-event", G_CALLBACK(LoseFocus), this);
        g_signal_connect(Surface, "focus-out-event", G_CALLBACK(LoseFocus), this);
        g_signal_connect(Surface, "grab-broken-event", G_CALLBACK(LoseFocus), this);
        g_signal_connect(Surface, "unmap",
            G_CALLBACK(+[](GtkWidget*, gpointer P) { static_cast<VideoWindow*>(P)->Release(); }), this);
        g_signal_connect(Surface, "motion-notify-event",
            G_CALLBACK(+[](GtkWidget*, GdkEventMotion* E, gpointer P) -> gboolean
                {
                    static_cast<VideoWindow*>(P)->Move(E->x, E->y);
                    return TRUE;
                }),
            this);
        auto Mouse = +[](GtkWidget*, GdkEventButton* E, gpointer P) -> gboolean
        {
            static_cast<VideoWindow*>(P)->Button(*E);
            return TRUE;
        };
        g_signal_connect(Surface, "button-press-event", G_CALLBACK(Mouse), this);
        g_signal_connect(Surface, "button-release-event", G_CALLBACK(Mouse), this);
        g_signal_connect(Surface, "scroll-event",
            G_CALLBACK(+[](GtkWidget*, GdkEventScroll* E, gpointer P) -> gboolean
                {
                    static_cast<VideoWindow*>(P)->Scroll(*E);
                    return TRUE;
                }),
            this);
        auto Keyboard = +[](GtkWidget*, GdkEventKey* E, gpointer P) -> gboolean
        { return static_cast<VideoWindow*>(P)->Key(*E); };
        g_signal_connect(WindowWidget, "key-press-event", G_CALLBACK(Keyboard), this);
        g_signal_connect(WindowWidget, "key-release-event", G_CALLBACK(Keyboard), this);

        Update(lr::Phase::Authenticating, 0);
        gtk_widget_show_all(WindowWidget);
        gtk_widget_grab_focus(Surface);
        gtk_window_present(Window());
    }

    VideoWindow::~VideoWindow()
    {
        Hide();
        gtk_widget_destroy(WindowWidget);
        gst_clear_caps(&CurrentCaps);
        gst_clear_object(&Pad);
        gst_clear_object(&SinkElement);
    }

    void VideoWindow::Update(lr::Phase Phase, std::uint64_t NextGeneration)
    {
        const auto Next = Phase == lr::Phase::Streaming ? NextGeneration : 0;
        if (Generation != Next)
            Release();
        Generation = Next;
        const char* Status = "正在验证设备";
        switch (Phase)
        {
        case lr::Phase::Confirmation:
            Status = "等待 Windows 确认";
            break;
        case lr::Phase::Negotiating:
            Status = "正在建立画面连接";
            break;
        case lr::Phase::Streaming:
            Status = "远控中";
            break;
        case lr::Phase::Reconnecting:
            Status = "正在重连";
            break;
        case lr::Phase::Disconnected:
            Status = "已断开";
            break;
        default:
            break;
        }
        const auto Title = Peer + " · " + Status + " · LanRemote";
        gtk_window_set_title(Window(), Title.c_str());
    }

    void VideoWindow::BlockInput(bool Block)
    {
        if (Block)
            Release();
        Blocked = Block;
    }

    void VideoWindow::Hide()
    {
        BlockInput(true);
        gtk_widget_hide(WindowWidget);
    }

    bool VideoWindow::Focused() const
    {
        return Generation && !Blocked && gtk_window_is_active(Window()) && gtk_widget_has_focus(Surface);
    }

    void VideoWindow::Release()
    {
        if (MoveSource)
            g_source_remove(std::exchange(MoveSource, 0));
        Order = {};
        if (Generation && (Keys.any() || Buttons.any()))
            Send({lr::InputKind::Release}, Generation);
        Keys.reset();
        Buttons.reset();
        WheelX = WheelY = 0;
    }

    std::optional<std::array<std::uint16_t, 2>> VideoWindow::Position(double X, double Y)
    {
        // Read negotiated caps, which may change while the window is on another DPI
        // or the remote monitor changes resolution. Events and allocation are in GTK units.
        g_autoptr(GstCaps) Caps = gst_pad_get_current_caps(Pad);
        if (gst_caps_replace(&CurrentCaps, Caps))
        {
            AspectWidth = AspectHeight = 0;
            GstVideoInfo Info{};
            if (Caps && gst_video_info_from_caps(&Info, Caps))
            {
                gst_video_calculate_display_ratio(&AspectWidth, &AspectHeight, GST_VIDEO_INFO_WIDTH(&Info),
                    GST_VIDEO_INFO_HEIGHT(&Info), GST_VIDEO_INFO_PAR_N(&Info), GST_VIDEO_INFO_PAR_D(&Info), 1,
                    1);
            }
        }
        const int Scale = gtk_widget_get_scale_factor(Surface);
        auto Rect = lr::FitVideo({0, 0, gtk_widget_get_allocated_width(Surface) * Scale,
                                     gtk_widget_get_allocated_height(Surface) * Scale},
            AspectWidth, AspectHeight);
        return Rect.Map(static_cast<int>(std::floor(X * Scale)), static_cast<int>(std::floor(Y * Scale)));
    }

    void VideoWindow::Move(double X, double Y)
    {
        if (!Focused())
            return;
        const auto Point = Position(X, Y);
        if (!Point)
            return;
        Order.UpdatePosition((*Point)[0], (*Point)[1]);
        if (!MoveSource)
        {
            // 同一轮事件只发送最后一个位置，点击仍由 InputOrder 先刷新位置。
            MoveSource = g_idle_add_full(
                G_PRIORITY_DEFAULT,
                +[](gpointer P) -> gboolean
                {
                    auto& Self = *static_cast<VideoWindow*>(P);
                    Self.MoveSource = 0;
                    if (Self.Focused())
                        Self.Order.Flush([&](lr::Input E) { Self.Send(E, Self.Generation); });
                    else
                        Self.Release();
                    return G_SOURCE_REMOVE;
                },
                this, nullptr);
        }
    }

    void VideoWindow::Ordered(lr::Input Input)
    {
        Order.Now(Input, [this](lr::Input E) { Send(E, Generation); });
    }

    void VideoWindow::Button(const GdkEventButton& Event)
    {
        const auto Id = RemoteButton(Event.button);
        if (!Id || (Event.type != GDK_BUTTON_PRESS && Event.type != GDK_BUTTON_RELEASE))
            return;
        const bool Down = Event.type == GDK_BUTTON_PRESS;
        const auto Point = Position(Event.x, Event.y);
        if (Down && Point)
            gtk_widget_grab_focus(Surface);
        if (!Focused() || (Down && !Point) || Buttons.test(Id) == Down)
            return;
        if (Point)
            Order.UpdatePosition((*Point)[0], (*Point)[1]);
        Buttons.set(Id, Down);
        Ordered({lr::InputKind::Button, static_cast<std::uint16_t>(Id), static_cast<std::uint16_t>(Down)});
    }

    void VideoWindow::Scroll(const GdkEventScroll& Event)
    {
        if (!Focused())
            return;
        const auto Point = Position(Event.x, Event.y);
        if (!Point)
            return;
        Order.UpdatePosition((*Point)[0], (*Point)[1]);
        switch (Event.direction)
        {
        case GDK_SCROLL_UP:
            WheelY += 120;
            break;
        case GDK_SCROLL_DOWN:
            WheelY -= 120;
            break;
        case GDK_SCROLL_LEFT:
            WheelX -= 120;
            break;
        case GDK_SCROLL_RIGHT:
            WheelX += 120;
            break;
        case GDK_SCROLL_SMOOTH:
            WheelX += Event.delta_x * 120;
            WheelY -= Event.delta_y * 120;
            break;
        }
        auto Flush = [this](double& Remaining, bool Horizontal)
        {
            auto Amount = static_cast<std::int16_t>(std::clamp(Remaining, -32767.0, 32767.0));
            Remaining -= Amount;
            if (Amount)
                Ordered({lr::InputKind::Wheel, static_cast<std::uint16_t>(Amount),
                    static_cast<std::uint16_t>(Horizontal)});
        };
        Flush(WheelY, false);
        Flush(WheelX, true);
    }

    bool VideoWindow::Key(const GdkEventKey& Event)
    {
        if (!Focused())
            return false;
        const auto Code = ScanCode(Event.hardware_keycode);
        if (!Code)
            return false;
        const bool Down = Event.type == GDK_KEY_PRESS;
        // GTK provides repeat presses. Windows needs a down event for each repeat.
        if (Down || Keys.test(Code))
        {
            Keys.set(Code, Down);
            Ordered({lr::InputKind::Key, static_cast<std::uint16_t>(Code & 0x7f),
                static_cast<std::uint16_t>((Down ? 1 : 0) | (Code & 0x80 ? 2 : 0))});
        }
        return true;
    }

} // namespace lanremote
