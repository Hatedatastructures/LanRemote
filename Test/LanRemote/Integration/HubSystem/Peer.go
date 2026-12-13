// Test peer for an isolated, two-router NAT deployment of the release server.
package main

import (
	"bytes"
	"crypto/sha256"
	"crypto/tls"
	"crypto/x509"
	"encoding/binary"
	"encoding/hex"
	"encoding/pem"
	"errors"
	"flag"
	"fmt"
	"io"
	"net"
	"os"
	"path/filepath"
	"strings"
	"time"

	"github.com/pion/turn/v5"
)

func Check(Err error) {
	if Err != nil {
		panic(Err)
	}
}
func Require(Ok bool, Message string) {
	if !Ok {
		panic(Message)
	}
}
func Send(C net.Conn, M string) {
	Require(len(M) > 0 && len(M) <= 384, "frame size")
	Data := make([]byte, 2+len(M))
	binary.BigEndian.PutUint16(Data, uint16(len(M)))
	copy(Data[2:], M)
	_, Err := io.Copy(C, bytes.NewReader(Data))
	Check(Err)
}
func Read(C net.Conn) string {
	var H [2]byte
	_, Err := io.ReadFull(C, H[:])
	Check(Err)
	N := binary.BigEndian.Uint16(H[:])
	Require(N > 0 && N <= 384, "frame length")
	Data := make([]byte, N)
	_, Err = io.ReadFull(C, Data)
	Check(Err)
	return string(Data)
}
func Certificate(Path string) (*x509.CertPool, string) {
	Data, Err := os.ReadFile(Path)
	Check(Err)
	Pool := x509.NewCertPool()
	Require(Pool.AppendCertsFromPEM(Data), "bad certificate")
	B, _ := pem.Decode(Data)
	Hash := sha256.Sum256(B.Bytes)
	return Pool, hex.EncodeToString(Hash[:])
}

