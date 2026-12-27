package androiddns

import (
	"bufio"
	"context"
	"encoding/base64"
	"errors"
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"net/http/httptest"
	"net/netip"
	"net/url"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

// All outbound lookups and all outbound dials use synthetic fixtures.
// All TCP peers in the tests are loopback-only.
func mockConfig() settings {
	lookup := func(context.Context, string, string) ([]netip.Addr, error) {
		return []netip.Addr{netip.MustParseAddr("203.0.113.1"), netip.MustParseAddr("1.2.3.4")}, nil
	}
	dial := func(context.Context, string, string) (net.Conn, error) {
		return nil, errors.New("mock unavailable")
	}
	return settings{lookup: lookup, dial: dial, header: time.Second, connect: time.Second, idle: time.Second}
}
func mockStart(t *testing.T, cfg settings) *Adapter {
	t.Helper()
	a, err := start(cfg)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { a.Close() })
	return a
}
func endpoint(t *testing.T, a *Adapter) (string, string) {
	t.Helper()
	u, err := url.Parse(a.URL())
	if err != nil || u.Hostname() != "127.0.0.1" || u.Scheme != "http" || u.Port() == "" || u.User == nil {
		t.Fatal("invalid local URL")
	}
	p, has := u.User.Password()
	if !has || len(p) < 40 || u.User.Username() != "codex" {
		t.Fatal("missing process capability")
	}
	return u.Host, "Basic " + base64.StdEncoding.EncodeToString([]byte(u.User.Username()+":"+p))
}
func local(t *testing.T, a *Adapter) net.Conn {
	t.Helper()
	address, _ := endpoint(t, a)
	c, err := net.DialTimeout("tcp4", address, time.Second)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { c.Close() })
	c.SetDeadline(time.Now().Add(2 * time.Second))
	return c
}
func connect(host, auth string) string {
	return "CONNECT " + host + " HTTP/1.1\r\nHost: " + host + "\r\nProxy-Authorization: " + auth + "\r\n\r\n"
}
func readStatus(t *testing.T, c net.Conn, req string, code int) *bufio.Reader {
	t.Helper()
	if _, err := io.WriteString(c, req); err != nil {
		t.Fatal(err)
	}
	r := bufio.NewReader(c)
	status, err := r.ReadString('\n')
	if err != nil || !strings.HasPrefix(status, fmt.Sprintf("HTTP/1.1 %d ", code)) {
		t.Fatalf("expected %d, got %q (%v)", code, status, err)
	}
	for {
		line, err := r.ReadString('\n')
		if err != nil {
			t.Fatal(err)
		}
		if line == "\r\n" {
			break
		}
	}
	return r
}

func TestRustClientHeadersAndOpaqueBytes(t *testing.T) {
	for _, host := range []string{"auth.openai.com", "api.openai.com", "chatgpt.com"} {
		for _, client := range []string{"hyper", "tungstenite"} {
			t.Run(host+"/"+client, func(t *testing.T) {
				cfg := mockConfig()
				target := host + ":443"
				cfg.lookup = func(ctx context.Context, network, name string) ([]netip.Addr, error) {
					if name != host || network != "ip" {
						t.Error("wrong DNS lookup")
					}
					return []netip.Addr{netip.MustParseAddr("::ffff:1.2.3.4")}, nil
				}
				app, peer := net.Pipe()
				defer peer.Close()
				cfg.dial = func(ctx context.Context, network, address string) (net.Conn, error) {
					if network != "tcp" || address != "1.2.3.4:443" {
						t.Error("dial was not pinned")
					}
					return app, nil
				}
				a := mockStart(t, cfg)
				c := local(t, a)
				_, auth := endpoint(t, a)
				line := connect(target, auth)
				if client == "tungstenite" {
					line = strings.Replace(line, "Proxy-Authorization:", "Proxy-Connection: Keep-Alive\r\nProxy-Authorization:", 1)
				}
				const outbound = "\x16\x03\x01\x00\x05a\x00c\xffz"
				const inbound = "\x17\x03\x03\x00\x04\x00\xff\x17\x04"
				// Exercise headers arriving fragmented, then TCP coalescing.
				if _, err := io.WriteString(c, line[:10]); err != nil {
					t.Fatal(err)
				}
				reply := readStatus(t, c, line[10:]+outbound, 200)
				peer.SetDeadline(time.Now().Add(time.Second))
				buf := make([]byte, len(outbound))
				if _, err := io.ReadFull(peer, buf); err != nil || string(buf) != outbound {
					t.Fatal("header leak or damaged client data", err)
				}
				if _, err := io.WriteString(peer, inbound); err != nil {
					t.Fatal(err)
				}
				buf = make([]byte, len(inbound))
				if _, err := io.ReadFull(reply, buf); err != nil || string(buf) != inbound {
					t.Fatal("damaged return data", err)
				}
			})
		}
	}
}

