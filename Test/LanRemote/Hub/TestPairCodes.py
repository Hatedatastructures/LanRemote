"""Exercise short lookup codes over the existing certificate-authenticated relay protocol."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import re
import secrets
import ssl
import subprocess
import sys
import tempfile
import time

from TestProtocol import Exact, Identity, Read, Send
from TestV2 import Fixture, V1


def Offer(F, Ttl=30, Who='host'):
    Token = secrets.token_hex(32)
    Reply = F.One(Who, f'PAIR-OFFER {Token} {Ttl}', V1)
    Match = re.fullmatch(r'PAIR-CODE ([0-9]{8}) ' + str(Ttl), Reply)
    assert Match, Reply
    return Match[1], Token


def Pending(F, Listener, Code):
    Dial = F.Start('caller', f'PAIR-REDEEM {Code}', V1)
    Op, Ticket, Caller, Mode = Read(Listener).split()
    assert (Op, Caller, Mode) == ('IN', F.Fp['caller'], 'pair-code')
    assert len(bytes.fromhex(Ticket)) == 32
    return Dial, Ticket


def Routes(F):
    (F.Root / 'devices').write_text('\n'.join(F.Fp[N] for N in ('host', 'caller', 'legacy')) + '\n')
    with F.Run(Policy='open'):
        Token = secrets.token_hex(32)
        assert F.One('host', f'PAIR-OFFER {Token} 30', V1) == 'ERR offline'
        Listener = F.Start('host', 'LISTEN', V1)
        assert Read(Listener) == 'READY'
        for Ttl in ('0', '121', '9999999999', '+30'):
            assert F.One('host', f'PAIR-OFFER {Token} {Ttl}', V1) == 'ERR protocol'
        Code, Token = Offer(F)
        assert F.One('host', f'PAIR-OFFER {secrets.token_hex(32)} 30', V1) == 'ERR busy'
        assert F.One('other', f'PAIR-REDEEM {Code}', V1) == 'ERR denied'
        assert F.One('host', f'PAIR-REDEEM {Code}', V1) == 'ERR denied'
        assert F.One('caller', f'PAIR-REDEEM {Code}') == 'ERR protocol'
        assert F.One('legacy', f'PAIR-CANCEL {Token}', V1) == 'OK'
        assert F.One('host', f'PAIR-CANCEL {secrets.token_hex(32)}', V1) == 'OK'
        assert F.One('legacy', f'DIAL {F.Fp["host"]} pair-code', V1) == 'ERR protocol'
        try:
            F.One(None, f'PAIR-REDEEM {Code}', V1)
        except (ssl.SSLError, EOFError, ConnectionError):
            pass
        else:
            raise AssertionError('short-code lookup accepted a connection without a client certificate')

        Dial, Ticket = Pending(F, Listener, Code)
        assert F.One('caller', f'PAIR-REDEEM {Code}', V1) == 'ERR denied'
        assert F.One('legacy', f'PAIR-REDEEM {Code}', V1) == 'ERR denied'
        for Who in ('caller', 'legacy'):
            assert F.One(Who, f'JOIN {Ticket}', V1) == 'ERR denied'
        with F.Start('host', f'JOIN {Ticket}', V1) as Joined, Dial:
            assert Read(Joined) == 'OK'
            assert Read(Dial) == f'OK {F.Fp["host"]} {Token}'
            Dial.sendall(b'pairing handshake')
            assert Exact(Joined, 17) == b'pairing handshake'
        assert F.One('host', f'JOIN {Ticket}', V1) == 'ERR denied'
        assert F.One('caller', f'PAIR-REDEEM {Code}', V1) == 'ERR denied'

        Code, Token = Offer(F)
        Dial, Ticket = Pending(F, Listener, Code)
        assert F.One('host', f'PAIR-CANCEL {Token}', V1) == 'OK'
        with Dial:
            assert Read(Dial) == 'ERR denied'
        assert F.One('host', f'PAIR-CANCEL {Token}', V1) == 'OK'
        assert F.One('host', f'JOIN {Ticket}', V1) == 'ERR denied'

        Cancelled, Token = Offer(F)
        assert F.One('host', f'PAIR-CANCEL {Token}', V1) == 'OK'
        assert F.One('legacy', f'PAIR-REDEEM {Cancelled}', V1) == 'ERR denied'
        Expired, _ = Offer(F, 1)
        time.sleep(1.1)
        assert F.One('legacy', f'PAIR-REDEEM {Expired}', V1) == 'ERR denied'

        Code, _ = Offer(F)
        Listener.close()
        # Establish a new listener only after the old one, and its code, are gone.
        for _ in range(20):
            with F.Start('host', 'LISTEN', V1) as Replacement:
                if Read(Replacement) == 'READY':
                    assert F.One('legacy', f'PAIR-REDEEM {Code}', V1) == 'ERR denied'
                    break
            time.sleep(.05)
        else:
            raise AssertionError('relay retained the disconnected listener')

    with F.Run(V2=False, TicketTtl=8):
        Listener = F.Start('host', 'LISTEN', V1)
        assert Read(Listener) == 'READY'
        Code, _ = Offer(F, 2)
        Dial, Ticket = Pending(F, Listener, Code)
        with Dial:
            assert Read(Dial) == 'ERR timeout'
        assert F.One('host', f'JOIN {Ticket}', V1) == 'ERR denied'

    with F.Run(V2=False):
        assert F.One('legacy', f'PAIR-REDEEM {Code}', V1) == 'ERR denied'
        Listener = F.Start('host', 'LISTEN', V1)
        assert Read(Listener) == 'READY'
        Code, Token = Offer(F)
        with F.Connect('caller', V1) as Caller, F.Connect('legacy', V1) as Other, ThreadPoolExecutor(max_workers=2) as Pool:
            for Attempt in [Pool.submit(Send, Dial, f'PAIR-REDEEM {Code}') for Dial in (Caller, Other)]:
                Attempt.result()
            Op, Ticket, Peer, Mode = Read(Listener).split()
            assert (Op, Mode) == ('IN', 'pair-code') and Peer in (F.Fp['caller'], F.Fp['legacy'])
            Dial, Rejected = (Caller, Other) if Peer == F.Fp['caller'] else (Other, Caller)
            assert Read(Rejected) == 'ERR denied'

            # Two target connections racing for the winning ticket get one tunnel.
            def Join():
                with F.Start('host', f'JOIN {Ticket}', V1) as Joined:
                    Reply = Read(Joined)
                    if Reply == 'OK':
                        assert Exact(Joined, 1) == b'X'
                    return Reply

            Attempts = [Pool.submit(Join) for _ in range(2)]
            assert Read(Dial) == f'OK {F.Fp["host"]} {Token}'
            Dial.sendall(b'X')
            assert sorted(Attempt.result() for Attempt in Attempts) == ['ERR denied', 'OK']


def Quotas(F, Openssl):
    F.Fp['extra'] = Identity(F.Root, 'extra', Openssl)
    (F.Root / 'devices').write_text('\n'.join(F.Fp[N] for N in ('host', 'caller', 'other', 'legacy', 'extra')) + '\n')
    with F.Run(V2=False):
        for _ in range(5):
            assert F.One('caller', 'PAIR-REDEEM 1234567a', V1) == 'ERR protocol'
        assert F.One('caller', 'PAIR-REDEEM 00000000', V1) == 'ERR quota'
        for Who in ('host', 'other', 'legacy'):
            for _ in range(5):
                assert F.One(Who, 'PAIR-REDEEM 00000000', V1) == 'ERR denied'
        assert F.One('extra', 'PAIR-REDEEM 00000000', V1) == 'ERR quota'
        # Publishing and cancelling remain available after the lookup limit fires.
        Listener = F.Start('host', 'LISTEN', V1)
        assert Read(Listener) == 'READY'
        for _ in range(8):
            _, Token = Offer(F)
            assert F.One('host', f'PAIR-CANCEL {Token}', V1) == 'OK'
        assert F.One('host', f'PAIR-OFFER {secrets.token_hex(32)} 30', V1) == 'ERR quota'


if __name__ == '__main__':
    Program, Openssl, *Native = sys.argv[1:]
    with tempfile.TemporaryDirectory(prefix='lanremote-pair-codes-') as Temp:
        Current = Fixture(Path(Temp), str(Path(Program).resolve()), Openssl)
        Routes(Current)
        if Native:
            with Current.Run(V2=False):
                subprocess.run([str(Path(Native[0]).resolve()), '--hub-pair-code', Temp, str(Current.Port)],
                               check=True, timeout=45)
        Quotas(Current, Openssl)
    print('PASS pairing code scope, certificate admission, one-use lookup, peer-bound join, cancellation, expiry and quotas')
