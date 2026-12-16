/** @file
 * @brief 无窗口测试 Linux 工作区的设备列表与快照。保留旧消息引用，逐步改变每一种目录输入。
 */
#include "WorkspaceValues.hpp"

#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace
{
    auto Check(bool Condition)
        -> void
    {
        if (!Condition)
        {
            throw std::runtime_error("Linux workspace row mismatch");
        }
    }

    auto Rows(FlValue* Snapshot)
        -> FlValue*
    {
        return fl_value_lookup_string(Snapshot, "devices");
    }

    auto Trial(std::mt19937& Random, unsigned Count)
        -> void
    {
        using lanremote::WorkspaceValue;
        lanremote::WorkspaceData Local;
        lr::viewer::Snapshot Session;
        const lr::Address First{{0xc0000201}, 45861};
        const lr::Address Moved{{0xc0000202}, 45861};
        const lr::Address Extra{{0xc0000203}, 45861};
        lr::Digest Id{};
        for (unsigned I = 0; I < Count; ++I)
        {
            Id[0] = static_cast<std::uint8_t>(I);
            Session.Peers.push_back({Id, "row" + std::to_string(I), First, true});
        }
        Local.Discover({{First, "local", "Linux"}, {First, "alias", "Windows"}, {Extra, "other", "Linux"}});
        g_autoptr(FlValue) Original = WorkspaceValue(Local, Session, nullptr);
        Check(fl_value_get_length(Rows(Original)) == Count + 1);
        auto* Old = fl_value_get_list_value(Rows(Original), Count - 1);
        Check(lanremote::TextArg(Old, "system") == "Linux");
        Check(lanremote::BoolArg(Old, "nearby"));
        g_autoptr(FlValue) Copy = WorkspaceValue(Local, Session, nullptr);
        Check(lanremote::SameWorkspace(Original, Copy) && fl_value_equal(Original, Copy));
        g_autoptr(FlValue) Reversed = fl_value_new_map();
        for (auto I = fl_value_get_length(Copy); I > 0; --I)
        {
            fl_value_set(Reversed, fl_value_get_map_key(Copy, I - 1), fl_value_get_map_value(Copy, I - 1));
        }
        Check(lanremote::SameWorkspace(Original, Reversed) && fl_value_equal(Original, Reversed));
        for (unsigned I = 0; I < 8; ++I)
        {
            Session.Generation = Random();
            Session.Status = "update " + std::to_string(I);
            g_autoptr(FlValue) Update = WorkspaceValue(Local, Session, nullptr);
            Check(Rows(Original) == Rows(Update));
            Check(!lanremote::SameWorkspace(Original, Update) && !fl_value_equal(Original, Update));
        }

        const auto When = static_cast<std::int64_t>(Random()) + 1;
        Local.Connected(Id, When);
        g_autoptr(FlValue) Connected = WorkspaceValue(Local, Session, nullptr);
        g_autoptr(FlValue) Unchanged = WorkspaceValue(Local, Session, nullptr);
        Check(lanremote::SameWorkspace(Connected, Unchanged));
        auto* Recent = fl_value_get_list_value(Rows(Connected), Count - 1);
        Check(fl_value_get_int(fl_value_lookup_string(Recent, "lastConnected")) == When);

        Session.Peers.back().Address = Moved;
        Session.Peers.back().Name = "renamed";
        ++Session.PeerRevision;
        g_autoptr(FlValue) Updated = WorkspaceValue(Local, Session, nullptr);
        Check(!lanremote::SameWorkspace(Connected, Updated) && !fl_value_equal(Connected, Updated));
        auto* Peer = fl_value_get_list_value(Rows(Updated), Count - 1);
        Check(!lanremote::BoolArg(Peer, "nearby"));
        Check(lanremote::TextArg(Peer, "name") == "renamed");
        Check(lanremote::TextArg(Peer, "address") == Moved.Ip.Str());

        Local.Discover({{Moved, "new", "Android"}});
        g_autoptr(FlValue) Found = WorkspaceValue(Local, Session, nullptr);
        Check(fl_value_get_length(Rows(Found)) == Count);
        auto* Matched = fl_value_get_list_value(Rows(Found), Count - 1);
        Check(lanremote::BoolArg(Matched, "nearby") && lanremote::TextArg(Matched, "system") == "Android");

        Session.Peers.pop_back();
        ++Session.PeerRevision;
        g_autoptr(FlValue) Revoked = WorkspaceValue(Local, Session, nullptr);
        Check(fl_value_get_length(Rows(Revoked)) == Count);
        auto* Unknown = fl_value_get_list_value(Rows(Revoked), Count - 1);
        Check(!lanremote::BoolArg(Unknown, "trusted"));
        Check(lanremote::TextArg(Unknown, "name") == "new");
        Local.Discover({});
        g_autoptr(FlValue) Gone = WorkspaceValue(Local, Session, nullptr);
        Check(fl_value_get_length(Rows(Gone)) == Count - 1);
        Check(fl_value_get_int(fl_value_lookup_string(Old, "lastConnected")) == 0);
        Check(lanremote::TextArg(Old, "name") == "row" + std::to_string(Count - 1));
        Check(lanremote::BoolArg(Recent, "nearby"));
        Check(lanremote::BoolArg(Matched, "trusted"));
    }
} // namespace

int main()
{
    std::mt19937 Random(0x4c525743);
    for (unsigned Count = 1; Count <= 128; ++Count)
    {
        Trial(Random, Count);
    }
    std::cout << "128 Linux directory histories preserved across discovery and session changes\n";
}
