#include <LanRemote/Platform/Windows/Detail/GamepadHost.hpp>

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>

namespace lr::windows
{
    namespace
    {
        // ViGEmClient.dll 标准 C ABI 结构（无需静态链接或 SDK 头文件即可动态驱动真实 Xbox 360 虚拟手柄）
        constexpr std::uint32_t VigemErrorNone = 0x20000000u;

        struct XusbReport
        {
            std::uint16_t Buttons = 0;
            std::uint8_t LeftTrigger = 0;
            std::uint8_t RightTrigger = 0;
            std::int16_t ThumbLX = 0;
            std::int16_t ThumbLY = 0;
            std::int16_t ThumbRX = 0;
            std::int16_t ThumbRY = 0;
        };

        using VigemAllocFn = void* (*)();
        using VigemFreeFn = void (*)(void*);
        using VigemConnectFn = std::uint32_t (*)(void*);
        using VigemDisconnectFn = void (*)(void*);
        using VigemTargetX360AllocFn = void* (*)();
        using VigemTargetFreeFn = void (*)(void*);
        using VigemTargetAddFn = std::uint32_t (*)(void*, void*);
        using VigemTargetRemoveFn = std::uint32_t (*)(void*, void*);
        using VigemTargetX360UpdateFn = std::uint32_t (*)(void*, void*, XusbReport);
    } // namespace

    struct GamepadHost::ViGEmRuntime
    {
        HMODULE Dll = nullptr;
        void* Client = nullptr;
        std::array<void*, 4> Targets{};
        VigemAllocFn Alloc = nullptr;
        VigemFreeFn Free = nullptr;
        VigemConnectFn Connect = nullptr;
        VigemDisconnectFn Disconnect = nullptr;
        VigemTargetX360AllocFn TargetAlloc = nullptr;
        VigemTargetFreeFn TargetFree = nullptr;
        VigemTargetAddFn TargetAdd = nullptr;
        VigemTargetRemoveFn TargetRemove = nullptr;
        VigemTargetX360UpdateFn TargetUpdate = nullptr;

        ~ViGEmRuntime()
        {
            for (auto*& T : Targets)
            {
                if (T)
                {
                    if (Client && TargetRemove)
                        TargetRemove(Client, T);
                    if (TargetFree)
                        TargetFree(T);
                    T = nullptr;
                }
            }
            if (Client)
            {
                if (Disconnect)
                    Disconnect(Client);
                if (Free)
                    Free(Client);
                Client = nullptr;
            }
            if (Dll)
            {
                FreeLibrary(Dll);
                Dll = nullptr;
            }
        }
    };

    GamepadHost::GamepadHost()
    {
        // 动态加载 ViGEmClient.dll（若已安装 ViGEmBus 驱动则直接驱动原生 X360 虚拟手柄；未安装时静默降级）。
        HMODULE Module = LoadLibraryExW(L"ViGEmClient.dll", nullptr,
            LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!Module)
            return;
        auto Runtime = std::make_unique<ViGEmRuntime>();
        Runtime->Dll = Module;
        Runtime->Alloc = reinterpret_cast<VigemAllocFn>(GetProcAddress(Module, "vigem_alloc"));
        Runtime->Free = reinterpret_cast<VigemFreeFn>(GetProcAddress(Module, "vigem_free"));
        Runtime->Connect = reinterpret_cast<VigemConnectFn>(GetProcAddress(Module, "vigem_connect"));
        Runtime->Disconnect = reinterpret_cast<VigemDisconnectFn>(GetProcAddress(Module, "vigem_disconnect"));
        Runtime->TargetAlloc =
            reinterpret_cast<VigemTargetX360AllocFn>(GetProcAddress(Module, "vigem_target_x360_alloc"));
        Runtime->TargetFree = reinterpret_cast<VigemTargetFreeFn>(GetProcAddress(Module, "vigem_target_free"));
        Runtime->TargetAdd = reinterpret_cast<VigemTargetAddFn>(GetProcAddress(Module, "vigem_target_add"));
        Runtime->TargetRemove = reinterpret_cast<VigemTargetRemoveFn>(GetProcAddress(Module, "vigem_target_remove"));
        Runtime->TargetUpdate =
            reinterpret_cast<VigemTargetX360UpdateFn>(GetProcAddress(Module, "vigem_target_x360_update"));
        if (Runtime->Alloc && Runtime->Free && Runtime->Connect && Runtime->Disconnect &&
            Runtime->TargetAlloc && Runtime->TargetFree && Runtime->TargetAdd && Runtime->TargetRemove &&
            Runtime->TargetUpdate)
        {
            Runtime->Client = Runtime->Alloc();
            if (Runtime->Client && Runtime->Connect(Runtime->Client) == VigemErrorNone)
            {
                DriverPresent_ = true;
                ViGEm_ = std::move(Runtime);
            }
        }
    }

