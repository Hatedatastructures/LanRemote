#pragma once

#include <LanRemote/Signaling/Identity.hpp>

#include <filesystem>

namespace lr
{

    class IdentityStore
    {
    public:
        explicit IdentityStore(std::filesystem::path Directory);
        /** @brief 读取设备身份，文件缺失时才创建。已有文件读写或解析失败时抛出异常。 */
        Identity LoadOrCreate(std::string_view DeviceName);

        [[nodiscard]] const Identity& CurrentIdentity() const
        {
            return DeviceIdentity;
        }

    private:
        std::filesystem::path Directory;
        Identity DeviceIdentity;
    };

    class TrustStore
    {
    public:
        explicit TrustStore(std::filesystem::path File);
        std::vector<Peer> Load() const;
        void Save(std::span<const Peer> Peers) const;

    private:
        std::filesystem::path File;
    };

    /**
     * @brief 读取并解密当前用户的设置。
     * @param Path DPAPI 文件路径。
     * @return 明文。文件缺失时返回空字节串。
     * @throws std::system_error 文件无法读取。
     * @throws std::runtime_error 文件为空、格式错误或无法解密。
     */
    Bytes LoadUserSettings(const std::filesystem::path& Path);
    void SaveUserSettings(const std::filesystem::path& Path, std::span<const std::uint8_t> Plain);

} // namespace lr
