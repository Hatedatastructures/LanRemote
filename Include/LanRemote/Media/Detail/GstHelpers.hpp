#pragma once

/** @file
 * @brief GStreamer RAII 智能指针、属性与 Pad 公共工具以及线程调度辅助（模块内部使用）。
 */

#include <gst/base/gstbasesink.h>
#include <gst/gst.h>
#include <gst/sdp/sdp.h>
#include <gst/webrtc/webrtc.h>

#ifdef _WIN32
#include <LanRemote/Media/Detail/WinThreadPolicy.hpp>
#endif

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

namespace lr::media::detail
{
    /** @brief GstObject 引用释放器。 */
    struct GstObjectDeleter
    {
        auto operator()(void* Ptr) const noexcept
            -> void
        {
            if (Ptr)
            {
                gst_object_unref(Ptr);
            }
        }
    };

    /** @brief GObject 引用释放器。 */
    struct GObjectDeleter
    {
        auto operator()(void* Ptr) const noexcept
            -> void
        {
            if (Ptr)
            {
                g_object_unref(Ptr);
            }
        }
    };

    /** @brief GstCaps 引用释放器。 */
    struct GstCapsDeleter
    {
        auto operator()(GstCaps* Ptr) const noexcept
            -> void
        {
            if (Ptr)
            {
                gst_caps_unref(Ptr);
            }
        }
    };

    /** @brief GstBuffer 引用释放器。 */
    struct GstBufferDeleter
    {
        auto operator()(GstBuffer* Ptr) const noexcept
            -> void
        {
            if (Ptr)
            {
                gst_buffer_unref(Ptr);
            }
        }
    };

    /** @brief GstSample 引用释放器。 */
    struct GstSampleDeleter
    {
        auto operator()(GstSample* Ptr) const noexcept
            -> void
        {
            if (Ptr)
            {
                gst_sample_unref(Ptr);
            }
        }
    };

    /** @brief GstMessage 引用释放器。 */
    struct GstMessageDeleter
    {
        auto operator()(GstMessage* Ptr) const noexcept
            -> void
        {
            if (Ptr)
            {
                gst_message_unref(Ptr);
            }
        }
    };

    /** @brief GstSDPMessage 释放器。 */
    struct GstSdpDeleter
    {
        auto operator()(GstSDPMessage* Ptr) const noexcept
            -> void
        {
            if (Ptr)
            {
                gst_sdp_message_free(Ptr);
            }
        }
    };

    /** @brief GstWebRTCSessionDescription 释放器。 */
    struct GstWebRtcDescDeleter
    {
        auto operator()(GstWebRTCSessionDescription* Ptr) const noexcept
            -> void
        {
            if (Ptr)
            {
                gst_webrtc_session_description_free(Ptr);
            }
        }
    };

    /** @brief GLib 动态内存释放器。 */
    struct GFreeDeleter
    {
        auto operator()(gchar* Ptr) const noexcept
            -> void
        {
            if (Ptr)
            {
                g_free(Ptr);
            }
        }
    };

    template<class T>
    using GstObjectPtr = std::unique_ptr<T, GstObjectDeleter>;

    template<class T>
    using GObjectPtr = std::unique_ptr<T, GObjectDeleter>;

    using ElementPtr = GstObjectPtr<GstElement>;
    using PadPtr = GstObjectPtr<GstPad>;
    using BusPtr = GstObjectPtr<GstBus>;
    using CapsPtr = std::unique_ptr<GstCaps, GstCapsDeleter>;
    using BufferPtr = std::unique_ptr<GstBuffer, GstBufferDeleter>;
    using SamplePtr = std::unique_ptr<GstSample, GstSampleDeleter>;
    using MessagePtr = std::unique_ptr<GstMessage, GstMessageDeleter>;
    using SdpPtr = std::unique_ptr<GstSDPMessage, GstSdpDeleter>;
    using WebRtcDescPtr = std::unique_ptr<GstWebRTCSessionDescription, GstWebRtcDescDeleter>;
    using GStringPtr = std::unique_ptr<gchar, GFreeDeleter>;