func TestRefuseBeforeLookup(t *testing.T) {
	var lookups atomic.Int32
	cfg := mockConfig()
	cfg.lookup = func(context.Context, string, string) ([]netip.Addr, error) { lookups.Add(1); return nil, nil }
	a := mockStart(t, cfg)
	other := mockStart(t, cfg)
	_, auth := endpoint(t, a)
	_, wrong := endpoint(t, other)
	if auth == wrong {
		t.Fatal("capability reused between listeners")
	}
	host := "api.openai.com:443"
	good := connect(host, auth)
	run := func(req string, code int) {
		t.Helper()
		c := local(t, a)
		defer c.Close()
		readStatus(t, c, req, code)
	}
	for _, bad := range []string{"api.openai.com", "api.openai.com.:443", "api.openai.com:80", "api.openai.com:0443", "api.openai.com:443/", "api.openai.com:443@bad.invalid:443", "https://api.openai.com:443", "api.openai.com.bad.invalid:443", "chat.openai.com:443", "auth.openai.com%00:443", "www.chatgpt.com:443", "127.0.0.1:443", "[::1]:443", "@chatgpt.com:443"} {
		run(connect(bad, auth), 403)
	}
	run(connect(host, wrong), 407)
	run(strings.Replace(good, "Proxy-Authorization: "+auth+"\r\n", "", 1), 407)
	for _, bad := range []string{
		strings.Replace(good, "Host: "+host, "Host: chatgpt.com:443", 1),
		strings.Replace(good, "Host: "+host+"\r\n", "", 1),
		strings.Replace(good, "CONNECT", "GET", 1),
		strings.Replace(good, "1.1", "1.0", 1),
		strings.ReplaceAll(good, "\r\n", "\n"),
		strings.Replace(good, "Host:", " Host:", 1),
		strings.Replace(good, "Host:", "Host : ", 1),
		strings.Replace(good, "Host:", "User-Agent: bad\x00\r\nHost:", 1),
		strings.Replace(good, "Host:", "Host: "+host+"\r\nHost:", 1),
		strings.Replace(good, "Host:", "Proxy-Authorization: "+auth+"\r\nHost:", 1),
		strings.Replace(good, "Host:", "Transfer-Encoding: chunked\r\nHost:", 1),
		strings.Replace(good, "Host:", "Content-Length: 1\r\nHost:", 1),
		strings.Replace(good, "Host:", strings.Repeat("User-Agent: fake\r\n", 14)+"Host:", 1),
		strings.Replace(good, "Host:", "User-Agent: "+strings.Repeat("x", maxHeader-18)+"\r\nHost:", 1),
	} {
		run(bad, 400)
	}
	if lookups.Load() != 0 {
		t.Fatal("invalid requests reached DNS")
	}
}

