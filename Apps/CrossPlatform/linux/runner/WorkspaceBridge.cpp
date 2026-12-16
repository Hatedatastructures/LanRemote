#include "WorkspaceBridge.hpp"

#include "Lan.hpp"
#include "Profile.hpp"
#include "VideoWindow.hpp"
#include "WorkspaceValues.hpp"

#include <algorithm>
#include <mutex>
#include <utility>

namespace lanremote
{
    namespace
    {

        using ViewerClient = lr::viewer::Client;
        using Snapshot = lr::viewer::Snapshot;

        // Capture state on the publisher thread, including short-lived phase transitions.
        // GTK drains these in order. No GTK object or channel is touched by the publisher.
        struct SnapshotDispatch : std::enable_shared_from_this<SnapshotDispatch>
        {
            std::mutex Mutex;
            ViewerClient* Source = nullptr;
            std::vector<Snapshot> Pending;
            bool Scheduled = false;
            std::function<void(Snapshot)> Deliver; // Only accessed on GTK's default context.

            void Changed()
            {
                std::lock_guard Lock(Mutex);
                if (!Source)
                    return;
                Pending.push_back(Source->ReadSnapshot());
                if (Scheduled)
                    return;
                Scheduled = true;
                using Ref = std::shared_ptr<SnapshotDispatch>;
                g_idle_add_full(
                    G_PRIORITY_DEFAULT,
                    +[](gpointer Data) -> gboolean
                    {
                        auto& Self = **static_cast<Ref*>(Data);
                        std::vector<Snapshot> Updates;
                        {
                            std::lock_guard Lock(Self.Mutex);
                            Updates.swap(Self.Pending);
                            Self.Scheduled = false;
                        }
                        for (auto& Update : Updates)
                        {
                            if (Self.Deliver)
                                Self.Deliver(std::move(Update));
                        }
                        return G_SOURCE_REMOVE;
                    },
                    new Ref(shared_from_this()), +[](gpointer Data) { delete static_cast<Ref*>(Data); });
            }

            void Stop()
            {
                std::lock_guard Lock(Mutex);
                Source = nullptr;
                Pending.clear();
                Deliver = {};
            }
        };

        lr::PairCode PairEntry(FlValue* Args, const std::string& LocalPin)
        {
            auto Raw = TextArg(Args, "code");
            auto First = Raw.find_first_not_of(" \r\n\t");
            if (First == Raw.npos)
                throw std::runtime_error("请粘贴 Windows 刚生成的完整 LR1 局域网添加码。");
            const auto Code = lr::PairCode::Parse(
                std::string_view(Raw).substr(First, Raw.find_last_not_of(" \r\n\t") - First + 1));
            if (!Code || Code->HubCertificate || Code->Address.Port != lr::PairingPort)
                throw std::runtime_error("请在 Windows 的「本机接收」生成 LR1 局域网添加码。");
            if (lr::Hex(Code->Fingerprint) == LocalPin)
                throw std::runtime_error("请使用另一台电脑的添加码。");
            if (!LocalAddress(Code->Address.Ip))
                throw std::runtime_error("添加码中的 IPv4 不在本机可达的局域网网段内。");
            return *Code;
        }

    } // namespace

