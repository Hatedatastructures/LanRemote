#include <LanRemote/Platform/Windows/Display.hpp>
#include <LanRemote/Platform/Windows/Detail/Display/CcdTopology.hpp>

#include <algorithm>
#include <cstdlib>
#include <iterator>
#include <map>
#include <span>

namespace lr::windows
{
    namespace
    {
        auto ScreenMode(const std::wstring& Device, DWORD Index)
            -> std::optional<DEVMODEW>
        {
            DEVMODEW Mode{};
            Mode.dmSize = sizeof(Mode);
            if (Device.empty() || !EnumDisplaySettingsExW(Device.c_str(), Index, &Mode, 0))
            {
                return {};
            }
            return Mode;
        }

        auto ModeSize(const DEVMODEW& Mode) noexcept
            -> ScreenSize
        {
            return {Mode.dmPelsWidth, Mode.dmPelsHeight};
        }

        auto SameScreenMode(const DEVMODEW& A, const DEVMODEW& B) noexcept
            -> bool
        {
            return ModeSize(A) == ModeSize(B) && A.dmDisplayFrequency == B.dmDisplayFrequency &&
                A.dmDisplayOrientation == B.dmDisplayOrientation;
        }

        auto UsableScreenMode(const DEVMODEW& Mode, const DEVMODEW& Current) noexcept
            -> bool
        {
            return Mode.dmBitsPerPel >= 32 && Mode.dmDisplayOrientation == Current.dmDisplayOrientation &&
                !(Mode.dmDisplayFlags & DM_INTERLACED) && Mode.dmPelsWidth >= 640 &&
                Mode.dmPelsHeight >= 480 && Mode.dmPelsWidth <= 16384 && Mode.dmPelsHeight <= 16384;
        }

        auto ChangeScreenMode(const std::wstring& Device, DEVMODEW Mode)
            -> bool
        {
            Mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
            return ChangeDisplaySettingsExW(Device.c_str(), &Mode, nullptr, CDS_TEST, nullptr) ==
                DISP_CHANGE_SUCCESSFUL &&
                ChangeDisplaySettingsExW(Device.c_str(), &Mode, nullptr, 0, nullptr) ==
                DISP_CHANGE_SUCCESSFUL;
        }

        struct ScaleChange
        {
            DISPLAYCONFIG_DEVICE_INFO_HEADER Header{};
            std::int32_t Step = 0;
        };

        static_assert(sizeof(ScaleChange) == 24);
    } // namespace

    namespace detail
    {
        auto ScreenDevice(const DisplayInfo& Display)
            -> std::wstring
        {
            MONITORINFOEXW Mode{};
            Mode.cbSize = sizeof(Mode);
            if (!Display.Monitor || !GetMonitorInfoW(reinterpret_cast<HMONITOR>(Display.Monitor), &Mode))
            {
                return {};
            }
            return Mode.szDevice;
        }

        auto ReadDisplayScale(const DisplayInfo& Display)
            -> std::optional<ScaleQuery>
        {
            const auto Name = ScreenDevice(Display);
            if (Name.empty())
            {
                return {};
            }
            const auto Paths = ActivePaths();
            const auto Match = std::ranges::find_if(Paths,
                [&](const auto& Path) { return SourceName(Path.sourceInfo) == Name; });
            if (Match == Paths.end() ||
                std::ranges::any_of(std::next(Match), Paths.end(),
                    [&](const auto& Path) { return SameSource(Path, *Match); }))
            {
                return {};
            }
            ScaleQuery Query{{static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(-3), sizeof(ScaleQuery),
                Match->sourceInfo.adapterId, Match->sourceInfo.id}};
            if (DisplayConfigGetDeviceInfo(&Query.Header) != ERROR_SUCCESS)
            {
                return {};
            }
            constexpr auto Count = static_cast<int>(ScaleSteps.size());
            if (Query.Min > 0 || Query.Min <= -Count || Query.Max < 0 || Query.Max >= Count ||
                Query.Max - Query.Min >= Count || Query.Current < Query.Min || Query.Current > Query.Max)
            {
                return {};
            }
            return Query;
        }

