package main

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/hex"
	"encoding/pem"
	"errors"
	"flag"
	"fmt"
	"log"
	"math/big"
	"net"
	"os"
	"os/signal"
	"path/filepath"
	"regexp"
	"syscall"
	"time"
)

// The caller creates a private empty directory first and supplies its ACL/umask.
func InitIdentity(Dir, Name string) (Err error) {
	Files, Err := os.ReadDir(Dir)
	if Err != nil {
		return Err
	}
	if len(Files) != 0 {
		return errors.New("identity directory must be empty")
	}
	if len(Name) > 253 || !regexp.MustCompile("^[A-Za-z0-9][A-Za-z0-9.-]*$").MatchString(Name) {
		return errors.New("invalid TLS host name")
	}
	Key, Err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if Err != nil {
		return Err
	}
	Private, Err := x509.MarshalPKCS8PrivateKey(Key)
	if Err != nil {
		return Err
	}
	Serial, Err := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 128))
	if Err != nil {
		return Err
	}
	Now := time.Now()
	Cert := x509.Certificate{SerialNumber: Serial, Subject: pkix.Name{CommonName: Name}, NotBefore: Now.Add(-time.Minute), NotAfter: Now.AddDate(1, 0, 0), KeyUsage: x509.KeyUsageDigitalSignature, ExtKeyUsage: []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth}}
	if Ip := net.ParseIP(Name); Ip != nil {
		Cert.IPAddresses = []net.IP{Ip}
	} else {
		Cert.DNSNames = []string{Name}
	}
	Der, Err := x509.CreateCertificate(rand.Reader, &Cert, &Cert, &Key.PublicKey, Key)
	if Err != nil {
		return Err
	}
	var Secret [32]byte
	if _, Err = rand.Read(Secret[:]); Err != nil {
		return Err
	}
	Short := sha256.Sum256(Der)
	Material := map[string][]byte{
		"server.pem":        pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: Der}),
		"server.key":        pem.EncodeToMemory(&pem.Block{Type: "PRIVATE KEY", Bytes: Private}),
		"turn.secret":       []byte(hex.EncodeToString(Secret[:]) + "\n"),
		"server-pin.sha256": []byte(hex.EncodeToString(Short[:]) + "\n"),
		"devices.allow":     {},
	}
	Created := []string{}
	defer func() {
		if Err != nil {
			for _, P := range Created {
				os.Remove(P)
			}
		}
	}()
	for File, Data := range Material {
		Path := filepath.Join(Dir, File)
		F, Err := os.OpenFile(Path, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0600)
		if Err != nil {
			return Err
		}
		Created = append(Created, Path)
		_, WriteErr := F.Write(Data)
		CloseErr := F.Close()
		if Err := errors.Join(WriteErr, CloseErr); Err != nil {
			return Err
		}
	}
	return nil
}

func Run() error {
	Path := flag.String("config", "", "TURN key=value file")
	Service := flag.Bool("service", false, "run under Windows Service Control Manager")
	Check := flag.Bool("check", false, "validate configuration and exit")
	Identity := flag.String("init-identity", "", "generate TLS and TURN keys in this empty private directory")
	Name := flag.String("name", "localhost", "certificate DNS name or IPv4 address")
	flag.Parse()
	if *Identity != "" && *Path == "" && !*Service && !*Check {
		return InitIdentity(*Identity, *Name)
	}
	if *Path == "" || *Identity != "" || flag.NArg() != 0 || (*Service && *Check) {
		return errors.New("invalid options; see --help")
	}
	if *Service {
		return RunService(*Path)
	}
	C, Err := ReadConfig(*Path)
	if Err != nil {
		return Err
	}
	if *Check {
		fmt.Println("TURN configuration valid")
		return nil
	}
	Stop := make(chan os.Signal, 1)
	signal.Notify(Stop, os.Interrupt, syscall.SIGTERM)
	defer signal.Stop(Stop)
	Server, Err := StartTURN(&C)
	if Err != nil {
		return Err
	}
	log.Print("TURN ready")
	<-Stop
	return Server.Close()
}

func main() {
	if Err := Run(); Err != nil {
		log.Print(Err)
		os.Exit(1)
	}
}