    struct WorkspaceBridge::State
    {
        explicit State(FlView* View, GtkWindow* Window)
            : Workspace(GTK_WINDOW(g_object_ref(Window))), Cancel(g_cancellable_new()),
              Dispatch(std::make_shared<SnapshotDispatch>())
        {
            auto* Messenger = fl_engine_get_binary_messenger(fl_view_get_engine(View));
            g_autoptr(FlStandardMethodCodec) Codec = fl_standard_method_codec_new();
            Methods = fl_method_channel_new(Messenger, "lanremote/workspace", FL_METHOD_CODEC(Codec));
            Events = fl_event_channel_new(Messenger, "lanremote/workspace/events", FL_METHOD_CODEC(Codec));
            Local.Machine = lr::CleanName(g_get_host_name());
            Dispatch->Deliver = [this](Snapshot Next) { Receive(std::move(Next)); };
            fl_method_channel_set_method_call_handler(
                Methods,
                +[](FlMethodChannel*, FlMethodCall* Call, gpointer P)
                {
                    auto& Self = *static_cast<State*>(P);
                    try
                    {
                        Self.Method(Call);
                    }
                    catch (const std::exception& E)
                    {
                        fl_method_call_respond_error(Call, "invalidOperation", E.what(), nullptr, nullptr);
                    }
                },
                this, nullptr);
            fl_event_channel_set_stream_handlers(
                Events,
                +[](FlEventChannel*, FlValue*, gpointer P) -> FlMethodErrorResponse*
                {
                    auto& Self = *static_cast<State*>(P);
                    Self.Listening = true;
                    g_clear_pointer(&Self.LastValue, fl_value_unref);
                    Self.Publish();
                    return nullptr;
                },
                +[](FlEventChannel*, FlValue*, gpointer P) -> FlMethodErrorResponse*
                {
                    auto& Self = *static_cast<State*>(P);
                    Self.Listening = false;
                    g_clear_pointer(&Self.LastValue, fl_value_unref);
                    return nullptr;
                },
                this, nullptr);
            WatchMonitor(Workspace);
        }

        ~State()
        {
            g_clear_pointer(&LastValue, fl_value_unref);
            g_clear_object(&Events);
            g_clear_object(&Methods);
            g_clear_object(&Cancel);
            g_clear_object(&Workspace);
        }

        void WatchMonitor(GtkWindow* W)
        {
            g_signal_connect(W, "configure-event",
                G_CALLBACK(+[](GtkWidget*, GdkEventConfigure*, gpointer P) -> gboolean
                    {
                        static_cast<State*>(P)->Publish();
                        return FALSE;
                    }),
                this);
            g_signal_connect(W, "notify::scale-factor",
                G_CALLBACK(+[](GObject*, GParamSpec*, gpointer P) { static_cast<State*>(P)->Publish(); }),
                this);
        }

        FlValue* Value()
        {
            return WorkspaceValue(Local, Current, Video ? Video->Window() : Workspace);
        }

        void Publish()
        {
            if (!Listening || Closing || !Client)
                return;
            g_autoptr(FlValue) Next = Value();
            if (LastValue && SameWorkspace(LastValue, Next))
                return;
            if (fl_event_channel_send(Events, Next, nullptr, nullptr))
            {
                g_clear_pointer(&LastValue, fl_value_unref);
                LastValue = g_steal_pointer(&Next);
            }
        }

        void Receive(Snapshot Next)
        {
            if (Closing)
                return;
            // A heartbeat or a terminal snapshot for a previous operation can already
            // be waiting on GTK when a revoke is posted. Only the trust-list change
            // acknowledges that command; the next connect then owns a fresh surface.
            if (!Revoking ||
                std::ranges::find(Next.Peers, *Revoking, &lr::Peer::Fingerprint) == Next.Peers.end())
            {
                Submitted = false;
                Revoking.reset();
            }
            if (Video)
            {
                if (Next.Phase == lr::Phase::Disconnected)
                {
                    // The service drops its endpoint before publishing the terminal snapshot.
                    Video.reset();
                    Target.reset();
                    EndingSession = false;
                }
                else
                {
                    if (Next.Phase == lr::Phase::Streaming && Target && Next.Generation != LastStreaming)
                    {
                        Local.Connected(*Target, g_get_real_time() / G_USEC_PER_SEC);
                        LastStreaming = Next.Generation;
                    }
                    Video->Update(Next.Phase, Next.Generation);
                }
            }
            Current = std::move(Next);
            Publish();
        }

