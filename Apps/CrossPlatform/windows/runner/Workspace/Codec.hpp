/**
 * @file Codec.hpp
 * @brief Windows 工作区桥接使用的 Flutter 数据编解码与本地系统辅助声明。
 */

#pragma once

#include <LanRemote/Platform/Windows/Desktop.hpp>
#include <LanRemote/Platform/Windows/Detail/Runtime/DeviceList.hpp>
#include <LanRemote/Platform/Windows/Runtime.hpp>

#include <flutter/encodable_value.h>
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace workspace
{

    using Value = flutter::EncodableValue;
    using Map = flutter::EncodableMap;
    using List = flutter::EncodableList;

    /** @brief 借用字段名至 EncodeMap 返回。容器和字符串直接在最终类型上构造。 */
    struct EncodedField
    {
        const char* Key;
        Value Data;

        template<class T>
        EncodedField(const char* Name, T&& Item) : Key(Name)
        {
            using Type = std::remove_cvref_t<T>;
            if constexpr (std::is_same_v<Type, std::string> || std::is_same_v<Type, List> ||
                          std::is_same_v<Type, Map>)
                Data.emplace<Type>(std::forward<T>(Item));
            else
                Data = std::forward<T>(Item);
        }
    };

    /** @brief 只消费本次调用的字段数组，避免 initializer_list 复制嵌套列表与映射。 */
    template<std::size_t Count>
    [[nodiscard]] auto EncodeMap(EncodedField (&&Fields)[Count]) -> Value
    {
        Value Result;
        auto& Entries = Result.emplace<Map>();
        for (auto& Item : Fields)
            Entries.emplace(Item.Key, std::move(Item.Data));
        return Result;
    }

    /** @brief 消费已合并的设备行，编码为 Flutter 设备列表元素。 */
    [[nodiscard]] auto EncodeDevice(lr::windows::runtime::DeviceRow&& Row) -> Value;

    /** @brief 随包携带的虚拟显示驱动安装脚本与驱动目录。 */
    struct VirtualDriverFiles
    {
        std::filesystem::path Script;
        std::filesystem::path DriverDir;
    };

    /** @brief 读取映射表中的指定字段，不存在时返回空值引用。 */
    [[nodiscard]] auto Field(const Map& Values, const char* Key)
        -> const Value&;

    /** @brief 读取字符串字段，不存在或类型不符时返回空字符串。 */
    [[nodiscard]] auto Text(const Map& Values, const char* Key)
        -> std::string;

    /** @brief 读取布尔开关字段，缺失时抛出运行时错误。 */
    [[nodiscard]] auto Toggle(const Map& Values, const char* Key)
        -> bool;

    /** @brief 读取整数参数字段，缺失时抛出运行时错误。 */
    [[nodiscard]] auto Integer(const Map& Values, const char* Key)
        -> std::int64_t;

    /** @brief 判断指定键在参数映射中是否提供非空值。 */
    [[nodiscard]] auto Provided(const Map& Values, const char* Key)
        -> bool;

    /** @brief 读取并校验无符号整数范围，未提供时保留原值。 */
    [[nodiscard]] auto Limit(const Map& Values, const char* Key, unsigned Old, unsigned Min, unsigned Max)
        -> unsigned;

    /** @brief 编码视频画质配置与自适应策略。 */
    [[nodiscard]] auto EncodeQuality(const lr::VideoConfig& Quality, const lr::QualityPolicy& Policy)
        -> Value;

    /** @brief 解析并校验 Flutter 传入的视频画质配置。 */
    [[nodiscard]] auto ReadQuality(const Map& Args, lr::VideoConfig Current)
        -> lr::VideoConfig;

    /** @brief 解析 Flutter 传入的画质自适应策略。 */
    [[nodiscard]] auto ReadPolicy(const Map& Args, lr::QualityPolicy Current)
        -> lr::QualityPolicy;

    /** @brief 返回会话阶段对应的 Flutter 契约标识名。 */
    [[nodiscard]] auto PhaseName(lr::Phase Phase)
        -> const char*;

    /** @brief 编码当前会话的文件传输状态。 */
    [[nodiscard]] auto EncodeFile(const lr::FileProgress& File)
        -> Value;

    /** @brief 编码远端显示器列表。 */
    [[nodiscard]] auto EncodeDisplays(const std::vector<lr::DisplayMode>& Modes)
        -> List;

    /** @brief 编码虚拟扩展屏创建尝试记录。 */
    [[nodiscard]] auto EncodeExtensionAttempts(const std::vector<lr::windows::ExtensionAttempt>& Attempts)
        -> List;

    /** @brief 编码本机活动终端列表。 */
    [[nodiscard]] auto EncodeTerminals(const std::vector<lr::terminal::TerminalInfo>& Terminals)
        -> List;

    /** @brief 编码待确认的配对或会话审批请求。 */
    [[nodiscard]] auto EncodeConfirmation(const lr::windows::Confirmation& Request)
        -> Value;

    /** @brief 编码会话窗口偏好与快捷键设置。 */
    [[nodiscard]] auto EncodeSessionPreferences(const lr::windows::SessionPreferences& Prefs)
        -> Value;

    /** @brief 编码账号登录与同步状态。 */
    [[nodiscard]] auto EncodeAccount(const lr::windows::AccountState& Account)
        -> Value;

    /** @brief 编码远程协助状态与剩余有效时间。 */
    [[nodiscard]] auto EncodeAssistance(
        const lr::windows::AssistanceState& Assistance, lr::Digest LocalFingerprint)
        -> Value;

    /** @brief 编码路由、代理与端口映射配置。 */
    [[nodiscard]] auto EncodeNetwork(const lr::windows::InternetSettings& Internet)
        -> Value;

    /** @brief 编码自建中继连接配置与在线状态。 */
    [[nodiscard]] auto EncodeHub(const lr::windows::InternetSettings& Internet, bool HubOnline,
        const std::string& HubStatus, lr::Digest LocalFingerprint)
        -> Value;

    /** @brief 查找随包附带的 SudoVDA 虚拟屏幕驱动与安装脚本。 */
    [[nodiscard]] auto FindVirtualDriverFiles()
        -> std::optional<VirtualDriverFiles>;

    /** @brief 提权执行随包附带的虚拟屏幕驱动安装脚本，失败时返回可读错误说明。 */
    [[nodiscard]] auto RunVirtualDriverInstaller(HWND Owner, const VirtualDriverFiles& Files)
        -> std::string;

    /** @brief 读取 Windows 当前系统透明效果开关（高对比度下强制关闭）。 */
    [[nodiscard]] auto LocalSystemTransparent()
        -> bool;

    /** @brief 读取 Windows DWM 系统主题强调色（ARGB 格式）。 */
    [[nodiscard]] auto LocalSystemAccent()
        -> std::int32_t;

    /** @brief 将网络接口索引转换为适配器 GUID 字符串。 */
    [[nodiscard]] auto AdapterGuid(unsigned Index)
        -> std::string;

    /** @brief 返回当前远控输入受限提示文本，未受限时返回空视图。 */
    [[nodiscard]] auto RemoteInputNotice(const lr::windows::SessionInfo& Info)
        -> std::wstring_view;

    /** @brief 解析并创建截屏或录屏对应的 LanRemote 输出目录。 */
    [[nodiscard]] auto MediaOutputDirectory(REFKNOWNFOLDERID FolderId)
        -> std::filesystem::path;

    /** @brief 生成本地时间戳文件名标签（YYYYMMDD_HHMMSS）。 */
    [[nodiscard]] auto TimestampTag()
        -> std::wstring;

    /** @brief 通过 WIC 将 BGRA 帧缓冲保存为 PNG 文件。 */
    [[nodiscard]] auto SaveVideoStillPng(
        const lr::media::VideoStill& Still, const std::filesystem::path& Path)
        -> bool;

    /** @brief 弹出系统打开或保存文件对话框并返回用户选中的本地路径。 */
    [[nodiscard]] auto SelectFile(HWND Owner, const std::optional<std::wstring>& Suggested,
        Microsoft::WRL::ComPtr<IFileDialog>& Dialog, const bool& Closing)
        -> std::optional<std::filesystem::path>;

} // namespace workspace
