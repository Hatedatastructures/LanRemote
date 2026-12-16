package main

import (
	"crypto/hmac"
	"crypto/sha1"
	"encoding/base64"
	"errors"
	"io"
	"math/rand/v2"
	"net"
	"net/netip"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/pion/logging"
	"github.com/pion/turn/v5"
	"golang.org/x/time/rate"
)

var ErrCapacity = errors.New("relay allocation unavailable")
var CarrierNat = netip.MustParsePrefix("100.64.0.0/10")

func (C *Config) PrivateRelay() bool { return C.Bind == C.Public && C.Public.IsPrivate() }

func (C *Config) PermitPeerAddress(Ip netip.Addr) bool {
	Ip = Ip.Unmap()
	if C.Bind.IsLoopback() && C.Public.IsLoopback() {
		return Ip.IsLoopback()
	}
	if C.PrivateRelay() && Ip == C.Public {
		return true
	}
	return Ip.Is4() && Ip.IsGlobalUnicast() && !Ip.IsPrivate() && !CarrierNat.Contains(Ip) && Ip.As4()[0] != 0 && Ip.As4()[0] < 224
}

func (C *Config) Credential(Name string) (string, time.Time, bool) {
	Stamp, Id, Ok := strings.Cut(Name, ":")
	Sec, Err := strconv.ParseInt(Stamp, 10, 64)
	Now := time.Now().Unix()
	if !Ok || Err != nil || Sec <= Now || Sec > Now+int64(C.Ttl) || !DeviceID.MatchString(Id) || Stamp != strconv.FormatInt(Sec, 10) {
		return "", time.Time{}, false
	}
	if Allowed, Err := C.Admitted(Id); Err != nil || !Allowed {
		return "", time.Time{}, false
	}
	return Id, time.Unix(Sec, 0), true
}

func (C *Config) Authenticate(R *turn.RequestAttributes) (string, []byte, bool) {
	if _, _, Ok := C.Credential(R.Username); !Ok || R.Realm != Realm {
		return "", nil, false
	}
	Mac := hmac.New(sha1.New, C.Secret)
	Mac.Write([]byte(R.Username))
	Password := base64.StdEncoding.EncodeToString(Mac.Sum(nil))
	return R.Username, turn.GenerateAuthKey(R.Username, Realm, Password), true
}

func Bandwidth(Mbps int) *rate.Limiter {
	if Mbps == 0 {
		return nil
	}
	BytesPerSec := Mbps * 125000
	return rate.NewLimiter(rate.Limit(BytesPerSec), max(2048, BytesPerSec/10))
}

type LimitedPacket struct {
	net.PacketConn
	Rx, Tx    *rate.Limiter
	CloseOnce sync.Once
	Release   func()
}

func (C *LimitedPacket) ReadFrom(B []byte) (int, net.Addr, error) {
	for {
		N, Addr, Err := C.PacketConn.ReadFrom(B)
		if Err != nil || C.Rx == nil || C.Rx.AllowN(time.Now(), max(1, N)) {
			return N, Addr, Err
		}
	}
}
func (C *LimitedPacket) WriteTo(B []byte, Addr net.Addr) (int, error) {
	if C.Tx != nil && !C.Tx.AllowN(time.Now(), max(1, len(B))) {
		return len(B), nil
	} // UDP loss under bandwidth pressure.
	return C.PacketConn.WriteTo(B, Addr)
}
func (C *LimitedPacket) Close() error {
	Err := C.PacketConn.Close()
	if C.Release != nil {
		C.CloseOnce.Do(C.Release)
	}
	return Err
}

type Allocations struct {
	C          *Config
	Mu         sync.RWMutex
	Total      int
	Used       map[string]int
	LanSockets map[uint16]*LanRelayPacket
	Rx, Tx     *rate.Limiter
}

type LanRelayPacket struct {
	net.PacketConn
	Owner *Allocations
	Port  uint16
}

