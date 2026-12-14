#include "WinThreadPolicy.hpp"

#ifdef _WIN32
#include <windows.h>
#include <timeapi.h>

namespace lr::media
{
    namespace
    {
        using SetMmThreadFn = HANDLE(WINAPI*)(LPCWSTR, LPDWORD);
        using RevertMmThreadFn = BOOL(WINAPI*)(HANDLE);

        struct AvrtApi
        {
            SetMmThreadFn SetCharacteristics = nullptr;
            RevertMmThreadFn Revert = nullptr;
        };

        auto LoadAvrt() noexcept -> const AvrtApi&
        {
            static const AvrtApi Api = []()
            {
                AvrtApi Out{};
                if (const auto Module = LoadLibraryW(L"avrt.dll"))
                {
                    Out.SetCharacteristics = reinterpret_cast<SetMmThreadFn>(
                        GetProcAddress(Module, "AvSetMmThreadCharacteristicsW"));
                    Out.Revert = reinterpret_cast<RevertMmThreadFn>(
                        GetProcAddress(Module, "AvRevertMmThreadCharacteristics"));
                }
                return Out;
            }();
            return Api;
        }

        auto AttachMmcss(const wchar_t* PrimaryTask, const wchar_t* FallbackTask) noexcept -> HANDLE
        {
            const auto& Api = LoadAvrt();
            if (!Api.SetCharacteristics)
                return nullptr;
            DWORD TaskIndex = 0;
            HANDLE Handle = PrimaryTask ? Api.SetCharacteristics(PrimaryTask, &TaskIndex) : nullptr;
            if (!Handle && FallbackTask)
            {
                TaskIndex = 0;
                Handle = Api.SetCharacteristics(FallbackTask, &TaskIndex);
            }
            return Handle;
        }
    } // namespace

    namespace detail
    {
        ScopedMmcssPriority::ScopedMmcssPriority(const wchar_t* PrimaryTask, const wchar_t* FallbackTask,
            bool HighResTimer, int PriorityLevel) noexcept
        {
            if (HighResTimer)
            {
                HighResTimer_ = (timeBeginPeriod(1) == TIMERR_NOERROR);
            }
            MmcssHandle_ = AttachMmcss(PrimaryTask, FallbackTask);
            SetThreadPriority(GetCurrentThread(), PriorityLevel);
        }

        ScopedMmcssPriority::~ScopedMmcssPriority() noexcept
        {
            if (MmcssHandle_)
            {
                if (const auto& Api = LoadAvrt(); Api.Revert)
                {
                    Api.Revert(MmcssHandle_);
                }
                MmcssHandle_ = nullptr;
            }
            if (HighResTimer_)
            {
                timeEndPeriod(1);
                HighResTimer_ = false;
            }
        }
    } // namespace detail

    auto BoostGamingThreadPriority() noexcept -> bool
    {
        struct ThreadMmcssGuard
        {
            HANDLE Handle = nullptr;

            ~ThreadMmcssGuard()
            {
                if (Handle)
                {
                    if (const auto& Api = LoadAvrt(); Api.Revert)
                    {
                        Api.Revert(Handle);
                    }
                }
            }
        };

        thread_local ThreadMmcssGuard Guard;
        bool Ok = (Guard.Handle != nullptr);
        if (!Guard.Handle)
        {
            Guard.Handle = AttachMmcss(L"Games", L"Pro Audio");
            Ok = (Guard.Handle != nullptr);
        }
        return (SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST) != FALSE) || Ok;
    }

    ScopedHighResTimer::ScopedHighResTimer() noexcept
    {
        Active_ = (timeBeginPeriod(1) == TIMERR_NOERROR);
    }

    ScopedHighResTimer::~ScopedHighResTimer() noexcept
    {
        if (Active_)
        {
            timeEndPeriod(1);
            Active_ = false;
        }
    }
} // namespace lr::media
#endif
