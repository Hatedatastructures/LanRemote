package main

import (
	"net"
	"net/netip"
	"testing"
	"time"
)

// blockedWriter emulates a busy UDP send without opening a socket.
type blockedWriter struct {
	net.PacketConn
	entered chan struct{}
	resume  chan struct{}
}

func (W blockedWriter) WriteTo(B []byte, _ net.Addr) (int, error) {
	close(W.entered)
	<-W.resume
	return len(B), nil
}

// Keep unrelated relays moving while another allocation is waiting for its socket.
func TestIndependentWrites(t *testing.T) {
	Public := netip.MustParseAddr("192.0.2.10")
	Target := net.UDPAddrFromAddrPort(netip.AddrPortFrom(Public, 42000))
	Owner := &Allocations{C: &Config{Public: Public}, LanSockets: map[uint16]*LanRelayPacket{42000: {}}}
	for Trial := 0; Trial < 128; Trial++ {
		First := blockedWriter{entered: make(chan struct{}), resume: make(chan struct{})}
		Next := blockedWriter{entered: make(chan struct{}), resume: make(chan struct{})}
		Ready := make(chan bool, 2)
		Start := func(W blockedWriter, Port uint16) {
			Socket := LanRelayPacket{PacketConn: W, Owner: Owner, Port: Port}
			Count, Err := Socket.WriteTo(make([]byte, 1+Trial*8), Target)
			Ready <- Err == nil && Count == 1+Trial*8
		}
		go Start(First, 42001)
		select {
		case <-First.entered:
		case <-Ready:
			t.Fatal("first write did not reach the socket")
		case <-time.After(time.Second):
			close(First.resume)
			t.Fatal("first write stalled")
		}
		go Start(Next, 42002)
		Timer := time.NewTimer(time.Second)
		select {
		case <-Next.entered:
			Timer.Stop()
		case <-Timer.C:
			close(First.resume)
			close(Next.resume)
			<-Ready
			<-Ready
			t.Fatal("unrelated socket waited for blocked write")
		}
		if Trial%2 == 0 {
			close(First.resume)
			close(Next.resume)
		} else {
			close(Next.resume)
			close(First.resume)
		}
		if !<-Ready || !<-Ready {
			t.Fatal("write did not preserve length")
		}
	}
}
