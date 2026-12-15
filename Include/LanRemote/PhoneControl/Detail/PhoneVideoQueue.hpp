#pragma once

/** @file
 * @brief 手机视频解码后的单帧显示队列。
 */

#include <gst/gst.h>

namespace lr::phone::detail
{
    /**
     * @brief 创建异步显示队列。仅放在解码器之后，拥塞时覆盖尚未显示的旧画面。
     * @return 调用方持有的队列，加入管线后由管线接管。缺少插件时返回空指针。
     */
    [[nodiscard]] inline auto CreatePhoneVideoQueue(unsigned Frames = 1)
        -> GstElement*
    {
        auto* Queue = gst_element_factory_make("queue", "latest-frame");
        if (Queue)
        {
            g_object_set(Queue, "max-size-buffers", Frames, "max-size-bytes", 0u,
                "max-size-time", static_cast<guint64>(0), nullptr);
            gst_util_set_object_arg(G_OBJECT(Queue), "leaky", "downstream");
        }
        return Queue;
    }
}