    /** @brief 接管 GstObject 派生对象所有权。 */
    template<class T>
    [[nodiscard]] inline auto Object(T* Value) noexcept
        -> GstObjectPtr<T>
    {
        return GstObjectPtr<T>(Value);
    }

    /** @brief 接管 GstElement 所有权。 */
    [[nodiscard]] inline auto Element(GstElement* Value) noexcept
        -> ElementPtr
    {
        return ElementPtr(Value);
    }

    /** @brief 接管 GObject 派生对象所有权。 */
    template<class T>
    [[nodiscard]] inline auto Gobject(T* Value) noexcept
        -> GObjectPtr<T>
    {
        return GObjectPtr<T>(Value);
    }

    /** @brief 接管 GstCaps 所有权。 */
    [[nodiscard]] inline auto Caps(GstCaps* Value) noexcept
        -> CapsPtr
    {
        return CapsPtr(Value);
    }

    /** @brief 解析字符串构造受管理的 GstCaps。 */
    [[nodiscard]] inline auto CapsFromString(const char* Description) noexcept
        -> CapsPtr
    {
        return CapsPtr(Description ? gst_caps_from_string(Description) : nullptr);
    }

    /** @brief 接管 GstBuffer 所有权。 */
    [[nodiscard]] inline auto Buffer(GstBuffer* Value) noexcept
        -> BufferPtr
    {
        return BufferPtr(Value);
    }

    /** @brief 接管 GstSample 所有权。 */
    [[nodiscard]] inline auto Sample(GstSample* Value) noexcept
        -> SamplePtr
    {
        return SamplePtr(Value);
    }

    /** @brief 接管 GstSDPMessage 所有权。 */
    [[nodiscard]] inline auto SdpOwner(GstSDPMessage* Value) noexcept
        -> SdpPtr
    {
        return SdpPtr(Value);
    }

    /** @brief 接管 GstWebRTCSessionDescription 所有权。 */
    [[nodiscard]] inline auto DescOwner(GstWebRTCSessionDescription* Value) noexcept
        -> WebRtcDescPtr
    {
        return WebRtcDescPtr(Value);
    }

    /** @brief 接管 GLib 分配的 C 字符串并拷贝为 std::string。 */
    [[nodiscard]] inline auto OwnedString(gchar* Value)
        -> std::string
    {
        const GStringPtr Owned(Value);
        return Value ? std::string(Value) : std::string{};
    }

    /** @brief 判断指定 GObject 实例的类是否声明了目标属性。 */
    [[nodiscard]] inline auto HasProperty(void* Instance, const char* PropertyName) noexcept
        -> bool
    {
        if (!Instance || !PropertyName)
        {
            return false;
        }
        return g_object_class_find_property(G_OBJECT_GET_CLASS(Instance), PropertyName) != nullptr;
    }

    /** @brief 获取元素的静态 Pad 并以 RAII 指针返回。 */
    [[nodiscard]] inline auto StaticPad(GstElement* Target, const char* PadName) noexcept
        -> PadPtr
    {
        if (!Target || !PadName)
        {
            return {};
        }
        return Object(gst_element_get_static_pad(Target, PadName));
    }

    /** @brief 按名称查找 Bin 内的子元素并以 RAII 指针返回。 */
    [[nodiscard]] inline auto BinElement(GstElement* Bin, const char* Name) noexcept
        -> ElementPtr
    {
        if (!Bin || !Name)
        {
            return {};
        }
        return Object(gst_bin_get_by_name(GST_BIN(Bin), Name));
    }

    /** @brief 查询注册表中是否存在指定名称的 GStreamer 元素工厂。 */
    [[nodiscard]] inline auto HasFactory(const char* Name) noexcept
        -> bool
    {
        return static_cast<bool>(Object(gst_element_factory_find(Name)));
    }

