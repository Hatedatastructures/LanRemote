package main

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"flag"
	"fmt"
	"log"
	"math/big"
	"net"
	"time"

	"github.com/pion/logging"
	"github.com/pion/turn/v4"
)

func main() {
	DropUDP := flag.Bool("drop-udp", false, "keep the UDP test socket open without answering it")
	flag.Parse()
	const Host = "127.0.0.1"
	const Realm = "lanremote-test"

	Udp, Err := net.ListenPacket("udp4", Host+":0")
	Must(Err)
	defer Udp.Close()
	Tcp, Err := net.Listen("tcp4", Host+":0")
	Must(Err)
	defer Tcp.Close()
	Key, Err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	Must(Err)
	Now := time.Now()
	Template := &x509.Certificate{
		SerialNumber: big.NewInt(1), Subject: pkix.Name{CommonName: "LanRemote loopback relay"},
		NotBefore: Now.Add(-time.Minute), NotAfter: Now.Add(time.Hour),
		KeyUsage:    x509.KeyUsageDigitalSignature,
		ExtKeyUsage: []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
	}
	Der, Err := x509.CreateCertificate(rand.Reader, Template, Template, &Key.PublicKey, Key)
	Must(Err)
	Secure := tls.NewListener(Tcp, &tls.Config{
		Certificates: []tls.Certificate{{Certificate: [][]byte{Der}, PrivateKey: Key}},
		MinVersion:   tls.VersionTLS12,
	})
	Generator := &turn.RelayAddressGeneratorStatic{RelayAddress: net.ParseIP(Host), Address: Host}
	Permission := func(_ net.Addr, Peer net.IP) bool { return Peer.IsLoopback() }
	Settings := turn.ServerConfig{
		Realm: Realm, LoggerFactory: logging.NewDefaultLoggerFactory(),
		AuthHandler: func(User, RequestedRealm string, _ net.Addr) ([]byte, bool) {
			if User != "lanremote-test" || RequestedRealm != Realm {
				return nil, false
			}
			return turn.GenerateAuthKey(User, Realm, "test-relay-password"), true
		},
		ListenerConfigs: []turn.ListenerConfig{{Listener: Secure, RelayAddressGenerator: Generator, PermissionHandler: Permission}},
	}
	if !*DropUDP {
		Settings.PacketConnConfigs = []turn.PacketConnConfig{{PacketConn: Udp, RelayAddressGenerator: Generator, PermissionHandler: Permission}}
	}
	Server, Err := turn.NewServer(Settings)
	Must(Err)
	defer Server.Close()
	fmt.Printf("%d %d %x\n", Udp.LocalAddr().(*net.UDPAddr).Port, Tcp.Addr().(*net.TCPAddr).Port, sha256.Sum256(Der))
	// The test runner owns this process and closes it when its probes finish.
	time.Sleep(4 * time.Minute)
}

func Must(Err error) {
	if Err != nil {
		log.Fatal(Err)
	}
}
