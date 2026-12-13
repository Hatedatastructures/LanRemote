#include "PairCodes.hpp"

#include <iostream>
#include <stdexcept>

using namespace std::chrono_literals;

void Check(bool Condition)
{
    if (!Condition)
        throw std::runtime_error("pair code index assertion failed");
}

int main()
try
{
    hub::PairCodeIndex Index;
    const auto Now = hub::PairCodeIndex::Clock::time_point{};
    const auto FirstExpiry = Now + 30s;
    const auto TryFirst = [] { return "00000042"; };
    Check(Index.Reserve("first", Now, FirstExpiry, TryFirst) == "00000042");

    unsigned Calls = 0;
    Check(Index.Reserve("second", Now, Now + 1min, [&] { return ++Calls == 1 ? "00000042" : "00000043"; }) ==
        "00000043");
    Check(Calls == 2 && Index.Find("00000042", Now) && *Index.Find("00000042", Now) == "first");
    Check(Index.Find("00000043", Now) && *Index.Find("00000043", Now) == "second");

    Index.Retire("00000042", FirstExpiry);
    Check(!Index.Find("00000042", Now));
    Calls = 0;
    Check(Index
            .Reserve("third", Now, Now + 1min,
                [&]
                {
                    ++Calls;
                    return TryFirst();
                })
            .empty());
    Check(Calls == 16);

    Check(!Index.Find("00000043", Now + 1min));
    Index.Prune(FirstExpiry);
    Check(Index.Reserve("third", FirstExpiry, FirstExpiry + 30s, TryFirst) == "00000042");
    Index.Retire("00000042", FirstExpiry);
    Check(Index.Find("00000042", FirstExpiry) && *Index.Find("00000042", FirstExpiry) == "third");
    return 0;
}
catch (const std::exception& Error)
{
    std::cerr << Error.what() << '\n';
    return 1;
}
