"""Black-box account and approved support routes, with disposable state and real TLS identities."""
from contextlib import ExitStack, closing, contextmanager
import hashlib
import hmac
import base64
import os
from pathlib import Path
import secrets
import socket
import sqlite3
import ssl
import subprocess
import sys
import tempfile
import time

from TestProtocol import Exact, Identity, Read, Send

V2 = 'lanremote-hub/2'
V1 = 'lanremote-hub/1'


def PortFor(Kind=socket.SOCK_STREAM):
    with socket.socket(type=Kind) as Port:
        Port.bind(('127.0.0.1', 0))
        return Port.getsockname()[1]


@contextmanager
def Process(Args, Root, Label):
    with (Root / (Label + '.log')).open('ab') as Log:
        Child = subprocess.Popen([str(A) for A in Args], cwd=Root, stdout=Log, stderr=Log)
        try:
            yield Child
        finally:
            if Child.poll() is None:
                Child.terminate()
            try:
                Child.wait(5)
            except subprocess.TimeoutExpired:
                Child.kill()
                Child.wait(5)


def WaitPort(Port, Child):
    for _ in range(120):
        if Child.poll() is not None:
            raise RuntimeError('fixture exited during startup')
        try:
            with socket.create_connection(('127.0.0.1', Port), .2):
                return
        except OSError:
            time.sleep(.05)
    raise RuntimeError('fixture did not listen')


class Fixture:
    def __init__(Self, Root, Program, Openssl):
        Self.Root, Self.Program = Root, Program
        Self.Config = Root / 'hub.conf'
        Self.Secret = secrets.token_hex(32)
        Self.Port, Self.Backend = PortFor(), PortFor()
        while Self.Backend == Self.Port:
            Self.Backend = PortFor()
        (Root / 'request.cnf').write_text('[req]\ndistinguished_name=subject\n[subject]\nCN=LanRemote Test\n')
        Self.Fp = {N: Identity(Root, N, Openssl) for N in ('server', 'host', 'caller', 'other', 'legacy')}
        (Root / 'devices').write_text(Self.Fp['legacy'] + '\n')
        (Root / 'secret').write_text(Self.Secret)
        Self.Contexts = {}

    def Admin(Self, Action, Name=None, Password=None):
        Args = [Self.Program, '--config', Self.Config, '--admin', Action] + ([Name] if Name else [])
        Result = subprocess.run(Args, input=Password, capture_output=True, encoding="utf-8")
        if Result.returncode:
            raise RuntimeError(Result.stderr.strip())
        return Result.stdout.strip()

    @contextmanager
    def Run(Self, Policy='invite', Rate=150, Slots=6, OfferTtl=600, TicketTtl=8, V2=True, Enrollment=False,
            TurnUdpPort=None):
        Text = (f'listen_address=127.0.0.1\nlisten_port={Self.Port}\nturn_tcp_port={Self.Backend}\n'
                f'cert=server.pem\nkey=server.key\ndevices=devices\nturn_secret_file=secret\nticket_ttl_seconds={TicketTtl}\n')
        if V2:
            Text += (f'account_db=accounts.sqlite\nguest_admission={Policy}\nturn_admission_file=turn.allow\n'
                     f'attempts_per_ip_minute={Rate}\nguest_connections_per_ip={Slots}\n'
                     f'max_guest_connections={Slots + 1}\noffer_ttl_seconds={OfferTtl}\n')
        if Enrollment:
            Text += 'device_enrollment=on\n'
        if TurnUdpPort is not None:
            Text += f'turn_udp_port={TurnUdpPort}\n'
        Self.Config.write_text(Text)
        with Process([Self.Program, '--config', Self.Config], Self.Root, 'hub') as Child, ExitStack() as Streams:
            Self.Streams = Streams
            WaitPort(Self.Port, Child)
            yield
            assert Child.poll() is None, 'Hub terminated unexpectedly'

    def Connect(Self, Who, Alpn=V2):
        Key = Who, Alpn
        if Key not in Self.Contexts:
            Ctx = ssl.create_default_context(cafile=str(Self.Root / 'server.pem'))
            Ctx.set_alpn_protocols([Alpn])
            if Who:
                Ctx.load_cert_chain(Self.Root / (Who + '.pem'), Self.Root / (Who + '.key'))
            Self.Contexts[Key] = Ctx
        Raw = Self.Streams.enter_context(socket.create_connection(('127.0.0.1', Self.Port), 5))
        Sock = Self.Streams.enter_context(Self.Contexts[Key].wrap_socket(Raw, server_hostname='server'))
        assert Sock.selected_alpn_protocol() == Alpn
        assert hashlib.sha256(Sock.getpeercert(True)).hexdigest() == Self.Fp['server']
        return Sock

    def Start(Self, Who, Command, Alpn=V2):
        Sock = Self.Connect(Who, Alpn)
        Send(Sock, Command)
        return Sock

    def One(Self, Who, Command, Alpn=V2):
        with Self.Start(Who, Command, Alpn) as S:
            return Read(S)

    def Directory(Self, Who, Access):
        with Self.Start(Who, 'DIR ' + Access) as Sock:
            Rows = {}
            while True:
                Frame = Read(Sock)
                if Frame == 'END':
                    return Rows
                Method, Cert, Label, Status = Frame.split()
                assert Method == 'DEVICE' and Status in ('online', 'offline') and Cert not in Rows
                Rows[Cert] = (bytes.fromhex(Label).decode(), Status)

    def Offer(Self, Admission):
        Listener = Self.Start('host', 'RECEIVE ' + Admission)
        Command, Secret, Ttl = Read(Listener).split()
        assert Command == 'OFFER' and len(bytes.fromhex(Secret)) == 32 and 0 < int(Ttl) <= 600
        return Listener, Secret

    def Request(Self, Listener, Command, Purpose):
        Dial = Self.Start('caller', Command)
        Op, Ticket, Caller, Mode = Read(Listener).split()
        assert Op == 'IN' and Mode == Purpose and Caller == Self.Fp['caller'] and len(bytes.fromhex(Ticket)) == 32
        return Dial, Ticket

    def Approve(Self, Listener, Dial, Ticket):
        Send(Listener, 'APPROVE ' + Ticket)
        assert Read(Listener) == 'APPROVED ' + Ticket
        Join = Self.Start('host', 'JOIN ' + Ticket)
        assert Read(Join) == 'OK ' + Ticket + ' ' + Self.Fp['caller']
        assert Read(Dial) == 'OK ' + Ticket + ' ' + Self.Fp['host']
        return Join

    def Credentials(Self, Who, Ticket):
        Cmd, User, Password = Self.One(Who, 'CREDS ' + Ticket).split()
        Expiry, Principal = User.split(':')
        assert Cmd == 'TURN' and time.time() < int(Expiry) <= time.time() + 120
        assert len(bytes.fromhex(Principal)) == 32 and Principal not in Self.Fp.values()
        Expected = base64.b64encode(hmac.digest(Self.Secret.encode(), User.encode(), 'sha1')).decode()
        assert hmac.compare_digest(Password, Expected)
        return User, Password

    def EventuallyDenied(Self, Who, Command):
        for _ in range(20):
            if Self.One(Who, Command) == 'ERR denied':
                return
            time.sleep(.05)
        raise AssertionError('authorization survived closure')


