#pragma once

#include "Config.hpp"

#include <boost/asio/io_context.hpp>
#include <memory>

namespace hub
{

    class Server
    {
    public:
        Server(boost::asio::io_context& Io, Config Settings);
        ~Server();
        void Start();
        void Stop();

    private:
        struct State;
        std::unique_ptr<State> Implementation;
    };

} // namespace hub
