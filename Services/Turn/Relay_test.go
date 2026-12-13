package main

import (
	"net"
	"net/netip"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
	"time"

	"github.com/pion/turn/v5"
)

func TestAdmissionAndAllocationQuota(T *testing.T) {
	One, Two := strings.Repeat("a", 64), strings.Repeat("b", 64)
	C := Config{Bind: netip.MustParseAddr("127.0.0.1"), Public: netip.MustParseAddr("127.0.0.1"),
		First: 32768, Last: 49151, Connections: 2, PerDevice: 1, Ttl: 90, DeviceFile: filepath.Join(T.TempDir(), "devices.allow")}
	if Err := os.WriteFile(C.DeviceFile, []byte(One+"\n"+Two+"\n"), 0600); Err != nil {
		T.Fatal(Err)
	}
	User := func(Id string, After int64) string { return strconv.FormatInt(time.Now().Unix()+After, 10) + ":" + Id }
	A := Allocations{C: &C, Used: map[string]int{}, Rx: Bandwidth(1), Tx: Bandwidth(1)}
	for _, Rejected := range []string{User(One, -1), User(One, 3600), User(strings.Repeat("c", 64), 60)} {
		if A.Quota(Rejected, Realm, nil) {
			T.Fatal("unexpected credential admission")
		}
	}
	Allocation, _, Err := A.AllocatePacketConn(turn.AllocateListenerConfig{Network: "udp4", UserID: User(One, 60)})
	if Err != nil {
		T.Fatal(Err)
	}
	defer Allocation.Close()
	if A.Quota(User(One, 55), Realm, nil) || !A.Quota(User(Two, 55), Realm, nil) {
		T.Fatal("quota must identify the device across credential rotation")
	}
	if _, _, Err := A.AllocatePacketConn(turn.AllocateListenerConfig{Network: "udp4", UserID: User(One, 55)}); Err == nil {
		T.Fatal("allocation bypassed the per-device limit")
	}
	if Err := Allocation.Close(); Err != nil {
		T.Fatal(Err)
	}
	if !A.Quota(User(One, 55), Realm, nil) || A.Total != 0 {
		T.Fatal("allocation quota was not released")
	}
	if Err := os.WriteFile(C.DeviceFile, []byte(Two+"\n"), 0600); Err != nil {
		T.Fatal(Err)
	}
	if A.Quota(User(One, 55), Realm, nil) {
		T.Fatal("removed admission can reuse a live credential")
	}
}

func TestBandwidthBudget(T *testing.T) {
	Lim := Bandwidth(1)
	Start := time.Now()
	if !Lim.AllowN(Start, 12500) || Lim.AllowN(Start, 1) || !Lim.AllowN(Start.Add(100*time.Millisecond), 12500) {
		T.Fatal("expected 1 Mbit/s and a 100 ms burst allowance")
	}
	if Bandwidth(0) != nil {
		T.Fatal("expected no byte budget in unlimited mode")
	}
}

func TestPrivateRelayUsesActiveAllocationPorts(T *testing.T) {
	Ip := netip.MustParseAddr("192.168.50.2")
	C := Config{Bind: Ip, Public: Ip}
	A := Allocations{C: &C, LanSockets: map[uint16]*LanRelayPacket{42000: {}}}
	if !C.PermitPeerAddress(Ip) {
		T.Fatal("LAN clients must be able to pair relay allocations on this server")
	}
	Cases := map[string]bool{
		"192.168.50.2:42000": true,
		"192.168.50.2:42001": false,
		"192.168.50.3:42000": false,
		"127.0.0.1:42000":    false,
		"100.64.0.1:42000":   false,
		"198.51.100.1:42000": true,
	}
	for Value, Expected := range Cases {
		if A.PermitRelayEndpoint(net.UDPAddrFromAddrPort(netip.MustParseAddrPort(Value))) != Expected {
			T.Errorf("unexpected peer policy for %s", Value)
		}
	}
	delete(A.LanSockets, 42000)
	if A.PermitRelayEndpoint(net.UDPAddrFromAddrPort(netip.AddrPortFrom(Ip, 42000))) {
		T.Error("a released relay port must stop receiving local relay packets")
	}
	C.Public = netip.MustParseAddr("198.51.100.1")
	if C.PermitPeerAddress(Ip) {
		T.Fatal("a public deployment must not grant access to its private bind address")
	}
}