        void OpenProfile()
        {
            Loading = true;
            g_autoptr(GTask) Task = g_task_new(
                nullptr, Cancel,
                +[](GObject*, GAsyncResult* Result, gpointer P)
                { static_cast<State*>(P)->ProfileReady(G_TASK(Result)); },
                this);
            g_task_set_task_data(Task, g_strdup(Local.Machine.c_str()), g_free);
            g_task_run_in_thread(
                Task,
                +[](GTask* Task, gpointer, gpointer Name, GCancellable* Token)
                {
                    try
                    {
                        auto* Loaded = new Profile(LoadProfile(static_cast<const char*>(Name), Token));
                        g_task_return_pointer(
                            Task, Loaded, +[](gpointer P) { delete static_cast<Profile*>(P); });
                    }
                    catch (const std::exception& E)
                    {
                        g_task_return_new_error(Task, G_IO_ERROR, G_IO_ERROR_FAILED, "%s", E.what());
                    }
                });
        }

        void ProfileReady(GTask* Task)
        {
            Loading = false;
            g_autoptr(GError) Error = nullptr;
            std::unique_ptr<Profile> Loaded(static_cast<Profile*>(g_task_propagate_pointer(Task, &Error)));
            if (Closing)
            {
                FinishClose();
                return;
            }
            std::string Failure;
            try
            {
                if (!Loaded)
                    throw std::runtime_error(Error ? Error->message : "无法读取身份。");
                Local.LocalPin = lr::Hex(Loaded->Identity.Fingerprint);
                Local.Persistent = Loaded->Persistent;
                Local.Interfaces = LanAddresses();
                if (Local.Persistent)
                {
                    try
                    {
                        Local.Quality = LoadQuality();
                    }
                    catch (const std::exception&)
                    {
                        Local.Notice = "已改用 H.264 默认画质。可在设置中重新保存画质。";
                    }
                }
                Local.SessionQuality = Local.Quality;
                lr::viewer::Options Options{};
                Options.Name = Local.Machine;
                Options.Identity = std::move(Loaded->Identity);
                Options.Peers = std::move(Loaded->Peers);
                Options.Persist = std::move(Loaded->Persist);
                Options.LocalAddress = LocalAddress;
                // 工作区和视频标题不显示逐次心跳的媒体计数。阶段、代次和设备变更仍逐条交付。
                Options.NotifyVideoStats = false;
                Options.Changed = [Weak = std::weak_ptr(Dispatch)]
                {
                    if (auto D = Weak.lock())
                        D->Changed();
                };
                Client = std::make_unique<ViewerClient>(std::move(Options));
                {
                    std::lock_guard Lock(Dispatch->Mutex);
                    Dispatch->Source = Client.get();
                }
                Current = Client->ReadSnapshot();
                Discovery = std::make_unique<LanDiscovery>(
                    [this]
                    {
                        if (!Discovery || Closing)
                            return;
                        Local.Discover(Discovery->Devices());
                        Publish();
                    });
                gtk_window_set_title(Workspace,
                    Local.Persistent ? "LanRemote" : "LanRemote · 临时身份和配对仅本次有效");
            }
            catch (const std::exception& E)
            {
                Failure = std::string("无法打开 Linux 主控。详情 ") + E.what();
            }
            for (auto* Call : PendingReads)
            {
                if (Failure.empty())
                {
                    g_autoptr(FlValue) State = Value();
                    fl_method_call_respond_success(Call, State, nullptr);
                }
                else
                {
                    fl_method_call_respond_error(Call, "workspaceUnavailable", Failure.c_str(), nullptr,
                        nullptr);
                }
                g_object_unref(Call);
            }
            PendingReads.clear();
            Publish();
        }

        const lr::Peer& PeerFor(FlValue* Args) const
        {
            const auto Id = lr::Unhex(TextArg(Args, "id"));
            if (Id)
            {
                const auto It = std::ranges::find(Current.Peers, *Id, &lr::Peer::Fingerprint);
                if (It != Current.Peers.end())
                    return *It;
            }
            throw std::runtime_error("此设备需要重新配对。");
        }

