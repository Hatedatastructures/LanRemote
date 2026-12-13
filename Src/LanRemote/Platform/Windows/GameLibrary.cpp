#include "GameLibrary.hpp"

#include <windows.h>

#include <algorithm>

namespace lr::windows
{
    namespace
    {
        auto SanitizeField(std::string_view Input) -> std::string
        {
            std::string Out;
            Out.reserve(Input.size());
            for (const char Ch : Input)
            {
                if (Ch != '\t' && Ch != '\r' && Ch != '\n')
                    Out.push_back(Ch);
            }
            return Out;
        }
    }

    auto GameLibrary::Upsert(GameEntry Entry) -> void
    {
        if (Entry.Id.empty())
            return;
        std::error_code Error;
        Entry.Installed = !Entry.ExecutablePath.empty() &&
            std::filesystem::is_regular_file(Entry.ExecutablePath, Error);
        const auto Found = std::ranges::find_if(Entries_,
            [&Entry](const GameEntry& Item) { return Item.Id == Entry.Id; });
        if (Found != Entries_.end())
            *Found = std::move(Entry);
        else
            Entries_.push_back(std::move(Entry));
    }

    auto GameLibrary::Remove(std::string_view GameId) -> bool
    {
        const auto Before = Entries_.size();
        std::erase_if(Entries_, [GameId](const GameEntry& Item) { return Item.Id == GameId; });
        return Entries_.size() != Before;
    }

    auto GameLibrary::RefreshInstalled() -> void
    {
        for (auto& Item : Entries_)
        {
            std::error_code Error;
            Item.Installed = !Item.ExecutablePath.empty() &&
                std::filesystem::is_regular_file(Item.ExecutablePath, Error);
        }
    }

    auto GameLibrary::Find(std::string_view GameId) const -> std::optional<GameEntry>
    {
        const auto Found = std::ranges::find_if(Entries_,
            [GameId](const GameEntry& Item) { return Item.Id == GameId; });
        if (Found == Entries_.end())
            return std::nullopt;
        return *Found;
    }

    auto GameLibrary::List() const -> std::vector<GameEntry>
    {
        return Entries_;
    }

    auto GameLibrary::Launch(std::string_view GameId, std::string& ErrorText) -> bool
    {
        RefreshInstalled();
        const auto Found = Find(GameId);
        if (!Found)
        {
            ErrorText = "game not registered on host";
            return false;
        }
        if (!Found->Installed)
        {
            ErrorText = "game executable is missing or uninstalled";
            return false;
        }

        STARTUPINFOW Startup{};
        Startup.cb = sizeof(Startup);
        PROCESS_INFORMATION Process{};
        const std::wstring App = Found->ExecutablePath.wstring();
        const std::wstring WorkDir = Found->ExecutablePath.parent_path().wstring();
        if (!CreateProcessW(App.c_str(), nullptr, nullptr, nullptr, FALSE,
                CREATE_NEW_CONSOLE | NORMAL_PRIORITY_CLASS, nullptr,
                WorkDir.empty() ? nullptr : WorkDir.c_str(), &Startup, &Process))
        {
            ErrorText = "failed to launch game process";
            return false;
        }
        CloseHandle(Process.hThread);
        CloseHandle(Process.hProcess);
        ErrorText.clear();
        return true;
    }

    auto GameLibrary::EncodeReply() const -> Bytes
    {
        std::string Text;
        for (const auto& Item : Entries_)
        {
            Text += SanitizeField(Item.Id);
            Text.push_back('\t');
            Text += SanitizeField(Item.Title);
            Text.push_back('\t');
            Text += SanitizeField(Item.LayoutPresetId);
            Text.push_back('\t');
            Text.push_back(Item.Installed ? '1' : '0');
            Text.push_back('\n');
        }
        return Bytes(Text.begin(), Text.end());
    }
}