// The TURN permission callback sees only an IP. Check ports on the allocated socket.
// Readers keep a shared lock through the send. Port removal and reuse take the exclusive lock.
func (A *Allocations) PermitRelayEndpoint(Addr net.Addr) bool {
	Udp, Ok := Addr.(*net.UDPAddr)
	if !Ok || Udp.Port < 1 || Udp.Port > 65535 {
		return false
	}
	Endpoint := Udp.AddrPort()
	Ip := Endpoint.Addr().Unmap()
	if Ip == A.C.Public {
		return A.LanSockets[Endpoint.Port()] != nil
	}
	return A.C.PermitPeerAddress(Ip)
}

func (P *LanRelayPacket) ReadFrom(B []byte) (int, net.Addr, error) {
	for {
		N, Addr, Err := P.PacketConn.ReadFrom(B)
		if Err != nil {
			return N, Addr, Err
		}
		P.Owner.Mu.RLock()
		Allowed := P.Owner.PermitRelayEndpoint(Addr)
		P.Owner.Mu.RUnlock()
		if Allowed {
			return N, Addr, nil
		}
	}
}

func (P *LanRelayPacket) WriteTo(B []byte, Addr net.Addr) (int, error) {
	P.Owner.Mu.RLock()
	defer P.Owner.Mu.RUnlock()
	if !P.Owner.PermitRelayEndpoint(Addr) {
		return len(B), nil
	}
	return P.PacketConn.WriteTo(B, Addr)
}

func (P *LanRelayPacket) Close() error {
	P.Owner.Mu.Lock()
	defer P.Owner.Mu.Unlock()
	if P.Owner.LanSockets[P.Port] == P {
		delete(P.Owner.LanSockets, P.Port)
	}
	return P.PacketConn.Close()
}

func (A *Allocations) Validate() error { return nil }

func (A *Allocations) Quota(Name, _ string, _ net.Addr) bool {
	Id, _, Ok := A.C.Credential(Name)
	A.Mu.RLock()
	defer A.Mu.RUnlock()
	return Ok && A.Total < A.C.Connections && A.Used[Id] < A.C.PerDevice
}

func (A *Allocations) AllocatePacketConn(R turn.AllocateListenerConfig) (net.PacketConn, net.Addr, error) {
	Id, Expiry, Ok := A.C.Credential(R.UserID)
	if !Ok || R.Network != "udp4" || (R.RequestedPort != 0 && (R.RequestedPort < A.C.First || R.RequestedPort > A.C.Last)) {
		return nil, nil, ErrCapacity
	}
	A.Mu.Lock()
	defer A.Mu.Unlock()
	if A.Total >= A.C.Connections || A.Used[Id] >= A.C.PerDevice {
		return nil, nil, ErrCapacity
	}
	Span := A.C.Last - A.C.First + 1
	Start := rand.IntN(Span)
	for Offset := 0; Offset < min(Span, 128); Offset++ {
		Port := A.C.First + (Start+Offset)%Span
		if R.RequestedPort != 0 {
			Port = R.RequestedPort
		}
		Addr := net.UDPAddrFromAddrPort(netip.AddrPortFrom(A.C.Bind, uint16(Port)))
		Conn, Err := net.ListenUDP("udp4", Addr)
		if Err != nil {
			if R.RequestedPort != 0 {
				break
			}
			continue
		}
		if Err = Conn.SetDeadline(Expiry); Err != nil {
			Conn.Close()
			return nil, nil, Err
		}
		A.Total++
		A.Used[Id]++
		Release := func() {
			A.Mu.Lock()
			defer A.Mu.Unlock()
			A.Total--
			A.Used[Id]--
			if A.Used[Id] == 0 {
				delete(A.Used, Id)
			}
		}
		Public := net.UDPAddrFromAddrPort(netip.AddrPortFrom(A.C.Public, uint16(Port)))
		var Packet net.PacketConn = Conn
		if A.C.PrivateRelay() {
			Lan := &LanRelayPacket{PacketConn: Conn, Owner: A, Port: uint16(Port)}
			if A.LanSockets == nil {
				A.LanSockets = make(map[uint16]*LanRelayPacket)
			}
			A.LanSockets[Lan.Port] = Lan
			Packet = Lan
		}
		return &LimitedPacket{PacketConn: Packet, Rx: A.Rx, Tx: A.Tx, Release: Release}, Public, nil
	}
	return nil, nil, ErrCapacity
}