        void Idle() const
        {
            if (Submitted || Current.Adding || Video || Current.Phase != lr::Phase::Disconnected)
                throw std::runtime_error("请先结束当前请求或会话。");
        }

        void Disconnect()
        {
            if (Video)
            {
                EndingSession = true;
                Video->Hide(); // Releases any held keys and buttons before posting disconnect.
            }
            if (Client)
                Client->Disconnect();
        }

        void ConnectPeer(FlValue* Args)
        {
            Idle();
            const auto& Peer = PeerFor(Args);
            auto Address = Peer.Address;
            if (fl_value_lookup_string(Args, "address"))
            {
                auto Ip = lr::IPv4::Parse(TextArg(Args, "address"));
                if (!Ip)
                    throw std::runtime_error("请输入 Windows 被控机的局域网 IPv4。");
                Address.Ip = *Ip;
            }
            if (Peer.HubCertificate || !LocalAddress(Address.Ip))
                throw std::runtime_error(
                    "请使用同一局域网内的受信任设备。地址变更时可从设备菜单输入新 IPv4。");
            auto Surface = std::make_unique<VideoWindow>(
                Workspace, Peer.Name,
                [this](lr::Input E, std::uint64_t Generation)
                {
                    if (Client)
                        Client->SendInputEvent(E, Generation);
                },
                [this] { Disconnect(); });
            Surface->BlockInput(LocalDialog);
            WatchMonitor(Surface->Window());
            Client->Connect(Peer.Fingerprint, Address, Local.Quality, Surface->Sink());
            Local.SessionQuality = Local.Quality;
            Target = Peer.Fingerprint;
            LastStreaming = 0;
            Video = std::move(Surface);
            Submitted = true;
        }

        void Method(FlMethodCall* Call)
        {
            const std::string_view Name = fl_method_call_get_name(Call);
            auto* Args = fl_method_call_get_args(Call);
            if (Closing)
                throw std::runtime_error("工作区正在关闭。");
            if (Name == "snapshot")
            {
                if (!Client)
                {
                    PendingReads.push_back(FL_METHOD_CALL(g_object_ref(Call)));
                    if (!Loading)
                        OpenProfile();
                }
                else
                {
                    Local.Interfaces = LanAddresses();
                    g_autoptr(FlValue) State = Value();
                    fl_method_call_respond_success(Call, State, nullptr);
                }
                return;
            }
            if (!Client)
                throw std::runtime_error("正在读取本机身份，请稍后重试。");
            if (Name == "pair")
            {
                Idle();
                Client->Pair(PairEntry(Args, Local.LocalPin));
                Submitted = true;
            }
            else if (Name == "connect")
            {
                ConnectPeer(Args);
            }
            else if (Name == "cancelConnect" || Name == "disconnect")
            {
                Disconnect();
            }
            else if (Name == "revoke")
            {
                const auto& Peer = PeerFor(Args);
                if (Submitted)
                    throw std::runtime_error("正在处理上一个请求，请稍后重试。");
                if (Target == Peer.Fingerprint && Video)
                {
                    EndingSession = true;
                    Video->Hide();
                }
                Client->Revoke(Peer.Fingerprint);
                Revoking = Peer.Fingerprint;
                Submitted = true;
            }
            else if (Name == "localDialog")
            {
                LocalDialog = BoolArg(Args, "engaged");
                if (Video)
                    Video->BlockInput(LocalDialog || EndingSession);
            }
            else if (Name == "quality")
            {
                const auto Q = ReadQuality(Args, Local.Quality);
                if (Local.Persistent)
                    SaveQuality(Q);
                Local.Quality = Q;
                Local.Notice.clear();
            }
            else if (Name == "discover")
            {
                Local.Interfaces = LanAddresses();
                if (Discovery)
                {
                    Discovery->Refresh();
                    Local.Discover(Discovery->Devices());
                }
            }
            else if (Name == "accept" || Name == "makeCode" || Name == "cancelCode" || Name == "confirm" ||
                Name == "direct" || Name == "hostAudio" || Name == "virtualDisplay")
            {
                fl_method_call_respond_error(Call, "unsupported",
                    "当前 Linux 版本用于主控。请在 Windows 被控机的「本机接收」管理接收和授权。", nullptr,
                    nullptr);
                return;
            }
            else if (Name == "hub")
            {
                fl_method_call_respond_error(Call, "unsupported",
                    "Linux 主控使用同一局域网内的 LR1 添加码连接 Windows。", nullptr, nullptr);
                return;
            }
            else
            {
                fl_method_call_respond_not_implemented(Call, nullptr);
                return;
            }
            fl_method_call_respond_success(Call, nullptr, nullptr);
            Publish();
        }

