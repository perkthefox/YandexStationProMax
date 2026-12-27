// Package androiddns supplies an authenticated loopback CONNECT endpoint for the
// unmodified Linux app-server on Android. Build the adapter for Android with
// cgo enabled so Go's default lookup uses Bionic. TLS belongs to the client.
package androiddns

import (
	"bufio"
	"bytes"
	"context"
	"crypto/rand"
	"crypto/subtle"
	"encoding/base64"
	"errors"
	"io"
	"net"
	"net/netip"
	"strings"
	"sync"
	"time"
)

const maxHeader = 8192
const maxTunnels = 16

type dialFunc func(context.Context, string, string) (net.Conn, error)
type lookupFunc func(context.Context, string, string) ([]netip.Addr, error)

type settings struct {
	lookup                lookupFunc
	dial                  dialFunc
	header, connect, idle time.Duration
}

type Adapter struct {
	l          net.Listener
	cfg        settings
	url        string
	credential []byte
	stop       context.CancelFunc
	once       sync.Once
	done       chan struct{}
}

// Start creates a new, independent listener and a random capability for its
// owner. Its URL must only be given to the child process via HTTPS_PROXY.
func Start() (*Adapter, error) {
	var d net.Dialer
	var resolver net.Resolver
	return start(settings{
		lookup:  resolver.LookupNetIP,
		dial:    d.DialContext,
		header:  4 * time.Second,
		connect: 10 * time.Second,
		idle:    3 * time.Minute,
	})
}

func start(cfg settings) (*Adapter, error) {
	var b [32]byte
	if _, err := rand.Read(b[:]); err != nil {
		return nil, err
	}
	credential := "codex:" + base64.RawURLEncoding.EncodeToString(b[:])
	l, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		return nil, err
	}
	ctx, stop := context.WithCancel(context.Background())
	a := &Adapter{
		l:          l,
		cfg:        cfg,
		url:        "http://" + credential + "@" + l.Addr().String(),
		credential: []byte("Basic " + base64.StdEncoding.EncodeToString([]byte(credential))),
		stop:       stop,
		done:       make(chan struct{}),
	}
	go a.serve(ctx)
	return a, nil
}

// URL includes an ephemeral password. Never log it or put it in argv.
func (a *Adapter) URL() string { return a.url }

// Close cancels pending name lookups and connects, closes live tunnels and
// waits for handlers. It is safe to call concurrently and more than once.
func (a *Adapter) Close() error {
	a.once.Do(a.shutdown)
	<-a.done
	return nil
}

func (a *Adapter) shutdown() {
	a.stop()
	a.l.Close()
}

func (a *Adapter) serve(ctx context.Context) {
	var wg sync.WaitGroup
	slots := make(chan struct{}, maxTunnels)
	defer close(a.done)
	defer wg.Wait()
	defer a.once.Do(a.shutdown)
	for {
		c, err := a.l.Accept()
		if err != nil {
			return
		}
		select {
		case slots <- struct{}{}:
			wg.Add(1)
			go func() {
				defer wg.Done()
				defer func() { <-slots }()
				a.handle(ctx, c)
			}()
		default:
			c.Close()
		}
	}
}

// Read only CONNECT's ASCII preface. Preserve bytes buffered after the blank
// line for the tunnel. Reject ambiguous framing, duplicate authority and
// credentials, embedded user info, paths, noncanonical ports and host aliases.
func (a *Adapter) readTarget(r *bufio.Reader) (string, int) {
	remaining := maxHeader
	var authority string
	host, auth := false, false
	for i := 0; i <= 12; i++ {
		line, err := r.ReadSlice('\n')
		remaining -= len(line)
		if err != nil || remaining < 0 || !bytes.HasSuffix(line, []byte("\r\n")) {
			return "", 400
		}
		line = line[:len(line)-2]
		for _, c := range line {
			if c < 0x20 || c > 0x7e {
				return "", 400
			}
		}
		if i == 0 {
			method, rest, ok := strings.Cut(string(line), " ")
			target, version, ok2 := strings.Cut(rest, " ")
			if !ok || !ok2 || method != "CONNECT" || version != "HTTP/1.1" {
				return "", 400
			}
			switch target {
			case "auth.openai.com:443", "chatgpt.com:443", "api.openai.com:443":
				authority = target
			default:
				return "", 403
			}
			continue
		}
		if len(line) == 0 {
			if !host {
				return "", 400
			}
			if !auth {
				return "", 407
			}
			return strings.TrimSuffix(authority, ":443"), 200
		}
		k, v, ok := bytes.Cut(line, []byte(":"))
		if !ok {
			return "", 400
		}
		v = bytes.Trim(v, " ")
		switch strings.ToLower(string(k)) {
		case "host":
			if host || string(v) != authority {
				return "", 400
			}
			host = true
		case "proxy-authorization":
			if auth {
				return "", 400
			}
			if subtle.ConstantTimeCompare(v, a.credential) != 1 {
				return "", 407
			}
			auth = true
		case "connection", "proxy-connection":
			if !strings.EqualFold(string(v), "keep-alive") {
				return "", 400
			}
		case "user-agent":
			// hyper-util may send this. No CONNECT header is forwarded.
		default:
			return "", 400
		}
	}
	return "", 400
}

