#include <LanRemote/Media/Endpoint.hpp>
#include <LanRemote/Platform/Windows/System.hpp>

#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
#include <thread>

using namespace lr;
using namespace lr::media;
using namespace std::chrono_literals;

int main()
try
{
    std::atomic<unsigned> Inputs = 0;
    const auto Config = VideoConfig{1280, 720, 30, 4500, 60, true};
    const IPv4 Local{0x7f000001};
    auto Sender = std::make_unique<Endpoint>(Options{true, Config, Local, Local, nullptr, 0, true,
        [&](Input Event)
        {
            if (Event.Kind == InputKind::Move)
                ++Inputs;
        },
        [] {}});
    auto Receiver =
        std::make_unique<Endpoint>(Options{false, Config, Local, Local, nullptr, 0, false, {}, [] {}});
    Sender->Start();
    Receiver->Start();
    Sender->Offer();

    std::optional<std::string> Offer;
    std::optional<std::string> Answer;
    bool RemoteOfferSet = false;
    const auto NegotiationDeadline = Clock::now() + 12s;
    while (Clock::now() < NegotiationDeadline)
    {
        Sender->Poll();
        Receiver->Poll();
        if (!Offer)
            Offer = Sender->LocalDescription();
        if (Offer && !RemoteOfferSet)
        {
            Receiver->SetRemote(*Offer);
            RemoteOfferSet = true;
        }
        if (Offer && !Answer)
            Answer = Receiver->LocalDescription();
        if (Answer)
        {
            Sender->SetRemote(*Answer);
            break;
        }
        std::this_thread::sleep_for(20ms);
    }
    if (!Offer || !Answer)
        throw std::runtime_error("local WebRTC offer/answer did not complete");

    const auto MediaDeadline = Clock::now() + 12s;
    while (Clock::now() < MediaDeadline &&
        (!Sender->Connected() || !Receiver->Connected() || !Receiver->DataReady() ||
            Receiver->ReadStats().Frames == 0))
    {
        Sender->Poll();
        Receiver->Poll();
        std::this_thread::sleep_for(20ms);
    }
    if (!Sender->Connected() || !Receiver->Connected() || !Receiver->DataReady() ||
        Receiver->ReadStats().Frames == 0)
    {
        std::cerr << "sender connected=" << Sender->Connected()
                  << " receiver connected=" << Receiver->Connected() << " data=" << Receiver->DataReady()
                  << " frames=" << Receiver->ReadStats().Frames << '\n';
        throw std::runtime_error("local WebRTC media or DataChannel did not become ready");
    }
    if (Receiver->Send({InputKind::Move, 1234, 2345}) != media::InputSendResult::Sent)
        throw std::runtime_error("input DataChannel send failed");
    const auto InputDeadline = Clock::now() + 2s;
    while (Clock::now() < InputDeadline && Inputs.load() == 0)
    {
        Sender->Poll();
        Receiver->Poll();
        std::this_thread::sleep_for(20ms);
    }
    if (!Inputs.load())
        throw std::runtime_error("input DataChannel delivery failed");
    const auto Stats = Receiver->ReadStats();
    std::cout << "GStreamer WebRTC loopback passed, frames=" << Stats.Frames << ", caps=" << Stats.Caps
              << '\n';
    return 0;
}
catch (const std::exception& Error)
{
    std::cerr << Error.what() << '\n';
    return 1;
}