def Auth(Reply):
    Kind, Access, Refresh, AccessTtl, RefreshTtl = Reply.split()
    assert Kind == 'AUTH' and len(bytes.fromhex(Access)) == len(bytes.fromhex(Refresh)) == 32
    assert Access != Refresh and int(AccessTtl) == 3600 and int(RefreshTtl) == 2592000
    return Access, Refresh


def Accounts(F):
    Password = 'disposable-password-设备'.encode().hex()
    Login = 'LOGIN first ' + Password
    Label = '工作室'.encode().hex()
    with F.Run():
        Code = F.Admin('invite-account')
        assert F.One('host', 'RECEIVE ' + Code) == 'ERR denied'
        A, R = Auth(F.One('host', f'REGISTER {Code} first {Password}'))
        assert F.One('host', f'REGISTER {Code} other {Password}') == 'ERR denied'
        assert F.One('caller', f'DIR {A}') == F.One('caller', f'REFRESH {R}') == 'ERR denied'
        assert F.One('host', f'BIND {A} {Label}') == 'OK'
        assert F.One('host', f'BIND {A} 00') == 'ERR protocol'
        assert F.One('host', f'BIND {A} 41') == 'OK'
        assert F.Directory('host', A) == {F.Fp['host']: ('A', 'offline')}
        assert F.One('host', f'BIND {A} {Label}') == 'OK'
        NewA, R = Auth(F.One('host', 'REFRESH ' + R))
        assert F.One('host', f'DIR {A}') == 'ERR denied'
        A = NewA
        OldRefresh = R
        A, R = Auth(F.One('host', 'REFRESH ' + R))
        assert F.One('host', 'REFRESH ' + OldRefresh) == 'ERR denied'
        Previous = R
        A, R = Auth(F.One('host', 'REFRESH-RETRY ' + Previous))
        assert F.One('host', 'REFRESH ' + Previous) == 'ERR denied'
        assert F.One('caller', 'REFRESH-RETRY ' + Previous) == 'ERR denied'
        Retry = F.One('host', 'REFRESH-RETRY ' + Previous).split()
        assert Retry[:3] == ['AUTH', A, R]
        assert 0 < int(Retry[3]) <= 3600 and 0 < int(Retry[4]) <= 2592000
        with closing(sqlite3.connect(F.Root / 'accounts.sqlite')) as Db:
            Salt, Digest = Db.execute('SELECT salt,digest FROM accounts').fetchone()
            Stored = Db.execute('SELECT access,refresh FROM sessions').fetchone()
            PreviousHash, = Db.execute('SELECT previous FROM session_refresh_retry').fetchone()
            assert len(bytes.fromhex(Salt)) == 16 and len(bytes.fromhex(Digest)) == 32
            assert Stored == tuple(hashlib.sha256(T.encode()).hexdigest() for T in (A, R))
            assert PreviousHash == hashlib.sha256(Previous.encode()).hexdigest()
    with F.Run():
        assert F.Directory('host', A) == {F.Fp['host']: ('工作室', 'offline')}
        assert F.One('host', 'REFRESH-RETRY ' + Previous).split()[:3] == ['AUTH', A, R]
        A, R = Auth(F.One('host', 'REFRESH ' + R))
        assert F.One('host', 'REFRESH-RETRY ' + Previous) == 'ERR denied'
        B, _ = Auth(F.One('caller', Login))
        assert F.One('caller', 'LISTEN ' + B) == 'ERR denied'
        assert F.One('caller', f'BIND {B} 42') == 'OK'
        Listener = F.Start('host', 'LISTEN ' + A)
        assert Read(Listener) == 'READY'
        assert F.Directory('caller', B)[F.Fp['host']] == ('工作室', 'online')
        F.Admin('create-user', 'second', bytes.fromhex(Password).decode() + '\n')
        C, _ = Auth(F.One('other', 'LOGIN second ' + Password))
        assert F.Directory('other', C) == {}
        assert F.One('other', 'BIND ' + C + ' 43') == 'OK'
        assert F.One('other', 'DIAL ' + C + ' ' + F.Fp['host']) == 'ERR denied'
        assert F.One('other', 'UNBIND ' + C + ' ' + F.Fp['host']) == 'ERR denied'
        Foreign, _ = Auth(F.One('host', 'LOGIN second ' + Password))
        assert F.One('host', 'BIND ' + Foreign + ' 44') == 'ERR denied'
        Dial, Ticket = F.Request(Listener, 'DIAL ' + B + ' ' + F.Fp['host'], 'account')
        assert F.One('host', 'JOIN ' + Ticket) == 'ERR denied'
        Join = F.Approve(Listener, Dial, Ticket)
        Dial.sendall(b'account'); assert Exact(Join, 7) == b'account'
        assert F.One('host', 'UNBIND ' + A + ' ' + F.Fp['caller']) == 'OK'
        assert F.One('caller', 'DIR ' + B) == F.One('host', 'CREDS ' + Ticket) == 'ERR denied'
        assert F.Fp['caller'] not in F.Directory('host', A)
        assert F.One('host', 'LOGOUT ' + A) == 'OK'
        assert F.One('host', 'REFRESH ' + R) == 'ERR denied'
        A, R = Auth(F.One('host', Login))
        F.Admin('reset-password', 'first', 'a-second-test-password\n')
        assert F.One('host', Login) == F.One('host', 'REFRESH ' + R) == 'ERR denied'
        Auth(F.One('host', 'LOGIN first ' + b'a-second-test-password'.hex()))
    print('PASS registration, Argon2id, certificate-bound rotation, restart, owned directory/presence, bind conflict, same-account routing, remove/logout/reset')


