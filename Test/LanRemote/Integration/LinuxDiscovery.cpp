#include "LanDiscovery.hpp"

#include <glib.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

int main(int Count, char** Args)
{
    using namespace std::chrono_literals;
    try
    {
        if (Count != 3)
            throw std::runtime_error("expected an isolated fixture and its private IPv4 address");
        const auto Directory = std::filesystem::canonical(Args[1]);
        const auto Expected = lr::IPv4::Parse(Args[2]);
        if (!Expected || !Expected->IsLocalRange())
            throw std::runtime_error("expected a private IPv4 address");
        lanremote::LanDiscovery Discovery([] {});
        bool Observed = false;
        const auto Deadline = lr::Clock::now() + 20s;
        while (lr::Clock::now() < Deadline)
        {
            while (g_main_context_iteration(nullptr, FALSE))
            {
            }
            const auto Devices = Discovery.Devices();
            const auto Found = std::ranges::find_if(Devices,
                [&](const auto& Device)
                {
                    return Device.Address.Ip == *Expected && Device.Address.Port == lr::ControlPort &&
                        Device.Name == "LanRemote discovery fixture" && Device.System == "Windows 11";
                });
            if (Found != Devices.end() && !Observed)
            {
                Observed = true;
                std::ofstream(Directory / "found") << "matched the advertised LAN address and metadata";
                std::cout << "Found the advertised local service and bounded TXT metadata\n" << std::flush;
            }
            if (Found == Devices.end() && Observed)
            {
                std::cout << "Removed the device after the publisher left\n";
                return 0;
            }
            std::this_thread::sleep_for(25ms);
        }
        throw std::runtime_error(
            Observed ? "the removed service is still visible" : "the fixture was not discovered");
    }
    catch (const std::exception& Error)
    {
        std::cerr << Error.what() << '\n';
        return 1;
    }
}