func Run() {
	Role := flag.String("role", "host", "host or viewer")
	Mode := flag.String("mode", "tls", "udp or tls")
	Protocol := flag.String("protocol", "legacy", "legacy, account or guest")
	Root := flag.String("fixture", "", "private fixture directory")
	Hub := flag.String("hub", "198.18.98.1:443", "deployed rendezvous endpoint")
	Udp := flag.String("udp", "198.18.98.1:3478", "deployed UDP endpoint")
	flag.Parse()
	Require((*Role == "host" || *Role == "viewer") && (*Mode == "udp" || *Mode == "tls"), "unknown test role or route")
	Require(*Protocol == "legacy" || *Protocol == "account" || *Protocol == "guest", "unknown protocol test")
	V2 := *Protocol != "legacy"
	Alpn := "lanremote-hub/1"
	if V2 {
		Alpn = "lanremote-hub/2"
	}
	Peer := "host"
	if *Role == "host" {
		Peer = "viewer"
	}
	Own, Err := tls.LoadX509KeyPair(filepath.Join(*Root, *Role+".pem"), filepath.Join(*Root, *Role+".key"))
	Check(Err)
	Enrolled, _ := Certificate(filepath.Join(*Root, "server.pem"))
	PeerRoots, PeerID := Certificate(filepath.Join(*Root, Peer+".pem"))
	Dial := func(Alpn string) *tls.Conn {
		Cfg := &tls.Config{RootCAs: Enrolled, ServerName: "hub.local", MinVersion: tls.VersionTLS13, NextProtos: []string{Alpn}}
		if Alpn != "stun.turn" {
			Cfg.Certificates = []tls.Certificate{Own}
		}
		C, Err := tls.DialWithDialer(&net.Dialer{Timeout: 5 * time.Second}, "tcp4", *Hub, Cfg)
		Check(Err)
		Require(C.ConnectionState().NegotiatedProtocol == Alpn, "ALPN mismatch")
		Check(C.SetDeadline(time.Now().Add(45 * time.Second)))
		return C
	}
	ReadPrivate := func(Name string) string {
		Data, ReadErr := os.ReadFile(filepath.Join(*Root, Name))
		Check(ReadErr)
		return strings.TrimSpace(string(Data))
	}
	Access := ""
	if *Protocol == "account" {
		Auth := Dial(Alpn)
		Command := "LOGIN nat-fixture "
		if *Role == "host" {
			Command = "REGISTER " + ReadPrivate("account-invite") + " nat-fixture "
		}
		Send(Auth, Command+ReadPrivate("account-password"))
		Fields := strings.Fields(Read(Auth))
		Auth.Close()
		Require(len(Fields) == 5 && Fields[0] == "AUTH", "account authentication failed")
		Access = Fields[1]
		Bind := Dial(Alpn)
		Send(Bind, "BIND "+Access+" "+hex.EncodeToString([]byte(*Role)))
		Require(Read(Bind) == "OK", "account binding failed")
		Bind.Close()
	}
	Outer := Dial(Alpn)
	defer Outer.Close()
	InnerConfig := &tls.Config{Certificates: []tls.Certificate{Own}, RootCAs: PeerRoots, ClientCAs: PeerRoots, MinVersion: tls.VersionTLS13}
	var Secure *tls.Conn
	var Ticket string
	if *Role == "host" {
		Listen, Purpose := "LISTEN", "control"
		if *Protocol == "account" {
			Listen, Purpose = "LISTEN "+Access, "account"
		} else if *Protocol == "guest" {
			Listen, Purpose = "RECEIVE "+ReadPrivate("guest-invite"), "support"
		}
		Send(Outer, Listen)
		Registration := Read(Outer)
		if *Protocol == "guest" {
			Fields := strings.Fields(Registration)
			Require(len(Fields) == 3 && Fields[0] == "OFFER", "guest registration failed")
			Check(os.WriteFile(filepath.Join(*Root, "guest-offer"), []byte(Fields[1]), 0600))
		} else {
			Require(Registration == "READY", "registration failed")
		}
		Check(os.WriteFile(filepath.Join(*Root, "listening-"+*Protocol+"-"+*Mode), []byte("ready"), 0600))
		Incoming := strings.Fields(Read(Outer))
		Require(len(Incoming) == 4 && Incoming[0] == "IN" && Incoming[2] == PeerID && Incoming[3] == Purpose, "unexpected invitation")
		Ticket = Incoming[1]
		if V2 {
			Send(Outer, "APPROVE "+Ticket)
			Require(Read(Outer) == "APPROVED "+Ticket, "approval failed")
		}
		Joined := Dial(Alpn)
		defer Joined.Close()
		Send(Joined, "JOIN "+Ticket)
		Expected := "OK"
		if V2 {
			Expected += " " + Ticket + " " + PeerID
		}
		Require(Read(Joined) == Expected, "join failed")
		InnerConfig.ClientAuth = tls.RequireAndVerifyClientCert
		Secure = tls.Server(Joined, InnerConfig)
	} else {
		Command := "DIAL " + PeerID + " control"
		if *Protocol == "account" {
			Command = "DIAL " + Access + " " + PeerID
		} else if *Protocol == "guest" {
			Command = "REQUEST " + ReadPrivate("guest-offer") + " " + PeerID
		}
		Send(Outer, Command)
		Reply := Read(Outer)
		if V2 {
			Fields := strings.Fields(Reply)
			Require(len(Fields) == 3 && Fields[0] == "OK" && Fields[2] == PeerID, "approved v2 route failed")
			Ticket = Fields[1]
		} else {
			Require(Reply == "OK", "dial failed")
		}
		InnerConfig.ServerName = Peer
		Secure = tls.Client(Outer, InnerConfig)
	}
	defer Secure.Close()
	Check(Secure.Handshake())
	Require(len(Secure.ConnectionState().PeerCertificates) > 0, "no inner identity")
	Key := sha256.Sum256(Secure.ConnectionState().PeerCertificates[0].Raw)
	Require(hex.EncodeToString(Key[:]) == PeerID, "wrong inner device identity")

	Credentials := Dial(Alpn)
	Command := "CREDS"
	if V2 {
		Command += " " + Ticket
	}
	Send(Credentials, Command)
	Fields := strings.Fields(Read(Credentials))
	Credentials.Close()
	Require(len(Fields) == 3 && Fields[0] == "TURN", "missing short-lived credentials")
	var Transport net.PacketConn
	Endpoint := *Udp
	if *Mode == "udp" {
		Transport, Err = net.ListenPacket("udp4", "0.0.0.0:0")
		Check(Err)
	} else {
		Transport = turn.NewSTUNConn(Dial("stun.turn"))
		Endpoint = *Hub
	}
	defer Transport.Close()
	Client, Err := turn.NewClient(&turn.ClientConfig{TURNServerAddr: Endpoint, STUNServerAddr: Endpoint, Conn: Transport, Username: Fields[1], Password: Fields[2], RTO: 200 * time.Millisecond})
	Check(Err)
	defer Client.Close()
	Check(Client.Listen())
	Allocation, Err := Client.Allocate()
	Check(Err)
	defer Allocation.Close()
	Send(Secure, Allocation.LocalAddr().String())
	Destination, Err := net.ResolveUDPAddr("udp4", Read(Secure))
	Check(Err)
	Check(Client.CreatePermission(Destination))
	Send(Secure, "PERMITTED")
	Require(Read(Secure) == "PERMITTED", "permission barrier failed")
	Payload := []byte("LanRemote dual-NAT relay sample")
	Data := make([]byte, 2048)
	Check(Allocation.SetReadDeadline(time.Now().Add(6 * time.Second)))
	if *Role == "viewer" {
		_, Err = Allocation.WriteTo(Payload, Destination)
		Check(Err)
	}
	N, From, Err := Allocation.ReadFrom(Data)
	Check(Err)
	Require(From.String() == Destination.String() && bytes.Equal(Data[:N], Payload), "relay payload mismatch")
	if *Role == "host" {
		_, Err = Allocation.WriteTo(Data[:N], Destination)
		Check(Err)
	}
	Send(Secure, "DELIVERED")
	Require(Read(Secure) == "DELIVERED", "missing delivery receipt")
	fmt.Printf("PASS role=%s protocol=%s transport=%s inner=TLS1.3 matching_peer_certificate=true relay=%s\n",
		*Role, *Protocol, *Mode, Allocation.LocalAddr())
}
func main() {
	defer func() {
		if V := recover(); V != nil {
			if Err, Ok := V.(error); Ok && errors.Is(Err, io.EOF) {
				fmt.Fprintln(os.Stderr, "test connection closed")
			} else {
				fmt.Fprintln(os.Stderr, V)
			}
			os.Exit(1)
		}
	}()
	Run()
}