def Support(F):
    with F.Run():
        assert F.One('host', 'RECEIVE -') == 'ERR denied'
        Code = F.Admin('invite-guest')
        assert F.One('other', 'REGISTER ' + Code + ' other ' + b'test-password-123'.hex()) == 'ERR denied'
        Listener, Offer = F.Offer(Code)
        assert F.One('other', 'RECEIVE ' + Code) == 'ERR denied'
        assert F.One('caller', 'CREDS', V1) == F.One('host', 'LISTEN', V1) == 'ERR denied'
        assert F.One('legacy', 'CREDS', V1).startswith('TURN ')
        assert F.One('host', 'CREDS') == 'ERR protocol'
        try:
            F.One(None, 'REQUEST ' + Offer)
        except (ssl.SSLError, EOFError, ConnectionError):
            pass
        else:
            raise AssertionError('v2 accepted TLS without certificate')
        Dial, First = F.Request(Listener, 'REQUEST ' + Offer, 'support')
        assert F.One('caller', 'CREDS ' + First) == F.One('host', 'JOIN ' + First) == 'ERR denied'
        Send(Listener, 'SKIP ' + First)
        assert Read(Listener) == 'SKIPPED ' + First and Read(Dial) == 'ERR denied'
        Dial, Ticket = F.Request(Listener, 'REQUEST ' + Offer, 'support')
        Other, _ = F.Offer(F.Admin('invite-guest'))
        Send(Other, 'APPROVE ' + Ticket)
        assert Read(Other) == 'ERR denied'
        Other.close()
        assert F.One('legacy', 'JOIN ' + Ticket, V1) == 'ERR denied'
        Send(Listener, 'APPROVE ' + Ticket)
        assert Read(Listener) == 'APPROVED ' + Ticket
        assert F.One('caller', 'REQUEST ' + Offer) == 'ERR denied'
        assert F.One('caller', 'JOIN ' + Ticket) == F.One('other', 'JOIN ' + Ticket) == 'ERR denied'
        assert F.One('host', 'CREDS ' + Ticket) == 'ERR denied'
        Join = F.Start('host', 'JOIN ' + Ticket)
        assert Read(Join) == 'OK ' + Ticket + ' ' + F.Fp['caller']
        assert Read(Dial) == 'OK ' + Ticket + ' ' + F.Fp['host']
        assert F.One('host', 'JOIN ' + Ticket) == F.One('other', 'CREDS ' + Ticket) == 'ERR denied'
        Data = os.urandom(65621)
        Dial.sendall(Data); assert Exact(Join, len(Data)) == Data
        Join.sendall(Data[::-1]); assert Exact(Dial, len(Data)) == Data[::-1]
        C, _ = F.Credentials('caller', Ticket)
        H, _ = F.Credentials('host', Ticket)
        assert C.split(':')[1] != H.split(':')[1]
        assert set((F.Root / 'turn.allow').read_text().splitlines()) == {F.Fp['legacy'], C.split(':')[1], H.split(':')[1]}
        assert (F.Root / 'devices').read_text().splitlines() == [F.Fp['legacy']]
        Listener.close()
        F.EventuallyDenied('caller', 'CREDS ' + Ticket)
        for _ in range(40):
            if (F.Root / 'turn.allow').read_text().splitlines() == [F.Fp['legacy']]:
                break
            time.sleep(.05)
        else:
            raise AssertionError('TURN projection retained a closed route')
        assert F.One('host', 'JOIN ' + Ticket) == 'ERR denied'
    with F.Run(Policy='off'):
        assert F.One('host', 'RECEIVE -') == 'ERR denied'
        assert F.One('host', 'RECEIVE ' + F.Admin('invite-guest')) == 'ERR denied'
    with F.Run(Policy='open', Rate=100, Slots=2, OfferTtl=4, TicketTtl=1):
        Listener, Offer = F.Offer('-')
        Dial, Ticket = F.Request(Listener, 'REQUEST ' + Offer, 'support')
        assert F.One('other', 'RECEIVE -') == 'ERR quota'
        assert Read(Dial) == 'ERR timeout'
        Send(Listener, 'APPROVE ' + Ticket); assert Read(Listener) == 'ERR denied'
        assert Read(Listener) == 'ERR offline'
        assert F.One('caller', 'REQUEST ' + Offer) == 'ERR denied'
    with F.Run(Policy='open', Rate=2):
        for Who in ('host', 'caller'):
            assert F.One(Who, 'REQUEST ' + '0' * 64) == 'ERR denied'
        assert F.One('other', 'RECEIVE -') == 'ERR quota'
    with F.Run(V2=False):
        assert F.One('legacy', 'CREDS', V1).startswith('TURN ')
        try:
            F.Connect('host')
        except (ssl.SSLError, EOFError, ConnectionError):
            pass
        else:
            raise AssertionError('v2 negotiated on legacy configuration')
    print('PASS guest policy, live listener consent, one-use ticket, namespaces, duplex bytes, scoped TURN, expiry, disconnect, quotas')


if __name__ == '__main__':
    Program, Openssl, Build, *Turn = sys.argv[1:]
    with tempfile.TemporaryDirectory(dir=Build, prefix='hub-v2-') as Tmp:
        CurrentFixture = Fixture(Path(Tmp).resolve(), str(Path(Program).resolve()), Openssl)
        if Turn:
            from test_turn_wire import verify
            verify(CurrentFixture, *Turn)
        else:
            Accounts(CurrentFixture)
            Support(CurrentFixture)
