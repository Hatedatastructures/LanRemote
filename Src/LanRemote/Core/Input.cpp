#include <LanRemote/Core/Input.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>

namespace lr
{
    namespace
    {
        constexpr auto HoldThreshold = std::chrono::milliseconds{550};
    }

    auto Rect::Map(int Px, int Py) const
        -> std::optional<std::array<std::uint16_t, 2>>
    {
        auto Dx = std::int64_t{Px} - X;
        auto Dy = std::int64_t{Py} - Y;
        if (Dx < 0 || Dy < 0 || Dx >= Width || Dy >= Height)
        {
            return {};
        }
        const auto SpanX = std::max<std::int64_t>(1, Width - 1);
        const auto SpanY = std::max<std::int64_t>(1, Height - 1);
        return std::array{static_cast<std::uint16_t>((Dx * 65535 + SpanX / 2) / SpanX),
            static_cast<std::uint16_t>((Dy * 65535 + SpanY / 2) / SpanY)};
    }

    auto Rect::MapClamped(int Px, int Py) const
        -> std::optional<std::array<std::uint16_t, 2>>
    {
        if (Width <= 0 || Height <= 0)
        {
            return {};
        }
        return Map(static_cast<int>(std::clamp<std::int64_t>(Px, X, std::int64_t{X} + Width - 1)),
            static_cast<int>(std::clamp<std::int64_t>(Py, Y, std::int64_t{Y} + Height - 1)));
    }

    auto FitVideo(Rect Viewport, unsigned VideoWidth, unsigned VideoHeight)
        -> Rect
    {
        if (Viewport.Width <= 0 || Viewport.Height <= 0 || !VideoWidth || !VideoHeight)
        {
            return {};
        }
        auto Width = Viewport.Width;
        auto Height = Viewport.Height;
        if (std::int64_t{Width} * VideoHeight > std::int64_t{Height} * VideoWidth)
        {
            Width = static_cast<int>(std::int64_t{Height} * VideoWidth / VideoHeight);
        }
        else
        {
            Height = static_cast<int>(std::int64_t{Width} * VideoHeight / VideoWidth);
        }
        return {Viewport.X + (Viewport.Width - Width) / 2, Viewport.Y + (Viewport.Height - Height) / 2, Width,
            Height};
    }

    auto EncodeInput(Input Event)
        -> InputPacket
    {
        return {static_cast<std::uint8_t>(Event.Kind), static_cast<std::uint8_t>(Event.A >> 8),
            static_cast<std::uint8_t>(Event.A), static_cast<std::uint8_t>(Event.B >> 8),
            static_cast<std::uint8_t>(Event.B)};
    }

    auto DecodeInput(std::span<const std::uint8_t> Packet)
        -> std::optional<Input>
    {
        if (Packet.size() != InputPacket{}.size())
        {
            return {};
        }
        Input Event{static_cast<InputKind>(Packet[0]), static_cast<std::uint16_t>(Packet[1] << 8 | Packet[2]),
            static_cast<std::uint16_t>(Packet[3] << 8 | Packet[4])};
        switch (Event.Kind)
        {
        case InputKind::Move:
            return Event;
        case InputKind::RelativeMove:
        case InputKind::RawRelativeMove:
            if ((Event.A || Event.B) && std::abs(static_cast<std::int16_t>(Event.A)) <= 4096 &&
                std::abs(static_cast<std::int16_t>(Event.B)) <= 4096)
            {
                return Event;
            }
            break;
        case InputKind::Button:
            if (Event.A >= 1 && Event.A <= 5 && Event.B <= 1)
            {
                return Event;
            }
            break;
        case InputKind::Wheel:
            if (Event.A && Event.B <= 1)
            {
                return Event;
            }
            break;
        case InputKind::Key:
            if (Event.A >= 1 && Event.A < 128 && Event.B <= 3)
            {
                return Event;
            }
            break;
        case InputKind::Text:
            if (Event.A >= 32 && Event.A != 127 && !Event.B)
            {
                return Event;
            }
            break;
        case InputKind::Release:
            if (!Event.A && !Event.B)
            {
                return Event;
            }
            break;
        case InputKind::Gamepad:
            // A 高字节为控制器槽位（0..3），低字节为通道（0=按键掩码, 1..6=左右摇杆与扳机）。
            if ((Event.A >> 8) <= 3 && (Event.A & 0xFFu) <= 6)
            {
                return Event;
            }
            break;
        case InputKind::Touch:
            // A 高 4 位阶段 (1..4)，低 12 位 X (0..4095)；B 高 4 位触点槽位 (0..9)，低 12 位 Y (0..4095)。
            if ((Event.A >> 12) >= 1 && (Event.A >> 12) <= 4 && (Event.B >> 12) <= 9)
            {
                return Event;
            }
            break;
        case InputKind::Pen:
            if ((Event.A >> 12) >= 1 && (Event.A >> 12) <= 4 && (Event.B >> 12) <= 3)
            {
                return Event;
            }
            break;
        case InputKind::PenPressure:
            if (Event.A <= 1024 && (Event.B >> 8) <= 180 && (Event.B & 0xFFu) <= 180)
            {
                return Event;
            }
            break;
        case InputKind::CaptureCursor:
            if (Event.A <= 1 && !Event.B)
            {
                return Event;
            }
            break;
        case InputKind::DisplayTarget:
            if (!Event.B)
            {
                return Event;
            }
            break;
        }
        return {};
    }