        auto WriteDisplayScale(const ScaleQuery& Query, unsigned Percent)
            -> bool
        {
            const auto Steps =
                std::span(ScaleSteps).first(static_cast<std::size_t>(Query.Max - Query.Min + 1));
            const auto Value = std::ranges::find(Steps, Percent);
            if (Value == Steps.end())
            {
                return false;
            }
            ScaleChange Change{{static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(-4), sizeof(ScaleChange),
                                   Query.Header.adapterId, Query.Header.id},
                Query.Min + static_cast<std::int32_t>(Value - Steps.begin())};
            return DisplayConfigSetDeviceInfo(&Change.Header) == ERROR_SUCCESS;
        }
    } // namespace detail

    struct ScreenModeLease::State
    {
        struct Entry
        {
            std::wstring Device;
            DEVMODEW Original;
            DEVMODEW Applied;
        };

        std::map<unsigned, Entry> Entries;

        struct ScaleEntry
        {
            std::wstring Device;
            unsigned Original;
            unsigned Applied;
        };

        std::map<unsigned, ScaleEntry> ScaleEntries;
    };

    ScreenModeLease::ScreenModeLease() : Implementation(std::make_unique<State>())
    {
    }

    ScreenModeLease::~ScreenModeLease()
    {
        while (!Implementation->Entries.empty())
        {
            const auto Id = Implementation->Entries.begin()->first;
            try
            {
                (void)Restore(Id);
            }
            catch (const std::exception&)
            {
            }
            Implementation->Entries.erase(Id);
        }
        try
        {
            if (Implementation->ScaleEntries.empty())
            {
                return;
            }
            const auto Displays = ActiveDisplays();
            for (const auto& [Id, Entry] : Implementation->ScaleEntries)
            {
                const auto Display = std::ranges::find(Displays, Id, &DisplayInfo::Id);
                if (Display == Displays.end() || detail::ScreenDevice(*Display) != Entry.Device)
                {
                    continue;
                }
                if (const auto Query = detail::ReadDisplayScale(*Display);
                    Query &&
                    detail::ScaleSteps[static_cast<std::size_t>(Query->Current - Query->Min)] ==
                        Entry.Applied)
                {
                    (void)detail::WriteDisplayScale(*Query, Entry.Original);
                }
            }
        }
        catch (const std::exception&)
        {
        }
    }

    ScreenModes ScreenModeLease::Modes(const DisplayInfo& Display) const
    {
        if (Display.IsVirtual)
        {
            if (Display.Bounds.Width < 320 || Display.Bounds.Height < 180)
            {
                return {};
            }
            const ScreenSize Current{static_cast<unsigned>(Display.Bounds.Width) & ~1u,
                static_cast<unsigned>(Display.Bounds.Height) & ~1u};
            return ScreenModes{Current, {Current}};
        }
        const auto Device = detail::ScreenDevice(Display);
        const auto Current = ScreenMode(Device, ENUM_CURRENT_SETTINGS);
        if (!Current)
        {
            return {};
        }
        const auto Entry = Implementation->Entries.find(Display.Id);
        ScreenModes Result{
            ModeSize(Entry == Implementation->Entries.end() ? *Current : Entry->second.Original),
            {ModeSize(*Current)}};
        for (DWORD Index = 0; Index < 2048; ++Index)
        {
            const auto Mode = ScreenMode(Device, Index);
            if (!Mode)
            {
                break;
            }
            const auto Size = ModeSize(*Mode);
            if (UsableScreenMode(*Mode, *Current) &&
                std::ranges::find(Result.Sizes, Size) == Result.Sizes.end())
            {
                Result.Sizes.push_back(Size);
            }
        }
        std::ranges::sort(Result.Sizes,
            [](ScreenSize A, ScreenSize B)
            {
                if (A.Width != B.Width)
                {
                    return A.Width > B.Width;
                }
                return A.Height > B.Height;
            });
        if (Result.Sizes.size() > 64)
        {
            Result.Sizes.resize(64);
        }
        return Result;
    }

    std::optional<ScreenScales> ScreenModeLease::Scales(const DisplayInfo& Display) const
    {
        const auto Query = detail::ReadDisplayScale(Display);
        if (!Query)
        {
            return {};
        }
        return ScreenScales{
            detail::ScaleSteps[static_cast<std::size_t>(Query->Current - Query->Min)],
            detail::ScaleSteps[static_cast<std::size_t>(-Query->Min)],
            {detail::ScaleSteps.begin(),
                detail::ScaleSteps.begin() + static_cast<std::ptrdiff_t>(Query->Max - Query->Min + 1)}};
    }

