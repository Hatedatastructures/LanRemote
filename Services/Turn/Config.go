package main

import (
	"bufio"
	"bytes"
	"errors"
	"fmt"
	"io"
	"net/netip"
	"os"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
)

const Realm = "lanremote"

var DeviceID = regexp.MustCompile("^[0-9a-f]{64}$")

type Config struct {
	Bind, Public                                             netip.Addr
	Udp, Tcp, First, Last, Mbps, Connections, PerDevice, Ttl int
	Secret                                                   []byte
	DeviceFile                                               string
}

func ReadSmall(Path string, Limit int64) ([]byte, error) {
	F, Err := os.Open(Path)
	if Err != nil {
		return nil, Err
	}
	defer F.Close()
	B, Err := io.ReadAll(io.LimitReader(F, Limit+1))
	if int64(len(B)) > Limit {
		return nil, errors.New("file exceeds size limit")
	}
	return B, Err
}

func ReadConfig(Path string) (Config, error) {
	var C Config
	Data, Err := ReadSmall(Path, 16384)
	if Err != nil {
		return C, Err
	}
	Values := map[string]string{}
	Lines := bufio.NewScanner(bytes.NewReader(Data))
	for Lines.Scan() {
		Line := strings.TrimSpace(Lines.Text())
		if Line == "" || strings.HasPrefix(Line, "#") {
			continue
		}
		K, V, Ok := strings.Cut(Line, "=")
		K, V = strings.TrimSpace(K), strings.TrimSpace(V)
		if !Ok || K == "" || V == "" || Values[K] != "" {
			return C, errors.New("invalid or duplicate TURN configuration entry")
		}
		Values[K] = V
	}
	if Err := Lines.Err(); Err != nil {
		return C, Err
	}
	Take := func(K string) string { V := Values[K]; delete(Values, K); return V }
	C.Bind, Err = netip.ParseAddr(Take("listen_ip"))
	if Err != nil || !C.Bind.Is4() || C.Bind.IsMulticast() {
		return C, errors.New("invalid listen_ip")
	}
	C.Public, Err = netip.ParseAddr(Take("public_ip"))
	if Err != nil || !C.Public.Is4() || !(C.Public.IsGlobalUnicast() || C.Public.IsLoopback() && C.Bind.IsLoopback()) {
		return C, errors.New("invalid public_ip")
	}
	for _, S := range []struct {
		K        string
		Dst      *int
		Min, Max int
	}{
		{"udp_port", &C.Udp, 1, 65535}, {"turn_tcp_port", &C.Tcp, 1, 65535},
		{"min_port", &C.First, 1024, 65535}, {"max_port", &C.Last, 1024, 65535},
		{"max_mbps", &C.Mbps, 0, 100000}, {"max_connections", &C.Connections, 1, 4096},
		{"user_quota", &C.PerDevice, 1, 4096}, {"credential_ttl", &C.Ttl, 1, 86400},
	} {
		N, Err := strconv.Atoi(Take(S.K))
		if Err != nil || N < S.Min || N > S.Max {
			return C, fmt.Errorf("invalid %s", S.K)
		}
		*S.Dst = N
	}
	if C.First > C.Last || C.Last-C.First+1 > 16384 || C.PerDevice > C.Connections || (C.First <= C.Udp && C.Udp <= C.Last) {
		return C, errors.New("invalid relay port range or quota")
	}
	Resolve := func(S string) string {
		if filepath.IsAbs(S) {
			return S
		}
		return filepath.Join(filepath.Dir(Path), S)
	}
	B, Err := ReadSmall(Resolve(Take("turn_secret_file")), 512)
	if Err != nil {
		return C, errors.New("cannot read TURN secret file")
	}
	C.Secret = bytes.TrimSpace(B)
	if len(C.Secret) < 32 || bytes.IndexFunc(C.Secret, func(R rune) bool { return R < 33 || R > 126 }) >= 0 {
		return C, errors.New("invalid TURN secret file")
	}
	C.DeviceFile = Resolve(Take("devices"))
	if _, Err := C.Admitted(""); Err != nil {
		return C, Err
	}
	if len(Values) != 0 {
		return C, errors.New("unknown TURN configuration key")
	}
	return C, nil
}

// Admission is checked when credentials are used. Existing installations can add
// a device without restarting the relay or interrupting another allocation.
func (C *Config) Admitted(Id string) (bool, error) {
	Data, Err := ReadSmall(C.DeviceFile, 1<<20)
	if Err != nil {
		return false, errors.New("cannot read device allowlist")
	}
	Allowed := false
	for _, Line := range strings.Split(string(Data), "\n") {
		Entry := strings.ToLower(strings.TrimSpace(Line))
		if Entry == "" || strings.HasPrefix(Entry, "#") {
			continue
		}
		if !DeviceID.MatchString(Entry) {
			return false, errors.New("invalid device allowlist entry")
		}
		if Entry == Id {
			Allowed = true
		}
	}
	return Allowed, nil
}