        void Close()
        {
            if (Closing)
                return;
            Closing = true;
            Discovery.reset();
            Dispatch->Stop();
            fl_method_channel_set_method_call_handler(Methods, nullptr, nullptr, nullptr);
            fl_event_channel_set_stream_handlers(Events, nullptr, nullptr, nullptr, nullptr);
            g_signal_handlers_disconnect_by_data(Workspace, this);
            for (auto* Call : PendingReads)
            {
                fl_method_call_respond_error(Call, "workspaceClosing", "工作区正在关闭。", nullptr, nullptr);
                g_object_unref(Call);
            }
            PendingReads.clear();
            g_cancellable_cancel(Cancel);
            Disconnect();
            gtk_widget_hide(GTK_WIDGET(Workspace));
            if (Loading)
                return; // Its completion releases the last window.
            if (!Client)
            {
                FinishClose();
                return;
            }
            // Endpoint teardown may itself dispatch GTK work. Keep both the GTK main
            // context and the sink widget alive while the service thread joins.
            g_autoptr(GTask) Task = g_task_new(
                nullptr, nullptr,
                +[](GObject*, GAsyncResult*, gpointer P) { static_cast<State*>(P)->FinishClose(); }, this);
            g_task_set_task_data(Task, Client.release(), nullptr);
            g_task_run_in_thread(
                Task,
                +[](GTask* Task, gpointer, gpointer Data, GCancellable*)
                {
                    delete static_cast<ViewerClient*>(Data);
                    g_task_return_boolean(Task, TRUE);
                });
        }

        void FinishClose()
        {
            Video.reset();
            gtk_widget_destroy(GTK_WIDGET(Workspace));
            Stopped = true;
        }

        GtkWindow* Workspace;
        GCancellable* Cancel;
        std::shared_ptr<SnapshotDispatch> Dispatch;
        FlMethodChannel* Methods = nullptr;
        FlEventChannel* Events = nullptr;
        FlValue* LastValue = nullptr;
        std::vector<FlMethodCall*> PendingReads;
        std::unique_ptr<ViewerClient> Client;
        std::unique_ptr<LanDiscovery> Discovery;
        std::unique_ptr<VideoWindow> Video;
        std::optional<lr::Digest> Target, Revoking;
        std::uint64_t LastStreaming = 0;
        Snapshot Current;
        WorkspaceData Local;
        bool Loading = false, Listening = false, Submitted = false;
        bool LocalDialog = false, EndingSession = false, Closing = false, Stopped = false;
    };

    WorkspaceBridge::WorkspaceBridge(FlView* View, GtkWindow* Window)
        : Implementation(std::make_unique<State>(View, Window))
    {
    }

    WorkspaceBridge::~WorkspaceBridge() = default;

    void WorkspaceBridge::Close()
    {
        Implementation->Close();
    }

    bool WorkspaceBridge::Stopped() const
    {
        return Implementation->Stopped;
    }

} // namespace lanremote
