/** @file
 * @brief 为移动端协议互操作测试提供隔离的回环接收端，批准文件收发并校验回传内容。
 */
#include <LanRemote/Platform/Windows/Runtime.hpp>

#include <fstream>
#include <atomic>
#include <future>
#include <iostream>
#include <thread>

namespace
{
    using namespace std::chrono_literals;

    auto TestPorts()
        -> std::pair<std::uint16_t, std::uint16_t>
    {
        lr::asio::io_context Context;
        const lr::Tcp::endpoint Endpoint(lr::asio::ip::address_v4::loopback(), 0);
        lr::Tcp::acceptor First(Context, Endpoint, false);
        lr::Tcp::acceptor Second(Context, Endpoint, false);
        return {First.local_endpoint().port(), Second.local_endpoint().port()};
    }

    auto Serve(const std::filesystem::path& Directory, std::string_view Mode)
        -> void
    {
        const lr::windows::Interface Loopback{{0x7f000001}, 32, 0, "Mobile fixture"};
        const auto [Control, Pair] = TestPorts();
        lr::windows::DesktopOptions Options{Control, Pair, Loopback, true, {}, {}};
        std::atomic_bool Clicked{false};
        Options.TestInput = [&](lr::Input Event)
        {
            if (Event.Kind == lr::InputKind::Button && Event.A == 1 && Event.B == 1)
            {
                Clicked.store(true);
            }
        };
        const bool TestTerminal = Mode == "--terminal";
        const bool TestView = Mode == "--view";
        const bool TestMultiRes = Mode == "--multi-res";
        const bool TestDesktop = Mode == "--desktop" || TestView || TestMultiRes || Mode == "--relay-desktop";
        const bool TestRelay = Mode == "--relay" || Mode == "--relay-desktop";
        if (TestMultiRes)
        {
            Options.AutoDirectNewPeers = true;
            Options.AutoApproveDirectSessions = true;
            Options.AllowVirtualDisplay = true;
        }
        lr::Bytes TestClipboard = lr::ToBytes("initial");
        Options.TestReadClipboard = [&]
        {
            return lr::windows::ClipboardContent{lr::ClipboardResult::Success, TestClipboard};
        };
        Options.TestWriteClipboard = [&](std::span<const std::uint8_t> Text)
        {
            TestClipboard.assign(Text.begin(), Text.end());
            return lr::ClipboardResult::Success;
        };
        std::optional<lr::RelayConnectionCode> ServiceCode;
        if (TestRelay)
        {
            std::string Value;
            std::getline(std::cin, Value);
            ServiceCode = lr::RelayConnectionCode::Parse(Value);
            if (!ServiceCode || ServiceCode->Service.Ip != Loopback.Address || !ServiceCode->Invitation)
            {
                throw std::runtime_error("loopback Hub fixture required");
            }
            Options.TestInternet = true;
            Options.Internet.Enabled = Options.Internet.UseHub = true;
            Options.Internet.HubAddress = Loopback.Address;
            Options.Internet.HubPort = ServiceCode->Service.Port;
            Options.Internet.HubCertificate = ServiceCode->Certificate;
        }
        Options.FileTransfer = true;
        lr::windows::DesktopService Host(Directory / "profile", "Mobile interop", Options);
        if (TestRelay)
        {
            std::promise<std::string> Enrolled;
            auto Result = Enrolled.get_future();
            Host.VerifyRelayEnrollment(Options.Internet, ServiceCode->Invitation,
                [&Enrolled](std::string Error) { Enrolled.set_value(std::move(Error)); });
            if (!Result.get().empty())
            {
                throw std::runtime_error("Hub fixture enrollment failed");
            }
        }
        Host.Listen(Loopback);
        bool PairRequested = false;
        bool Published = false;
        bool Offered = false;
        bool RefusedFirst = false;
        bool AttachedTerminal = false;
        std::optional<lr::Clock::time_point> ViewStarted;
        std::uint64_t LastDecision = 0;
        const auto Destination = Directory / L"transfer.bin";
        const auto Until = lr::Clock::now() + 100s;
        while (lr::Clock::now() < Until)
        {
            const auto State = Host.Snapshot();
            if (!PairRequested && State.Accepting && (!TestRelay || State.HubOnline))
            {
                if (TestMultiRes)
                    Host.StartPairing(0s, false, lr::windows::PairingFormat::Legacy, true);
                else
                    Host.StartPairing(90s, TestRelay, lr::windows::PairingFormat::NumericPreferred);
                PairRequested = true;
            }
            if (!Published && (TestRelay ? !State.ShortPairingCode.empty() : State.Pairing.has_value()))
            {
                // The parent test consumes this private stdout pipe. Never log its payload.
                std::cout << (TestRelay ? State.ShortPairingCode : State.Pairing->Str()) << std::endl;
                Published = true;
            }
            if (State.Confirmation && State.Confirmation->Id != LastDecision)
            {
                const auto& Request = *State.Confirmation;
                LastDecision = Request.Id;
                const bool FileRequest = Request.Tool == lr::windows::SessionTool::Files;
                const bool Clipboard = Request.Tool == lr::windows::SessionTool::ClipboardRead ||
                    Request.Tool == lr::windows::SessionTool::ClipboardWrite;
                const bool Allow = Request.Pairing || Clipboard || (FileRequest && RefusedFirst && (Mode.empty() || TestRelay)) ||
                    (TestDesktop && Request.Tool == (TestView ? lr::windows::SessionTool::View : lr::windows::SessionTool::Desktop)) ||
                    (TestTerminal && Request.Tool == lr::windows::SessionTool::Terminal);
                Host.Confirm(Request.Id, Allow);
                if (FileRequest)
                {
                    RefusedFirst = true;
                }
            }
            if (TestTerminal && !State.Terminals.empty())
            {
                AttachedTerminal = true;
            }
            if (AttachedTerminal && State.Terminals.empty())
            {
                return;
            }
            const auto& Current = State.Session;
            if (TestView && Clicked.load())
            {
                throw std::runtime_error("view-only session delivered input");
            }
            if (TestView && Current.Tool == lr::windows::SessionTool::View && Current.Phase == lr::Phase::Streaming)
            {
                if (!ViewStarted)
                {
                    ViewStarted = lr::Clock::now();
                }
                if (lr::Clock::now() - *ViewStarted >= 4s)
                {
                    return;
                }
            }
            if (TestDesktop && !TestView && !TestMultiRes && Clicked.load() && Current.Phase == lr::Phase::Streaming)
            {
                return;
            }
            const bool SharingFiles = Current.Tool == lr::windows::SessionTool::Files;
            if (SharingFiles && Current.File.Phase == lr::FilePhase::Incoming)
            {
                Host.ApproveFile(Destination, Current.Generation, Current.File.Id);
            }
            if (SharingFiles && Current.File.Phase == lr::FilePhase::Complete)
            {
                if (!Offered)
                {
                    Host.OfferFile(Destination, Current.Generation);
                    Offered = true;
                }
                else if (Current.File.Name == "transfer.bin")
                {
                    if (State.Peers.size() != 1)
                    {
                        throw std::runtime_error("expected one trusted device");
                    }
                    Host.Revoke(State.Peers.front().Fingerprint);
                }
            }
            if (Offered && State.Peers.empty() && !SharingFiles)
            {
                return;
            }
            std::this_thread::sleep_for(10ms);
        }
        throw std::runtime_error("mobile interop timeout");
    }
}

int main(int Count, char** Arguments)
try
{
    const std::string_view Mode = Count == 3 ? Arguments[2] : "";
    if ((Count != 2 && (Count != 3 || (Mode != "--terminal" && Mode != "--desktop" && Mode != "--view" &&
            Mode != "--multi-res" && Mode != "--relay-desktop" && Mode != "--relay"))) ||
        !std::filesystem::is_empty(Arguments[1]))
    {
        return 2;
    }
    Serve(Arguments[1], Mode);
    return 0;
}
catch (const std::exception& Error)
{
    std::cerr << Error.what() << '\n';
    return 1;
}