func TestReservedAndMixedDNS(t *testing.T) {
	cfg := mockConfig()
	denied := []netip.Addr{{}}
	for _, s := range []string{"0.0.0.0", "0.1.1.1", "127.0.0.1", "10.0.0.1", "100.64.33.1", "169.254.169.254", "172.16.0.2", "192.168.3.4", "192.0.2.1", "198.18.1.3", "224.2.3.4", "240.1.1.1", "255.255.255.255", "::1", "::", "::ffff:127.0.0.1", "fc00::3", "fe80::1%lo", "ff02::1", "2001:db8::1", "2002:7f00:1::", "64:ff9b::a00:1"} {
		denied = append(denied, netip.MustParseAddr(s))
	}
	var lookups, tries atomic.Int32
	cfg.lookup = func(context.Context, string, string) ([]netip.Addr, error) {
		if lookups.Add(1) == 1 {
			return denied, nil
		}
		return append(denied, netip.MustParseAddr("2001:4860::1"), netip.MustParseAddr("2001:4860::1"), netip.MustParseAddr("1.2.3.4")), nil
	}
	cfg.dial = func(ctx context.Context, network, address string) (net.Conn, error) {
		i := tries.Add(1)
		if i == 1 && address == "[2001:4860::1]:443" {
			return nil, errors.New("synthetic IPv6 failure")
		}
		if i != 2 || address != "1.2.3.4:443" {
			t.Error("unapproved address attempted")
		}
		return nil, errors.New("mock unavailable")
	}
	a := mockStart(t, cfg)
	_, auth := endpoint(t, a)
	for range 2 {
		readStatus(t, local(t, a), connect("auth.openai.com:443", auth), 502)
	}
	if lookups.Load() != 2 || tries.Load() != 2 {
		t.Fatal("unexpected DNS or dial count")
	}
}

func TestConcurrentClose(t *testing.T) {
	cfg := mockConfig()
	active := make(chan struct{})
	cfg.lookup = func(ctx context.Context, network, host string) ([]netip.Addr, error) {
		close(active)
		<-ctx.Done()
		return nil, ctx.Err()
	}
	a := mockStart(t, cfg)
	addr, auth := endpoint(t, a)
	slow := local(t, a)
	io.WriteString(slow, "CONNECT ")
	c := local(t, a)
	io.WriteString(c, connect("chatgpt.com:443", auth))
	select {
	case <-active:
	case <-time.After(time.Second):
		t.Fatal("lookup did not begin")
	}
	closed := make(chan struct{})
	go func() {
		var wg sync.WaitGroup
		for range 5 {
			wg.Add(1)
			go func() { defer wg.Done(); a.Close() }()
		}
		wg.Wait()
		close(closed)
	}()
	select {
	case <-closed:
	case <-time.After(time.Second):
		t.Fatal("handlers did not stop")
	}
	if c, err := net.DialTimeout("tcp4", addr, 250*time.Millisecond); err == nil {
		c.Close()
		t.Fatal("listener survived shutdown")
	}
}

func TestTunnelsCloseOnIdleAndShutdown(t *testing.T) {
	for _, forced := range []bool{false, true} {
		cfg := mockConfig()
		if !forced {
			cfg.idle = 40 * time.Millisecond
		}
		u, peer := net.Pipe()
		cfg.dial = func(context.Context, string, string) (net.Conn, error) { return u, nil }
		a := mockStart(t, cfg)
		_, auth := endpoint(t, a)
		c := local(t, a)
		readStatus(t, c, connect("api.openai.com:443", auth), 200)
		if forced {
			a.Close()
		}
		for _, conn := range []net.Conn{c, peer} {
			conn.SetReadDeadline(time.Now().Add(time.Second))
			if _, err := conn.Read(make([]byte, 1)); err != io.EOF {
				t.Fatal("tunnel did not close", err)
			}
		}
		peer.Close()
	}
}

func TestLimitsBeforeAdmissionAndCancellation(t *testing.T) {
	var count atomic.Int32
	cfg := mockConfig()
	cfg.connect = 5 * time.Second
	entered := make(chan struct{}, maxTunnels+1)
	cfg.lookup = func(ctx context.Context, network, host string) ([]netip.Addr, error) {
		count.Add(1)
		entered <- struct{}{}
		<-ctx.Done()
		return nil, ctx.Err()
	}
	a := mockStart(t, cfg)
	_, auth := endpoint(t, a)
	req := connect("auth.openai.com:443", auth)
	for range maxTunnels {
		c := local(t, a)
		if _, err := io.WriteString(c, req); err != nil {
			t.Fatal(err)
		}
		select {
		case <-entered:
		case <-time.After(time.Second):
			t.Fatal("not admitted")
		}
	}
	c := local(t, a)
	io.WriteString(c, req)
	c.SetReadDeadline(time.Now().Add(time.Second))
	_, err := c.Read(make([]byte, 1))
	if err == nil || count.Load() != maxTunnels {
		t.Fatal("admission limit not enforced")
	}
	if ne, ok := err.(net.Error); ok && ne.Timeout() {
		t.Fatal("extra connection was not closed promptly")
	}
}