var reserved = []netip.Prefix{
	netip.MustParsePrefix("0.0.0.0/8"), netip.MustParsePrefix("100.64.0.0/10"),
	netip.MustParsePrefix("192.0.0.0/24"), netip.MustParsePrefix("192.0.2.0/24"),
	netip.MustParsePrefix("192.88.99.0/24"), netip.MustParsePrefix("198.18.0.0/15"),
	netip.MustParsePrefix("198.51.100.0/24"), netip.MustParsePrefix("203.0.113.0/24"),
	netip.MustParsePrefix("240.0.0.0/4"), netip.MustParsePrefix("2001::/23"),
	netip.MustParsePrefix("2001:db8::/32"), netip.MustParsePrefix("2002::/16"),
	netip.MustParsePrefix("3fff::/20"),
}

func public(ip netip.Addr) bool {
	if !ip.IsGlobalUnicast() || ip.IsPrivate() || ip.Zone() != "" {
		return false
	}
	if ip.Is6() && ip.As16()[0]&0xe0 != 0x20 {
		return false
	}
	for _, p := range reserved {
		if p.Contains(ip) {
			return false
		}
	}
	return true
}

func (a *Adapter) upstream(parent context.Context, host string) (net.Conn, error) {
	ctx, cancel := context.WithTimeout(parent, a.cfg.connect)
	defer cancel()
	ips, err := a.cfg.lookup(ctx, "ip", host)
	if err != nil {
		return nil, err
	}
	// Never re-resolve an approved address. This also keeps local IPs and
	// IPv4-mapped private destinations out of the outbound dial path.
	seen := make(map[netip.Addr]bool)
	for _, ip := range ips {
		if len(seen) >= 8 || ctx.Err() != nil {
			break
		}
		if ip.Zone() != "" {
			continue
		}
		ip = ip.Unmap()
		if !public(ip) || seen[ip] {
			continue
		}
		seen[ip] = true
		attempt, stop := context.WithTimeout(ctx, 2500*time.Millisecond)
		c, err := a.cfg.dial(attempt, "tcp", net.JoinHostPort(ip.String(), "443"))
		stop()
		if err == nil {
			if ctx.Err() == nil {
				return c, nil
			}
			c.Close()
			break
		}
	}
	return nil, errors.New("no available destination")
}

func reject(c net.Conn, status int) {
	msg := "400 Bad Request"
	switch status {
	case 403:
		msg = "403 Forbidden"
	case 407:
		msg = "407 Proxy Authentication Required\r\nProxy-Authenticate: Basic realm=\"local\""
	case 502:
		msg = "502 Bad Gateway"
	}
	_, _ = io.WriteString(c, "HTTP/1.1 "+msg+"\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
}

func (a *Adapter) handle(ctx context.Context, c net.Conn) {
	defer c.Close()
	stop := context.AfterFunc(ctx, func() { c.Close() })
	defer stop()
	if c.SetDeadline(time.Now().Add(a.cfg.header)) != nil {
		return
	}
	r := bufio.NewReaderSize(c, maxHeader)
	host, status := a.readTarget(r)
	if status != 200 {
		reject(c, status)
		return
	}
	if c.SetDeadline(time.Now().Add(a.cfg.connect+a.cfg.header)) != nil {
		return
	}
	u, err := a.upstream(ctx, host)
	if err != nil {
		reject(c, 502)
		return
	}
	defer u.Close()
	stopUp := context.AfterFunc(ctx, func() { u.Close() })
	defer stopUp()
	if _, err = io.WriteString(c, "HTTP/1.1 200 Connection Established\r\n\r\n"); err != nil {
		return
	}
	if c.SetDeadline(time.Time{}) != nil {
		return
	}
	// Either direction's progress keeps a tunnel alive. Shutdown and first
	// EOF close both sockets, releasing even a blocked peer write.
	closePair := func() { c.Close(); u.Close() }
	idle := time.AfterFunc(a.cfg.idle, closePair)
	defer idle.Stop()
	relay := func(dst net.Conn, src io.Reader) {
		defer closePair()
		buf := make([]byte, 16*1024)
		for {
			n, err := src.Read(buf)
			if n > 0 {
				if dst.SetWriteDeadline(time.Now().Add(20*time.Second)) != nil {
					return
				}
				if w, e := dst.Write(buf[:n]); e != nil || w != n {
					return
				}
				idle.Reset(a.cfg.idle)
			}
			if err != nil {
				return
			}
		}
	}
	done := make(chan struct{})
	go func() { defer close(done); relay(u, r) }()
	relay(c, u)
	<-done
}
