#pragma once

/** @file
 * @brief Windows 采集和呈现共用的 D3D11 设备锁及写映射。
 */
#ifdef _WIN32
#include <gst/d3d11/gstd3d11.h>

#include <type_traits>

namespace lr::media::detail
{
    class D3d11DeviceLock
    {
    public:
        explicit D3d11DeviceLock(GstD3D11Device* Device) noexcept : Device_(Device)
        {
            gst_d3d11_device_lock(Device_);
        }
        ~D3d11DeviceLock()
        {
            gst_d3d11_device_unlock(Device_);
        }

        D3d11DeviceLock(const D3d11DeviceLock&) = delete;
        D3d11DeviceLock& operator=(const D3d11DeviceLock&) = delete;

    private:
        GstD3D11Device* Device_;
    };

    /** @brief 在缓冲池持有的纹理上同步写入，并在返回前解除映射。回调仅在设备锁内借用纹理。 */
    template<class Write>
    [[nodiscard]] auto WriteTexture(GstMemory* Memory, Write Populate) noexcept -> bool
    {
        static_assert(std::is_nothrow_invocable_v<Write, ID3D11Texture2D*, UINT>);
        if (!Memory || !gst_is_d3d11_memory(Memory))
            return false;
        auto* Native = GST_D3D11_MEMORY_CAST(Memory);
        GstMapInfo Map{};
        if (!Native->device ||
            gst_d3d11_memory_get_native_type(Native) != GST_D3D11_MEMORY_NATIVE_TYPE_TEXTURE_2D ||
            !gst_memory_map(Memory, &Map, static_cast<GstMapFlags>(GST_MAP_WRITE | GST_MAP_D3D11)))
            return false;
        {
            D3d11DeviceLock Guard(Native->device);
            Populate(reinterpret_cast<ID3D11Texture2D*>(Map.data), gst_d3d11_memory_get_subresource_index(Native));
        }
        gst_memory_unmap(Memory, &Map);
        return true;
    }
} // namespace lr::media::detail
#endif