    /** @brief 查询元素工厂的元数据长名称，不可用时回退工厂名。 */
    [[nodiscard]] inline auto LongName(const char* Name)
        -> std::string
    {
        const auto Factory = Object(gst_element_factory_find(Name));
        const auto* Title = Factory
            ? gst_element_factory_get_metadata(Factory.get(), GST_ELEMENT_METADATA_LONGNAME)
            : nullptr;
        return Title ? std::string(Title) : std::string(Name ? Name : "");
    }

    /** @brief 从描述字符串解析 GStreamer Bin，失败时抛出 std::runtime_error。 */
    [[nodiscard]] inline auto ParseBin(const std::string& Description,
        gboolean GhostUnlinkedPads = TRUE)
        -> GstElement*
    {
        GError* Error = nullptr;
        auto Parsed =
            Object(gst_parse_bin_from_description(Description.c_str(), GhostUnlinkedPads, &Error));
        if (Error || !Parsed)
        {
            const std::string Message = Error ? Error->message : "media pipeline construction failed";
            g_clear_error(&Error);
            throw std::runtime_error(Message);
        }
        return Parsed.release();
    }

    /** @brief 从 CAPS 事件中提取紧缩的 (Width << 16 | Height) 分辨率编码。 */
    [[nodiscard]] inline auto FrameSizeFromCaps(GstEvent* Event) noexcept
        -> std::uint32_t
    {
        GstCaps* Parsed = nullptr;
        gst_event_parse_caps(Event, &Parsed);
        if (!Parsed || !gst_caps_get_size(Parsed))
        {
            return 0;
        }
        const auto* Format = gst_caps_get_structure(Parsed, 0);
        gint Width = 0;
        gint Height = 0;
        gst_structure_get_int(Format, "width", &Width);
        gst_structure_get_int(Format, "height", &Height);
        if (Width <= 0 || Width > 65535 || Height <= 0 || Height > 65535)
        {
            return 0;
        }
        return (static_cast<std::uint32_t>(Width) << 16) | static_cast<std::uint32_t>(Height);
    }

    /** @brief 在目标 Pad 上安装一次性首帧时间戳探针。 */
    template<class ClockType>
    inline auto WatchFirstBufferTick(GstElement* Target, const char* PadName,
        std::atomic<typename ClockType::duration::rep>& Tick) noexcept
        -> void
    {
        const auto Pad = StaticPad(Target, PadName);
        if (!Pad)
        {
            return;
        }
        gst_pad_add_probe(
            Pad.get(), GST_PAD_PROBE_TYPE_BUFFER,
            +[](GstPad*, GstPadProbeInfo*, gpointer Data) -> GstPadProbeReturn
            {
                auto& TargetTick = *static_cast<std::atomic<typename ClockType::duration::rep>*>(Data);
                if (!TargetTick.load(std::memory_order_relaxed))
                {
                    typename ClockType::duration::rep Missing = 0;
                    TargetTick.compare_exchange_strong(Missing,
                        ClockType::now().time_since_epoch().count(), std::memory_order_relaxed);
                }
                return GST_PAD_PROBE_REMOVE;
            },
            &Tick, nullptr);
    }

    /** @brief 更新 Bin 中指定 capsfilter 的 Caps，可选先校验下游对端可接受该 Caps。 */
    [[nodiscard]] inline auto ApplyCapsFilter(GstElement* Bin, const char* FilterName,
        const std::string& CapsText, bool VerifyPeerAccept = false) noexcept
        -> bool
    {
        const auto Filter = BinElement(Bin, FilterName);
        const auto Parsed = CapsFromString(CapsText.c_str());
        if (!Filter || !Parsed)
        {
            return false;
        }
        if (VerifyPeerAccept)
        {
            const auto Output = StaticPad(Filter.get(), "src");
            if (!Output || !gst_pad_peer_query_accept_caps(Output.get(), Parsed.get()))
            {
                return false;
            }
        }
        g_object_set(Filter.get(), "caps", Parsed.get(), nullptr);
        return true;
    }