// Clients use UDP or TCP to reach TURN. WebRTC allocations always relay UDP.
func (*Allocations) AllocateListener(turn.AllocateListenerConfig) (net.Listener, net.Addr, error) {
	return nil, nil, ErrCapacity
}
func (*Allocations) AllocateConn(turn.AllocateConnConfig) (net.Conn, error) { return nil, ErrCapacity }

type LocalListener struct {
	net.Listener
	Mu      sync.Mutex
	Closed  bool
	Clients map[*TimedConn]bool
	Limit   int
}
type TimedConn struct {
	net.Conn
	Owner *LocalListener
}

func (C *TimedConn) Read(B []byte) (int, error) {
	if Err := C.SetReadDeadline(time.Now().Add(90 * time.Second)); Err != nil {
		return 0, Err
	}
	return C.Conn.Read(B)
}
func (C *TimedConn) Write(B []byte) (int, error) {
	if Err := C.SetWriteDeadline(time.Now().Add(10 * time.Second)); Err != nil {
		return 0, Err
	}
	return C.Conn.Write(B)
}
func (C *TimedConn) Close() error {
	Err := C.Conn.Close()
	C.Owner.Mu.Lock()
	delete(C.Owner.Clients, C)
	C.Owner.Mu.Unlock()
	return Err
}
func (L *LocalListener) Accept() (net.Conn, error) {
	for {
		C, Err := L.Listener.Accept()
		if Err != nil {
			return nil, Err
		}
		L.Mu.Lock()
		if !L.Closed && len(L.Clients) < L.Limit {
			Tracked := &TimedConn{Conn: C, Owner: L}
			L.Clients[Tracked] = true
			L.Mu.Unlock()
			return Tracked, nil
		}
		L.Mu.Unlock()
		C.Close()
	}
}
func (L *LocalListener) Close() error {
	Err := L.Listener.Close()
	L.Mu.Lock()
	defer L.Mu.Unlock()
	L.Closed = true
	for C := range L.Clients {
		C.Conn.Close()
	}
	return Err
}

func StartTURN(C *Config) (*turn.Server, error) {
	Udp, Err := net.ListenUDP("udp4", net.UDPAddrFromAddrPort(netip.AddrPortFrom(C.Bind, uint16(C.Udp))))
	if Err != nil {
		return nil, Err
	}
	Tcp, Err := net.Listen("tcp4", net.JoinHostPort("127.0.0.1", strconv.Itoa(C.Tcp)))
	if Err != nil {
		Udp.Close()
		return nil, Err
	}
	Listener := &LocalListener{Listener: Tcp, Clients: map[*TimedConn]bool{}, Limit: C.Connections}
	Pool := &Allocations{C: C, Used: map[string]int{}, Rx: Bandwidth(C.Mbps), Tx: Bandwidth(C.Mbps)}
	Permit := func(_ net.Addr, Peer net.IP) bool {
		Ip, Ok := netip.AddrFromSlice(Peer)
		return Ok && C.PermitPeerAddress(Ip)
	}
	Ingress := &LimitedPacket{PacketConn: Udp, Rx: Bandwidth(C.Mbps), Tx: Bandwidth(C.Mbps)}
	Server, Err := turn.NewServer(turn.ServerConfig{
		Realm: Realm, AuthHandler: C.Authenticate, QuotaHandler: Pool.Quota,
		LoggerFactory:      &logging.DefaultLoggerFactory{Writer: io.Discard, DefaultLogLevel: logging.LogLevelDisabled},
		AllocationLifetime: time.Duration(min(C.Ttl, 600)) * time.Second, PermissionTimeout: 5 * time.Minute, ChannelBindTimeout: 10 * time.Minute, InboundMTU: 2048,
		PacketConnConfigs: []turn.PacketConnConfig{{PacketConn: Ingress, RelayAddressGenerator: Pool, PermissionHandler: Permit}},
		ListenerConfigs:   []turn.ListenerConfig{{Listener: Listener, RelayAddressGenerator: Pool, PermissionHandler: Permit}},
	})
	if Err != nil {
		Udp.Close()
		Listener.Close()
	}
	return Server, Err
}
