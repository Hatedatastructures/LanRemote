"""Exercise the public service binary on isolated loopback ports using disposable identities."""
import base64
from contextlib import closing
import hashlib
import hmac
from itertools import product
import os
from pathlib import Path
import secrets
import socket
import sqlite3
import ssl
import struct
import subprocess
import sys
import tempfile
import time


def Identity(Root, Name, Openssl):
    Cert, Key = Root / (Name + '.pem'), Root / (Name + '.key')
    subprocess.run([Openssl, 'req', '-config', Root / 'request.cnf', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256', '-nodes',
                    '-sha256', '-days', '1', '-subj', '/CN=' + Name, '-keyout', Key, '-out', Cert],
                   check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return hashlib.sha256(ssl.PEM_cert_to_DER_cert(Cert.read_text())).hexdigest()


def Send(Sock, Text):
    Data = Text.encode('ascii')
    Sock.sendall(struct.pack('!H', len(Data)) + Data)


def Exact(Sock, Count, MaxRead=None):
    Result = bytearray()
    Limit = MaxRead or Count
    while len(Result) < Count:
        Part = Sock.recv(min(Limit, Count - len(Result)))
        if not Part:
            raise EOFError('short hub response')
        Result.extend(Part)
    return bytes(Result)


def Read(Sock, MaxRead=None):
    Size, = struct.unpack('!H', Exact(Sock, 2, MaxRead))
    if not 0 < Size <= 384:
        raise ValueError('invalid hub frame size')
    return Exact(Sock, Size, MaxRead).decode('ascii')

def VerifyWorkspace(Connect, Program, Config, Alice, Bob):
    def Call(Who, Command, Alpn='lanremote-hub/2'):
        with Connect(Who, Alpn) as Sock:
            Send(Sock, Command)
            return Read(Sock)

    def Invite(Kind):
        return subprocess.check_output([Program, '--config', str(Config), '--admin', 'invite-' + Kind],
                                       text=True).strip()

    Password = secrets.token_hex(16).encode().hex()
    Registration = Invite('account')
    Auth, A, Refresh, *_ = Call('alice', f'REGISTER {Registration} family {Password}').split()
    assert Auth == 'AUTH'
    assert Call('stranger', f'REGISTER {Registration} other {Password}') == 'ERR denied'
    assert Call('bob', f'REFRESH {Refresh}') == 'ERR denied'
    assert Call('bob', 'LOGIN family ' + ('x' * 12).encode().hex()) == 'ERR denied'
    assert Call('alice', f'BIND {A} 486f7374') == 'OK'
    _, B, *_ = Call('bob', f'LOGIN family {Password}').split()
    assert Call('bob', f'BIND {B} 566965776572') == 'OK'
    with Connect('alice', 'lanremote-hub/2') as Host:
        Send(Host, f'LISTEN {A}'); assert Read(Host) == 'READY'
        assert Call('stranger', f'DIR {B}') == 'ERR denied'
        with Connect('bob', 'lanremote-hub/2') as Directory:
            Send(Directory, f'DIR {B}')
            Rows = {Read(Directory), Read(Directory)}
            assert Read(Directory) == 'END'
            assert f'DEVICE {Alice} 486f7374 online' in Rows
            assert f'DEVICE {Bob} 566965776572 offline' in Rows
        with Connect('bob', 'lanremote-hub/2') as Dial:
            Send(Dial, f'DIAL {B} {Alice}')
            Cmd, Ticket, Peer, Purpose = Read(Host).split()
            assert (Cmd, Peer, Purpose) == ('IN', Bob, 'account')
            assert Call('alice', f'JOIN {Ticket}') == 'ERR denied'
            Send(Host, f'APPROVE {Ticket}'); assert Read(Host) == f'APPROVED {Ticket}'
            with Connect('alice', 'lanremote-hub/2') as Joined:
                Send(Joined, f'JOIN {Ticket}')
                assert Read(Dial) == f'OK {Ticket} {Alice}'
                assert Read(Joined) == f'OK {Ticket} {Bob}'
                assert Call('stranger', f'CREDS {Ticket}') == 'ERR denied'
                assert Call('alice', f'CREDS {Ticket}').startswith('TURN ')
                assert Call('stranger', f'CREDS {Ticket}', 'lanremote-hub/2+turn-port') == 'ERR denied'
                assert Call('alice', f'CREDS {Ticket}', 'lanremote-hub/2+turn-port').split()[-1] == '45177'
                Dial.sendall(b'account tunnel'); assert Exact(Joined, 14) == b'account tunnel'
                with Connect('bob', 'lanremote-hub/2') as File:
                    Send(File, f'FILE {Ticket}')
                    Op, Parent, Child, Peer = Read(Host).split()
                    assert (Op, Parent, Peer) == ('FILE', Ticket, Bob)
                    assert Call('stranger', f'JOINFILE {Child}') == 'ERR denied'
                    with Connect('alice', 'lanremote-hub/2') as Receiver:
                        Send(Receiver, f'JOINFILE {Child}')
                        assert Read(File) == f'OK {Child} {Alice}'
                        assert Read(Receiver) == f'OK {Child} {Bob}'
                        Receiver.sendall(b'file channel'); assert Exact(File, 12) == b'file channel'
                        assert Call('bob', f'UNBIND {B} {Alice}') == 'OK'
                        for Stream in (Dial, Joined, File, Receiver):
                            try:
                                assert Stream.recv(1) == b''
                            except ConnectionResetError:
                                pass
                        assert Call('bob', f'CREDS {Ticket}') == 'ERR denied'

    with Connect('alice', 'lanremote-hub/2') as Host:
        Send(Host, 'RECEIVE -')
        Cmd, Temporary, Ttl = Read(Host).split()
        assert Cmd == 'OFFER' and 0 < int(Ttl) <= 3600
        assert Call('bob', f'REQUEST {Temporary} {Bob}') == 'ERR denied'
        for Approved in (False, True):
            with Connect('bob', 'lanremote-hub/2') as Dial:
                Send(Dial, f'REQUEST {Temporary} {Alice}')
                Cmd, Ticket, Peer, Purpose = Read(Host).split()
                assert (Cmd, Peer, Purpose) == ('IN', Bob, 'support')
                if not Approved:
                    Send(Host, f'SKIP {Ticket}')
                    assert Read(Host) == f'SKIPPED {Ticket}' and Read(Dial) == 'ERR denied'
                    continue
                Send(Host, f'APPROVE {Ticket}'); assert Read(Host) == f'APPROVED {Ticket}'
                with Connect('alice', 'lanremote-hub/2') as Joined:
                    Send(Joined, f'JOIN {Ticket}')
                    assert Read(Dial) == f'OK {Ticket} {Alice}'
                    assert Read(Joined) == f'OK {Ticket} {Bob}'
                    assert Call('bob', f'REQUEST {Temporary} {Alice}') == 'ERR denied'
                    assert Call('bob', f'FILE {Ticket}') == 'ERR denied'

    Fixed = secrets.token_hex(32)
    with Connect('alice', 'lanremote-hub/2') as Host:
        Send(Host, f'RECEIVE - {Fixed}')
        assert Read(Host) == f'OFFER {Fixed} 3600'
        for _ in range(2):
            with Connect('bob', 'lanremote-hub/2') as Dial:
                Send(Dial, f'REQUEST {Fixed} {Alice}')
                _, Ticket, _, _ = Read(Host).split()
                assert Call('alice', f'JOIN {Ticket}') == 'ERR denied'
                Send(Host, f'SKIP {Ticket}')
                assert Read(Host) == f'SKIPPED {Ticket}' and Read(Dial) == 'ERR denied'
    assert Call('bob', f'REQUEST {Fixed} {Alice}') == 'ERR denied'
    print('PASS account invitations, certificate-bound tokens, device directory, local approval, files, device removal, guest denial, one-use and fixed-key consent')


def VerifyEnrollment(Connect, Program, Config, Stranger):
    def Admin(Verb, *Names):
        return subprocess.check_output([Program, '--config', str(Config), '--admin', Verb, *Names], text=True).strip()

    def Call(Who, Command):
        with Connect(Who) as Sock:
            Send(Sock, Command)
            return Read(Sock)

    def CheckInvite(Who, Invite, Expected, Delay=0):
        with Connect(Who) as Sock:
            if Delay:
                time.sleep(Delay)
            Send(Sock, f'ENROLL {Invite}')
            Response = Read(Sock)
            Known = ('ERR invite', 'ERR busy', 'ERR denied', 'ERR protocol')
            assert Response == Expected, (Expected, Response if Response in Known else 'unexpected status')

    assert Call('stranger', 'LISTEN') == 'ERR denied'
    assert Call('stranger', 'ENROLL 00000000') == 'ERR protocol'
    Expired = Admin('invite-device', 'test-expired')
    with closing(sqlite3.connect(Config.with_name('accounts.sqlite'))) as Store, Store:
        Expiration = Store.execute("UPDATE invites SET expires=0 WHERE kind='relay:test-expired'")
        assert Expiration.rowcount == 1
    CheckInvite('stranger', Expired, 'ERR invite')
    Replaced = Admin('invite-device', 'test-device')
    Code = Admin('invite-device', 'test-device')
    # Let a periodic update run while the first command is still in transit.
    CheckInvite('stranger', Replaced, 'ERR invite', Delay=1.1)
    CheckInvite('stranger', Code, 'ENROLLED', Delay=1.1)
    CheckInvite('stranger', Code, 'ENROLLED')
    CheckInvite('bob', Code, 'ERR invite')
    assert Admin('list-devices') == 'test-device'
    assert Stranger in Config.with_name('turn-admissions.txt').read_text().splitlines()
    with Connect('stranger') as Registered:
        Send(Registered, 'LISTEN')
        assert Read(Registered) == 'READY'
        assert Call('stranger', 'CREDS').split()[1].endswith(':' + Stranger)
        Admin('revoke-device', 'test-device')
        assert Read(Registered) == 'ERR denied'
    assert Call('stranger', 'CREDS') == 'ERR denied'
    CheckInvite('stranger', Code, 'ERR invite')
    assert Stranger not in Config.with_name('turn-admissions.txt').read_text().splitlines()
    print('PASS invited device enrollment, expiry, code replacement, cross-certificate replay denial and revocation')


def RelayIdle(Dial, Join):
    # Each individual gap is short, but traffic crosses the original two-second deadline.
    for Index, Size in enumerate((1, 1200, 16384, 16385)):
        time.sleep(0.65)
        Source, Destination = (Dial, Join) if Index % 2 else (Join, Dial)
        Data = bytes([Index]) * Size
        Source.sendall(Data)
        assert Exact(Destination, Size) == Data
    Last = time.monotonic()
    assert Dial.recv(1) == b'' and Join.recv(1) == b''
    assert time.monotonic() - Last >= 1.5, 'relay closed at a superseded deadline'


def Verify(Program, Openssl, Root, MaxMbps=100):
    (Root / 'request.cnf').write_text('[req]\ndistinguished_name=subject\n[subject]\nCN=LanRemote Test\n')
    Service, Alice, Bob, Stranger = [Identity(Root, N, Openssl) for N in ('server', 'alice', 'bob', 'stranger')]
    Secret = secrets.token_hex(32)
    (Root / 'devices').write_text(Alice + '\n' + Bob + '\n')
    (Root / 'secret').write_text(Secret)
    with socket.socket() as Port, socket.socket() as Backend:
        Port.bind(('127.0.0.1', 0))
        Address = Port.getsockname()
        Backend.bind(('127.0.0.1', 0))
        Backend.listen(1)
        Backend.settimeout(4)
        Cfg = Root / 'hub.conf'
        Cfg.write_text(f'listen_address=127.0.0.1\nlisten_port={Address[1]}\nturn_tcp_port={Backend.getsockname()[1]}\n'
                       'turn_udp_port=45177\nrelay_idle_seconds=2\n'
                       'cert=server.pem\nkey=server.key\ndevices=devices\nturn_secret_file=secret\nticket_ttl_seconds=3\n'
                       f'max_mbps={MaxMbps}\naccount_db=accounts.sqlite\nguest_admission=open\n'
                       'turn_admission_file=turn-admissions.txt\ndevice_enrollment=on\n'
                       'guest_connections_per_ip=12\nattempts_per_ip_minute=64\n')
        Port.close()
        Clients = []

        def Connect(Who, Alpn='lanremote-hub/1'):
            Ctx = ssl.create_default_context(cafile=str(Root / 'server.pem'))
            Ctx.check_hostname = False
            Ctx.set_alpn_protocols([Alpn])
            if Who:
                Ctx.load_cert_chain(Root / (Who + '.pem'), Root / (Who + '.key'))
            Sock = Ctx.wrap_socket(socket.create_connection(Address, 4), server_hostname='server')
            Clients.append(Sock)
            assert Sock.selected_alpn_protocol() == Alpn and hashlib.sha256(Sock.getpeercert(True)).hexdigest() == Service
            return Sock

        P = subprocess.Popen([Program, '--config', str(Cfg.resolve())], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            for _ in range(60):
                try:
                    Registered = Connect('alice')
                    break
                except ConnectionRefusedError:
                    if P.poll() is not None:
                        raise RuntimeError('hub exited during startup')
                    time.sleep(.05)
            else:
                raise RuntimeError('hub listener timeout')
            Send(Registered, 'LISTEN'); assert Read(Registered) == 'READY'
            Send(Registered, 'PING'); assert Read(Registered) == 'PONG'
            Unknown = Connect('stranger'); Send(Unknown, 'CREDS'); assert Read(Unknown) == 'ERR denied'
            Creds = Connect('bob'); Send(Creds, 'CREDS'); Cmd, User, Password = Read(Creds).split()
            assert Cmd == 'TURN' and User.split(':')[1] == Bob and int(User.split(':')[0]) > time.time()
            assert hmac.compare_digest(Password, base64.b64encode(hmac.digest(Secret.encode(), User.encode(), 'sha1')).decode())
            with Connect('bob', 'lanremote-hub/1+turn-port') as ExplicitPort:
                Send(ExplicitPort, 'CREDS')
                Cmd, User, Password, UdpPort = Read(ExplicitPort).split()
                assert Cmd == 'TURN' and UdpPort == '45177' and User.split(':')[1] == Bob
                assert hmac.compare_digest(Password, base64.b64encode(hmac.digest(Secret.encode(), User.encode(), 'sha1')).decode())
            Dial = Connect('bob'); Send(Dial, f'DIAL {Alice} control')
            Cmd, Ticket, Peer, Purpose = Read(Registered).split()
            assert (Cmd, Peer, Purpose) == ('IN', Bob, 'control') and len(bytes.fromhex(Ticket)) == 32
            Wrong = Connect('bob'); Send(Wrong, 'JOIN ' + Ticket); assert Read(Wrong) == 'ERR denied'
            Join = Connect('alice'); Send(Join, 'JOIN ' + Ticket); assert Read(Dial) == Read(Join) == 'OK'
            Replay = Connect('alice'); Send(Replay, 'JOIN ' + Ticket); assert Read(Replay) == 'ERR denied'
            for Size in (1, 2, 127, 1200, 16383, 16384, 16385, 65569):
                Data = os.urandom(Size)
                Dial.sendall(Data)
                assert Exact(Join, Size) == Data
                Join.sendall(Data[::-1])
                assert Exact(Dial, Size) == Data[::-1]
            RelayIdle(Dial, Join)
            Dial.close(); Join.close()
            # v0.6.7: keep several terminal replies in flight. Each must precede EOF.
            Replies = []
            for Chunk, Refuse in product((None, 1, 2, 7), (True, False)):
                Pending = Connect('bob'); Send(Pending, f'DIAL {Alice} pair')
                _, Challenge, _, _ = Read(Registered).split()
                if Refuse:
                    Send(Registered, 'SKIP ' + Challenge)
                Replies.append((Pending, Chunk, 'ERR denied' if Refuse else 'ERR timeout'))
            for Pending, Chunk, Expected in Replies:
                try:
                    Actual = Read(Pending, Chunk)
                    assert Pending.recv(1) == b'', 'unexpected bytes after terminal response'
                except (EOFError, OSError) as error:
                    raise RuntimeError(f'terminal {Expected!r} chunk={Chunk}, hub exit={P.poll()}') from error
                assert Actual == Expected, (Actual, Expected, Chunk)
                Pending.close()
            Turn = Connect(None, 'stun.turn')
            with Backend.accept()[0] as Stub:
                Stub.settimeout(4)
                Turn.sendall(Data); assert Exact(Stub, len(Data)) == Data
                Stub.sendall(b'OK'); assert Exact(Turn, 2) == b'OK'
            Bad = Connect('bob'); Bad.sendall(b'\xff\xff'); assert Read(Bad) == 'ERR protocol'
            print('PASS admission, heartbeat, REST credentials, bounded frames, single-use and expiring tickets, refusal, duplex bytes and TURN TLS dispatch')
            VerifyWorkspace(Connect, Program, Cfg, Alice, Bob)
            VerifyEnrollment(Connect, Program, Cfg, Stranger)
        finally:
            for C in Clients:
                C.close()
            P.terminate()
            P.communicate(timeout=8)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='lanremote-hub-') as Temp:
        Verify(str(Path(sys.argv[1]).resolve()), sys.argv[2], Path(Temp), 0 if '--unlimited' in sys.argv else 100)