    auto MergePointerMove(Input& Previous, Input Next)
        -> bool
    {
        if (Previous.Kind != Next.Kind)
        {
            return false;
        }
        if (Next.Kind == InputKind::Move)
        {
            Previous = Next;
            return true;
        }
        if (Next.Kind != InputKind::RelativeMove && Next.Kind != InputKind::RawRelativeMove)
        {
            return false;
        }
        const auto X = static_cast<int>(static_cast<std::int16_t>(Previous.A));
        const auto Y = static_cast<int>(static_cast<std::int16_t>(Previous.B));
        const auto NextX = static_cast<int>(static_cast<std::int16_t>(Next.A));
        const auto NextY = static_cast<int>(static_cast<std::int16_t>(Next.B));
        const int SumX = X + NextX;
        const int SumY = Y + NextY;
        const bool ExceedsMoveLimit = std::abs(SumX) > 4096 || std::abs(SumY) > 4096;
        if (Next.Kind == InputKind::RawRelativeMove)
        {
            // 原始相对位移不受屏幕边缘夹紧限制，允许反向合并，但避免合并成无效的零位移包。
            if (ExceedsMoveLimit || (SumX == 0 && SumY == 0))
            {
                return false;
            }
            Previous.A = static_cast<std::uint16_t>(static_cast<std::int16_t>(SumX));
            Previous.B = static_cast<std::uint16_t>(static_cast<std::int16_t>(SumY));
            return true;
        }
        // 接收端逐条限制位移到屏幕边缘，合并反向移动会改变结果。
        const bool ReversesDirection =
            std::int64_t{X} * NextX < 0 || std::int64_t{Y} * NextY < 0;
        if (ReversesDirection || ExceedsMoveLimit)
        {
            return false;
        }
        Previous.A = static_cast<std::uint16_t>(static_cast<std::int16_t>(SumX));
        Previous.B = static_cast<std::uint16_t>(static_cast<std::int16_t>(SumY));
        return true;
    }

    auto TouchGesture::Contains(unsigned Id) const
        -> bool
    {
        return std::ranges::any_of(Contacts_,
            [Id](const auto& Entry)
            {
                return Entry && Entry->Id == Id;
            });
    }

    auto TouchGesture::BeginContact(TouchSample Sample, bool Trackpad)
        -> TouchGesture::Events
    {
        Events Output;
        auto Free = std::ranges::find_if(Contacts_,
            [](const auto& Entry)
            {
                return !Entry;
            });
        if (Free == Contacts_.end())
        {
            return Output;
        }
        if (!Active())
        {
            TapDrag_ = Trackpad && LastTap_ && Sample.At - *LastTap_ <= std::chrono::milliseconds{320};
            LastTap_.reset();
        }
        *Free = Contact{Sample.Id, Sample.X, Sample.Y, Sample.X, Sample.Y, Sample.At};
        if (Contacts_[0] && Contacts_[1])
        {
            TwoFinger_ = true;
            if (Dragged_)
            {
                Output.Add({InputKind::Button, 1, 0});
                Dragged_ = false;
            }
        }
        return Output;
    }

    auto TouchGesture::MakeTrackpadMove(int DeltaX, int DeltaY, int Scale)
        -> std::optional<Input>
    {
        FractionalX_ += DeltaX * 96;
        FractionalY_ += DeltaY * 96;
        const auto X = std::clamp(FractionalX_ / Scale, -4096, 4096);
        const auto Y = std::clamp(FractionalY_ / Scale, -4096, 4096);
        FractionalX_ %= Scale;
        FractionalY_ %= Scale;
        if (X == 0 && Y == 0)
        {
            return {};
        }
        return Input{InputKind::RelativeMove, static_cast<std::uint16_t>(X), static_cast<std::uint16_t>(Y)};
    }