func TestHeaderAndConnectionDeadlines(t *testing.T) {
	cfg := mockConfig()
	cfg.header = 50 * time.Millisecond
	cfg.connect = 50 * time.Millisecond
	cfg.dial = func(ctx context.Context, network, address string) (net.Conn, error) {
		<-ctx.Done()
		return nil, ctx.Err()
	}
	a := mockStart(t, cfg)
	_, auth := endpoint(t, a)
	c := local(t, a)
	io.WriteString(c, "CONNECT chatgpt.com:443 HTTP/1.1\r\n")
	c.SetReadDeadline(time.Now().Add(time.Second))
	_, err := io.ReadAll(c)
	if ne, ok := err.(net.Error); ok && ne.Timeout() {
		t.Fatal("stalled header")
	}
	readStatus(t, local(t, a), connect("auth.openai.com:443", auth), 502)
}

func TestTLSRemainsBetweenClientAndMock(t *testing.T) {
	var requests atomic.Int32
	origin := httptest.NewUnstartedServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.TLS == nil || r.Header.Get("Proxy-Authorization") != "" || r.Host != "api.openai.com" {
			t.Error("unexpected request at synthetic origin")
		}
		requests.Add(1)
		io.WriteString(w, "ok")
	}))
	origin.Config.ErrorLog = log.New(io.Discard, "", 0)
	origin.StartTLS()
	defer origin.Close()
	cfg := mockConfig()
	cfg.dial = func(ctx context.Context, network, address string) (net.Conn, error) {
		if address != "1.2.3.4:443" {
			t.Error("wrong mock endpoint")
		}
		var d net.Dialer
		return d.DialContext(ctx, "tcp", origin.Listener.Addr().String())
	}
	a := mockStart(t, cfg)
	proxyURL, err := url.Parse(a.URL())
	if err != nil {
		t.Fatal("invalid proxy URL")
	}
	// Use only the httptest certificate's loopback identity in this client.
	// The adapter and the production client do not install or replace roots.
	tc := origin.Client().Transport.(*http.Transport).TLSClientConfig.Clone()
	tc.ServerName = "127.0.0.1"
	if tc.InsecureSkipVerify {
		t.Fatal("mock verification disabled")
	}
	tr := &http.Transport{
		Proxy:             http.ProxyURL(proxyURL),
		TLSClientConfig:   tc,
		DisableKeepAlives: true,
		DialContext: func(ctx context.Context, network, addr string) (net.Conn, error) {
			if addr != proxyURL.Host {
				return nil, errors.New("non-loopback connection refused by fixture")
			}
			var d net.Dialer
			return d.DialContext(ctx, network, addr)
		},
	}
	defer tr.CloseIdleConnections()
	cl := &http.Client{Transport: tr, Timeout: 2 * time.Second}
	resp, err := cl.Get("https://api.openai.com/")
	if err != nil {
		t.Fatal(err)
	}
	body, err := io.ReadAll(resp.Body)
	resp.Body.Close()
	if err != nil || string(body) != "ok" {
		t.Fatal("opaque TLS transfer failed")
	}
	wrong := tr.Clone()
	wrong.TLSClientConfig.ServerName = "wrong.invalid"
	defer wrong.CloseIdleConnections()
	bad := &http.Client{Transport: wrong, Timeout: 2 * time.Second}
	resp, err = bad.Get("https://api.openai.com/")
	if err == nil {
		resp.Body.Close()
		t.Fatal("wrong TLS identity was accepted")
	}
	if requests.Load() != 1 {
		t.Fatal("unexpected application requests")
	}
}