    GamepadHost::~GamepadHost()
    {
        ReleaseAll();
        std::scoped_lock Lock(Mutex_);
        ViGEm_.reset();
    }

    void GamepadHost::EnsureViGEmTargetLocked(unsigned Index)
    {
        if (!ViGEm_ || !ViGEm_->Client || Index >= ViGEm_->Targets.size() || ViGEm_->Targets[Index])
            return;
        void* Target = ViGEm_->TargetAlloc();
        if (!Target)
            return;
        if (ViGEm_->TargetAdd(ViGEm_->Client, Target) == VigemErrorNone)
        {
            ViGEm_->Targets[Index] = Target;
        }
        else
        {
            ViGEm_->TargetFree(Target);
        }
    }

    void GamepadHost::SubmitViGEmLocked(unsigned Index)
    {
        if (!ViGEm_ || !ViGEm_->Client || Index >= ViGEm_->Targets.size() || !ViGEm_->Targets[Index])
            return;
        const auto& S = Slots_[Index];
        XusbReport Report{};
        Report.Buttons = S.Buttons;
        Report.LeftTrigger = S.LeftTrigger;
        Report.RightTrigger = S.RightTrigger;
        Report.ThumbLX = S.LeftStickX;
        Report.ThumbLY = S.LeftStickY;
        Report.ThumbRX = S.RightStickX;
        Report.ThumbRY = S.RightStickY;
        ViGEm_->TargetUpdate(ViGEm_->Client, ViGEm_->Targets[Index], Report);
    }

    void GamepadHost::UnplugAllLocked()
    {
        if (!ViGEm_ || !ViGEm_->Client)
            return;
        for (std::size_t I = 0; I < ViGEm_->Targets.size(); ++I)
        {
            if (void*& T = ViGEm_->Targets[I]; T)
            {
                XusbReport Zero{};
                ViGEm_->TargetUpdate(ViGEm_->Client, T, Zero);
                ViGEm_->TargetRemove(ViGEm_->Client, T);
                ViGEm_->TargetFree(T);
                T = nullptr;
            }
        }
    }

    auto GamepadHost::Apply(Input Event)
        -> void
    {
        if (Event.Kind != InputKind::Gamepad)
            return;
        const unsigned SlotIndex = (Event.A >> 8) & 0xFFu;
        const unsigned Channel = Event.A & 0xFFu;
        if (SlotIndex >= Slots_.size())
            return;
        std::scoped_lock Lock(Mutex_);
        auto& Target = Slots_[SlotIndex];
        Target.Connected = true;
        switch (Channel)
        {
        case 0:
            Target.Buttons = Event.B;
            break;
        case 1:
            Target.LeftStickX = static_cast<std::int16_t>(Event.B);
            break;
        case 2:
            Target.LeftStickY = static_cast<std::int16_t>(Event.B);
            break;
        case 3:
            Target.RightStickX = static_cast<std::int16_t>(Event.B);
            break;
        case 4:
            Target.RightStickY = static_cast<std::int16_t>(Event.B);
            break;
        case 5:
            Target.LeftTrigger = static_cast<std::uint8_t>(std::min<unsigned>(Event.B, 255u));
            break;
        case 6:
            Target.RightTrigger = static_cast<std::uint8_t>(std::min<unsigned>(Event.B, 255u));
            break;
        default:
            break;
        }
        EnsureViGEmTargetLocked(SlotIndex);
        SubmitViGEmLocked(SlotIndex);
    }

    auto GamepadHost::ReleaseAll()
        -> void
    {
        std::scoped_lock Lock(Mutex_);
        for (auto& Slot : Slots_)
            Slot = GamepadState{};
        UnplugAllLocked();
    }

    auto GamepadHost::Slot(unsigned Index) const
        -> GamepadState
    {
        if (Index >= Slots_.size())
            return {};
        std::scoped_lock Lock(Mutex_);
        return Slots_[Index];
    }

} // namespace lr::windows
