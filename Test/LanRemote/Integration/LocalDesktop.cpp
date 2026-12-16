/** @file
 * @brief 只链接到隔离的桌面与移动互操作测试。剪贴板数据保存在进程内，测试不允许设备或显示写入。
 */
#include <windows.h>

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <map>
#include <mutex>
#include <string>

namespace
{
    struct Clipboard
    {
        std::map<UINT, HANDLE> Blocks;
        std::map<std::wstring, UINT> Names;
        std::recursive_mutex Mutex;
        std::atomic<DWORD> Revision{1};

        auto Clear() -> void
        {
            for (const auto& [Type, Block] : Blocks)
            {
                GlobalFree(Block);
            }
            Blocks.clear();
        }

        ~Clipboard()
        {
            Clear();
        }
    } Data;

    BOOL WINAPI Open(HWND)
    {
        return Data.Mutex.try_lock();
    }

    BOOL WINAPI Close()
    {
        Data.Mutex.unlock();
        return TRUE;
    }

    BOOL WINAPI Empty()
    {
        Data.Clear();
        ++Data.Revision;
        return TRUE;
    }

    UINT WINAPI Register(LPCWSTR Name)
    {
        std::scoped_lock Lock(Data.Mutex);
        return Data.Names.try_emplace(Name, static_cast<UINT>(0xc000 + Data.Names.size())).first->second;
    }

    HANDLE WINAPI Set(UINT Type, HANDLE Block)
    {
        if (!Block)
            return nullptr;
        auto& Old = Data.Blocks[Type];
        if (Old && Old != Block)
            GlobalFree(Old);
        Old = Block;
        ++Data.Revision;
        return Block;
    }

    HANDLE WINAPI Get(UINT Type)
    {
        std::scoped_lock Lock(Data.Mutex);
        const auto It = Data.Blocks.find(Type);
        return It == Data.Blocks.end() ? nullptr : It->second;
    }

    BOOL WINAPI Available(UINT Type)
    {
        return Get(Type) != nullptr;
    }

    DWORD WINAPI Revision()
    {
        return Data.Revision.load();
    }

    [[noreturn]] auto UnexpectedDeviceCall() -> void
    {
        std::cerr << "The isolated fixture cannot change system devices or displays\n";
        std::_Exit(78);
    }

    LONG WINAPI Mode(LPCWSTR, LPDEVMODEW, HWND, DWORD, LPVOID)
    {
        UnexpectedDeviceCall();
    }

    LONG WINAPI Layout(UINT32, DISPLAYCONFIG_PATH_INFO*, UINT32, DISPLAYCONFIG_MODE_INFO*, UINT32)
    {
        UnexpectedDeviceCall();
    }

    LONG WINAPI DisplayInfo(DISPLAYCONFIG_DEVICE_INFO_HEADER*)
    {
        UnexpectedDeviceCall();
    }

    BOOL WINAPI DeviceIo(HANDLE, DWORD, LPVOID, DWORD, LPVOID, DWORD, LPDWORD, LPOVERLAPPED)
    {
        UnexpectedDeviceCall();
    }
} // namespace

// 与 WindowsInput.cpp 相同，替身只在链接测试可执行文件时提供。
extern "C"
{
    decltype(&::OpenClipboard) __imp_OpenClipboard = Open;
    decltype(&::CloseClipboard) __imp_CloseClipboard = Close;
    decltype(&::EmptyClipboard) __imp_EmptyClipboard = Empty;
    decltype(&::SetClipboardData) __imp_SetClipboardData = Set;
    decltype(&::GetClipboardData) __imp_GetClipboardData = Get;
    decltype(&::GetClipboardSequenceNumber) __imp_GetClipboardSequenceNumber = Revision;
    decltype(&::RegisterClipboardFormatW) __imp_RegisterClipboardFormatW = Register;
    decltype(&::IsClipboardFormatAvailable) __imp_IsClipboardFormatAvailable = Available;
    decltype(&::ChangeDisplaySettingsExW) __imp_ChangeDisplaySettingsExW = Mode;
    decltype(&::SetDisplayConfig) __imp_SetDisplayConfig = Layout;
    decltype(&::DisplayConfigSetDeviceInfo) __imp_DisplayConfigSetDeviceInfo = DisplayInfo;
    decltype(&::DeviceIoControl) __imp_DeviceIoControl = DeviceIo;
}