    auto TouchGesture::Update(TouchSample Sample, Rect Video, unsigned Dpi, bool Trackpad)
        -> TouchGesture::Events
    {
        Events Output;
        if (Video.Width <= 0 || Video.Height <= 0 || !Dpi)
        {
            return Output;
        }
        const auto Absolute = [&](int X, int Y)
        {
            const auto Point = Video.MapClamped(X, Y);
            Output.Add({InputKind::Move, (*Point)[0], (*Point)[1]});
        };
        if (Sample.Phase == TouchPhase::Down)
        {
            if (Contains(Sample.Id) || !Video.Map(Sample.X, Sample.Y))
            {
                return Output;
            }
            return BeginContact(Sample, Trackpad);
        }
        auto Match = std::ranges::find_if(Contacts_,
            [Id = Sample.Id](const auto& Entry)
            {
                return Entry && Entry->Id == Id;
            });
        if (Match == Contacts_.end())
        {
            return Output;
        }
        auto& Finger = **Match;
        const auto Dx = std::clamp(Sample.X - Finger.X, -4096, 4096);
        const auto Dy = std::clamp(Sample.Y - Finger.Y, -4096, 4096);
        const int Slop = std::max(1, 6 * static_cast<int>(Dpi) / 96);
        const bool WasMoving = Moved_;
        Moved_ = WasMoving || std::abs(Sample.X - Finger.StartX) >= Slop ||
                 std::abs(Sample.Y - Finger.StartY) >= Slop;
        if (TwoFinger_)
        {
            if (Contacts_[0] && Contacts_[1])
            {
                ScrollRemainder_ += Dy;
                const int Threshold = std::max(1, 64 * static_cast<int>(Dpi) / 96);
                const int Steps = std::clamp(ScrollRemainder_ / Threshold, -20, 20);
                if (Steps)
                {
                    ScrollRemainder_ %= Threshold;
                    Moved_ = true;
                    if (!Trackpad)
                    {
                        Absolute(Sample.X, Sample.Y);
                    }
                    Output.Add({InputKind::Wheel, static_cast<std::uint16_t>(Steps * 120), 0});
                }
            }
            if (Sample.Phase == TouchPhase::Up && Sample.At - Finger.At >= HoldThreshold)
            {
                Moved_ = true;
            }
        }
        else if (Moved_)
        {
            if (Trackpad)
            {
                if (TapDrag_ && !Dragged_)
                {
                    Output.Add({InputKind::Button, 1, 1});
                    Dragged_ = true;
                }
                auto DeltaX = Dx;
                auto DeltaY = Dy;
                if (!WasMoving)
                {
                    DeltaX = std::clamp(Sample.X - Finger.StartX, -4096, 4096);
                    DeltaY = std::clamp(Sample.Y - Finger.StartY, -4096, 4096);
                }
                if (const auto Move = MakeTrackpadMove(DeltaX, DeltaY, static_cast<int>(Dpi)))
                {
                    Output.Add(*Move);
                }
            }
            else
            {
                if (!Dragged_)
                {
                    Absolute(Finger.StartX, Finger.StartY);
                    Output.Add({InputKind::Button, 1, 1});
                    Dragged_ = true;
                }
                Absolute(Sample.X, Sample.Y);
            }
        }
        Finger.X = Sample.X;
        Finger.Y = Sample.Y;
        if (Sample.Phase != TouchPhase::Up)
        {
            return Output;
        }
        const auto Began = Finger.At;
        Match->reset();
        if (Active())
        {
            return Output;
        }
        const bool Tap = !Dragged_ && !Moved_ && !TwoFinger_ && Sample.At - Began < HoldThreshold;
        if (Dragged_)
        {
            Output.Add({InputKind::Button, 1, 0});
        }
        else if (!Moved_)
        {
            if (!Trackpad)
            {
                Absolute(Sample.X, Sample.Y);
            }
            const bool RightClick = TwoFinger_ || Sample.At - Began >= HoldThreshold;
            std::uint16_t Button = 1;
            if (RightClick)
            {
                Button = 2;
            }
            Output.Add({InputKind::Button, Button, 1});
            Output.Add({InputKind::Button, Button, 0});
        }
        Reset();
        if (Trackpad && Tap)
        {
            LastTap_ = Sample.At;
        }
        return Output;
    }

} // namespace lr