    bool ScreenModeLease::Scale(const DisplayInfo& Display, unsigned Percent)
    {
        const auto Query = detail::ReadDisplayScale(Display);
        if (!Query || !Display.Id)
        {
            return false;
        }
        const auto Current = detail::ScaleSteps[static_cast<std::size_t>(Query->Current - Query->Min)];
        if (Current == Percent)
        {
            return true;
        }
        auto& Scales = Implementation->ScaleEntries;
        const auto Entry = Scales.find(Display.Id);
        const auto Original =
            Entry != Scales.end() && Current == Entry->second.Applied ? Entry->second.Original : Current;
        const auto Device = detail::ScreenDevice(Display);
        if (!detail::WriteDisplayScale(*Query, Percent))
        {
            return false;
        }
        // 虚拟显示器在会话结束时会被整块卸载并原子恢复物理主屏，跳过重复的虚拟屏 DPI 回写可避免断连时触发双倍 WM_DPICHANGED。
        if (Display.IsVirtual)
        {
            return true;
        }
        try
        {
            Scales.insert_or_assign(Display.Id, State::ScaleEntry{Device, Original, Percent});
        }
        catch (const std::exception&)
        {
            (void)detail::WriteDisplayScale(*Query, Current);
            throw;
        }
        return true;
    }

    bool ScreenModeLease::Apply(const DisplayInfo& Display, ScreenSize Size)
    {
        if (!Size.Width)
        {
            return Restore(Display.Id);
        }
        if (Display.IsVirtual || !Display.Id)
        {
            return false;
        }
        const auto Device = detail::ScreenDevice(Display);
        const auto Current = ScreenMode(Device, ENUM_CURRENT_SETTINGS);
        if (!Current)
        {
            return false;
        }
        if (ModeSize(*Current) == Size)
        {
            return true;
        }
        std::optional<DEVMODEW> Choice;
        for (DWORD Index = 0; Index < 2048; ++Index)
        {
            const auto Mode = ScreenMode(Device, Index);
            if (!Mode)
            {
                break;
            }
            if (!UsableScreenMode(*Mode, *Current) || ModeSize(*Mode) != Size)
            {
                continue;
            }
            const auto Distance = [Current](const DEVMODEW& Value)
            {
                return std::abs(static_cast<int>(Value.dmDisplayFrequency) -
                    static_cast<int>(Current->dmDisplayFrequency));
            };
            if (!Choice || Distance(*Mode) < Distance(*Choice))
            {
                Choice = *Mode;
            }
        }
        if (!Choice)
        {
            return false;
        }
        auto& Entries = Implementation->Entries;
        const auto Entry = Entries.find(Display.Id);
        const auto Original = Entry != Entries.end() && SameScreenMode(*Current, Entry->second.Applied)
            ? Entry->second.Original
            : *Current;
        if (!ChangeScreenMode(Device, *Choice))
        {
            return false;
        }
        const auto Applied = ScreenMode(Device, ENUM_CURRENT_SETTINGS);
        if (!Applied || ModeSize(*Applied) != Size)
        {
            (void)ChangeScreenMode(Device, *Current);
            return false;
        }
        Entries.insert_or_assign(Display.Id, State::Entry{Device, Original, *Applied});
        return true;
    }

    bool ScreenModeLease::Restore(unsigned Id)
    {
        auto& Entries = Implementation->Entries;
        const auto Entry = Entries.find(Id);
        if (Entry == Entries.end())
        {
            return true;
        }
        const auto& [Device, Original, Applied] = Entry->second;
        const auto Current = ScreenMode(Device, ENUM_CURRENT_SETTINGS);
        const auto Displays = ActiveDisplays();
        const auto Display = std::ranges::find(Displays, Id, &DisplayInfo::Id);
        if (Current && Display != Displays.end() && detail::ScreenDevice(*Display) == Device &&
            SameScreenMode(*Current, Applied) && !ChangeScreenMode(Device, Original))
        {
            return false;
        }
        Entries.erase(Entry);
        return true;
    }

    bool ScreenModeLease::Changed() const
    {
        return !Implementation->Entries.empty() || !Implementation->ScaleEntries.empty();
    }
} // namespace lr::windows