    /** @brief 读取 GstBaseSink 的丢帧计数。 */
    [[nodiscard]] inline auto QuerySinkDroppedCount(GstElement* Sink) noexcept
        -> std::uint64_t
    {
        if (!Sink)
        {
            return 0;
        }
        guint64 Dropped = 0;
        if (auto* SinkStats = gst_base_sink_get_stats(GST_BASE_SINK(Sink)))
        {
            gst_structure_get_uint64(SinkStats, "dropped", &Dropped);
            gst_structure_free(SinkStats);
        }
        return static_cast<std::uint64_t>(Dropped);
    }

    /** @brief 将单调时钟原子刻度转换为可选时间点（0 表示尚未触发）。 */
    template<class ClockType>
    [[nodiscard]] inline auto TickToTimePoint(
        const std::atomic<typename ClockType::duration::rep>& Marker) noexcept
        -> std::optional<typename ClockType::time_point>
    {
        if (const auto Tick = Marker.load(std::memory_order_relaxed))
        {
            return typename ClockType::time_point(typename ClockType::duration(Tick));
        }
        return std::nullopt;
    }

    /** @brief 刷新指定 Pad 当前 Caps 缓存及分辨率文本。 */
    inline auto RefreshPadCapsCache(GstElement* Target, const char* PadName, CapsPtr& CachedCaps,
        std::string& CapsText, unsigned& CapsWidth, unsigned& CapsHeight)
        -> void
    {
        const auto Pad = StaticPad(Target, PadName);
        auto Current = Caps(Pad ? gst_pad_get_current_caps(Pad.get()) : nullptr);
        if (Current == CachedCaps)
        {
            return;
        }
        CachedCaps = std::move(Current);
        CapsText = CachedCaps ? OwnedString(gst_caps_to_string(CachedCaps.get())) : std::string{};
        gint Width = 0;
        gint Height = 0;
        if (CachedCaps && gst_caps_get_size(CachedCaps.get()))
        {
            const auto* Info = gst_caps_get_structure(CachedCaps.get(), 0);
            gst_structure_get_int(Info, "width", &Width);
            gst_structure_get_int(Info, "height", &Height);
        }
        CapsWidth = static_cast<unsigned>(Width > 0 ? Width : 0);
        CapsHeight = static_cast<unsigned>(Height > 0 ? Height : 0);
    }

    /** @brief 比较 32 位回绕序列号，判断 Value 是否严格新于 Previous。 */
    [[nodiscard]] constexpr auto NewerSequence(std::uint32_t Value,
        std::uint32_t Previous) noexcept
        -> bool
    {
        const auto Distance = Value - Previous;
        return Distance != 0u && Distance < 0x80000000u;
    }

#ifdef _WIN32
    /** @brief 在当前媒体线程首次进入实时热路径时绑定 MMCSS 调度档，线程退出自动恢复。 */
    inline auto ElevateMediaThreadPriority() noexcept
        -> void
    {
        // 使用 ScopedMmcssPriority 替代重复的 avrt.dll 加载逻辑，避免每帧重复系统调用。
        thread_local const ScopedMmcssPriority Guard(L"Games", L"Pro Audio", false, 2);
        (void)Guard;
    }
#else
    /** @brief 在 Linux decodebin 自动拼装回调中按注册表优先级优先选用硬件解码器。 */
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    auto PreferHardwareFactories(GstElement* Bin, GstPad* Pad, GstCaps* Caps,
        GValueArray* Factories, gpointer UserData)
        -> GValueArray*;
    G_GNUC_END_IGNORE_DEPRECATIONS

    /** @brief 递归查找 Bin 内匹配指定 GType 的首个元素并返回新增引用。 */
    [[nodiscard]] auto FindElementByType(GstElement* Root, GType Type)
        -> GstElement*;
#endif
} // namespace lr::media::detail
