// Optional local Codex client. All credentials stay with the official
// app-server. The audio peer never receives credentials or a tool endpoint.
package main

import (
	"bufio"
	"context"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"encoding/json"
	"errors"
	"io"
	"net/http"
	"net/url"
	"os"
	"os/exec"
	"os/signal"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"syscall"
	"time"

	"github.com/pion/webrtc/v4"
	"golang.org/x/sys/unix"
	"station.local/rtpcm/androiddns"
	"station.local/rtpcm/voicebroker"
)

// An omitted prepareAt is a normal call. Reject zero, null, quoted numbers,
// fractions and overflows rather than silently starting an ordinary call.
type prepareMillis int64

func (m *prepareMillis) UnmarshalJSON(raw []byte) error {
	v, err := strconv.ParseInt(string(raw), 10, 64)
	if err != nil || v <= 0 {
		return protocol
	}
	*m = prepareMillis(v)
	return nil
}

type liveCommand struct {
	PrepareAt prepareMillis
	Cmd       string
	Model     string
	Prompt    string
	Tools     []voicebroker.Tool
	ID        uint64
	Text      string
	OK        bool
	Audio     []byte
}

type liveReply struct {
	Type      string            `json:"type"`
	ID        uint64            `json:"id,omitempty"`
	Tool      string            `json:"tool,omitempty"`
	Args      json.RawMessage   `json:"args,omitempty"`
	Text      string            `json:"text,omitempty"`
	Model     string            `json:"model,omitempty"`
	Confirmed bool              `json:"confirmed,omitempty"`
	Login     *bool             `json:"loggedIn,omitempty"`
	Audio     []byte            `json:"audio,omitempty"`
	URL       string            `json:"url,omitempty"`
	Code      string            `json:"code,omitempty"`
	Stats     map[string]uint64 `json:"stats,omitempty"`
}

// A capability handed to a single Codex thread. Never execute commands in
// this process. Correlation is private to the pipe and ends with the call.
type hostLink struct {
	hasInput  atomic.Bool
	mu        sync.Mutex
	seq       uint64
	responses map[uint64]chan liveCommand
	send      func(liveReply) bool
}

func (h *hostLink) tool(ctx context.Context, callID, name string, args json.RawMessage) (string, error) {
	if !h.hasInput.Load() || ctx.Err() != nil || callID == "" || name == "" || len(args) > 16<<10 || !json.Valid(args) {
		return "", protocol
	}
	h.mu.Lock()
	if h.responses == nil {
		h.responses = make(map[uint64]chan liveCommand)
	}
	if len(h.responses) >= 8 {
		h.mu.Unlock()
		return "", protocol
	}
	h.seq++
	id, ch := h.seq, make(chan liveCommand, 1)
	h.responses[id] = ch
	h.mu.Unlock()
	defer func() { h.mu.Lock(); delete(h.responses, id); h.mu.Unlock() }()
	if !h.hasInput.Load() || ctx.Err() != nil || !h.send(liveReply{Type: "tool", ID: id, Tool: name, Args: args}) {
		return "", protocol
	}
	timer := time.NewTimer(15 * time.Second)
	defer timer.Stop()
	select {
	case <-ctx.Done():
		return "", ctx.Err()
	case <-timer.C:
		return "", context.DeadlineExceeded
	case res := <-ch:
		if !res.OK || len(res.Text) > 32768 || ctx.Err() != nil {
			return "", protocol
		}
		return res.Text, nil
	}
}

func (h *hostLink) complete(cmd liveCommand) {
	if cmd.Cmd != "result" {
		return
	}
	h.mu.Lock()
	ch := h.responses[cmd.ID]
	if ch != nil {
		delete(h.responses, cmd.ID)
	}
	h.mu.Unlock()
	if ch != nil {
		ch <- cmd
	}
}

type callState struct {
	prepareAt prepareMillis
	activated bool
	model     string
	ready     bool
	accepted  bool
	connected bool
	open      bool
	confirmed bool
}

// Forward only documented dialogue fields. Never expose the session ID,
// the SDP answer, errors containing provider text, or backend context.
func (s *callState) receive(m message, send func(liveReply) bool) error {
	switch m.Type {
	case "state":
		if m.State == "connected" {
			s.connected = true
		}
		if m.State == "failed" || m.State == "closed" || m.State == "disconnected" {
			return protocol
		}
	case "error", "channel_closed":
		return protocol
	case "pcm":
		if s.ready && len(m.Audio) > 0 && !send(liveReply{Type: "pcm", Audio: m.Audio}) {
			return protocol
		}
	case "stats":
		if (s.prepareAt == 0 || s.ready) && !send(liveReply{Type: "stats", Stats: m.Stats}) {
			return protocol
		}
	case "open":
		if m.Label != channelLabel {
			return protocol
		}
		s.open = true
	case "event":
		var ev struct {
			Type    string
			Session *struct{ Model string }
			Item    struct{ Text string }
			Turn    struct {
				Role       string
				Transcript json.RawMessage
			}
		}
		if json.Unmarshal(m.Event, &ev) != nil {
			return protocol
		}
		switch ev.Type {
		case "session.started":
			if ev.Session == nil || (ev.Session.Model != "" && ev.Session.Model != s.model) {
				return protocol
			}
			s.accepted = true
			s.confirmed = ev.Session.Model == s.model
		case "input_transcript.added", "output_transcript.added":
			if s.ready && ev.Item.Text != "" && len(ev.Item.Text) <= 32768 {
				kind := "input"
				if ev.Type == "output_transcript.added" {
					kind = "output"
				}
				if !send(liveReply{Type: kind, Text: ev.Item.Text}) {
					return protocol
				}
			}
		case "turn.done":
			if s.ready && ev.Turn.Role == "user" && len(ev.Turn.Transcript) > 0 {
				var final string
				if json.Unmarshal(ev.Turn.Transcript, &final) == nil && len(final) > 0 && len(final) <= 8192 {
					if !send(liveReply{Type: "user_final", Text: final}) {
						return protocol
					}
				}
			}
			if s.ready && (ev.Turn.Role == "assistant" || ev.Turn.Role == "user") {
				if !send(liveReply{Type: "turn_end", Text: ev.Turn.Role}) {
					return protocol
				}
			}
		case "delegation.created", "delegation.context.appended":
			if s.ready && !send(liveReply{Type: ev.Type}) {
				return protocol
			}
		case "error", "session.ended":
			return protocol
		}
	}
	return s.signalReady(send)
}

func (s *callState) established() bool { return s.accepted && s.open && s.connected }

func (s *callState) signalReady(send func(liveReply) bool) error {
	if !s.ready && s.established() && (s.prepareAt == 0 || s.activated) {
		if !send(liveReply{Type: "ready", Model: s.model, Confirmed: s.confirmed}) {
			return protocol
		}
		s.ready = true
	}
	return nil
}

func (s *callState) input(p *peer, host *hostLink, audio []byte) bool {
	if !s.ready || !p.putPCM(audio) {
		return false
	}
	host.hasInput.Store(true)
	return true
}

func (s *callState) activate(stamp prepareMillis, send func(liveReply) bool) error {
	if s.prepareAt == 0 || s.prepareAt != stamp {
		return protocol
	}
	s.activated = true
	return s.signalReady(send)
}

// The deadline belongs to the original opt-in, not to the start of ICE.
// Preserve a monotonic deadline afterwards, even across a clock adjustment.
func (m prepareMillis) remaining(now time.Time) time.Duration {
	if m <= 0 || int64(m) > now.UnixMilli() {
		return 0
	}
	age := now.UnixMilli() - int64(m)
	if age >= 60000 {
		return 0
	}
	return time.Duration(60000-age)*time.Millisecond - time.Duration(now.Nanosecond()%1000000)
}

// Keep the destination directory and the published inode pinned so cleanup
// can't delete a new session's replacement merely because the path matches.
type readyStamp struct {
	directory int
	file      *os.File
	identity  unix.Stat_t
}

const stampName = "live-ready"

func (s *readyStamp) remove() {
	if s == nil || s.file == nil {
		return
	}
	var current unix.Stat_t
	if unix.Fstatat(s.directory, stampName, &current, unix.AT_SYMLINK_NOFOLLOW) == nil &&
		current.Dev == s.identity.Dev && current.Ino == s.identity.Ino {
		_ = unix.Unlinkat(s.directory, stampName, 0)
	}
	_ = s.file.Close()
	_ = unix.Close(s.directory)
	s.file = nil
}

const readDirectory = unix.O_RDONLY | unix.O_CLOEXEC | unix.O_NOFOLLOW | unix.O_DIRECTORY

func matchesRequest(fd int, stamp prepareMillis) bool {
	var st unix.Stat_t
	return stamp > 0 && unix.Fstatat(fd, "live-once", &st, unix.AT_SYMLINK_NOFOLLOW) == nil &&
		st.Mode&unix.S_IFMT == unix.S_IFREG && st.Mode&07777 == 0600 && st.Nlink == 1 &&
		st.Uid == uint32(os.Geteuid()) && time.Unix(st.Mtim.Sec, st.Mtim.Nsec).UnixMilli() == int64(stamp)
}

// Do not read credentials or marker contents. The parent owns consumption.
// Losing the marker is normal if the parent claimed it during negotiation.
func publishReady(profile string, stamp prepareMillis) *readyStamp {
	if !filepath.IsAbs(profile) || filepath.Clean(profile) != profile ||
		runtime.GOOS == "android" && !appProfile(profile) || stamp.remaining(time.Now()) <= 0 {
		return nil
	}
	parent := filepath.Dir(profile)
	app, err := unix.Open(filepath.Dir(parent), readDirectory, 0)
	if err != nil {
		return nil
	}
	defer unix.Close(app)
	opt, err := unix.Openat(app, filepath.Base(parent), readDirectory, 0)
	if err != nil {
		return nil
	}
	defer unix.Close(opt)
	if !matchesRequest(opt, stamp) {
		return nil
	}
	dir, err := unix.Openat(opt, filepath.Base(profile), readDirectory, 0)
	if err != nil {
		return nil
	}
	var st unix.Stat_t
	published := false
	defer func() {
		if !published {
			_ = unix.Close(dir)
		}
	}()
	if unix.Fstat(dir, &st) != nil || st.Uid != uint32(os.Geteuid()) || st.Mode&0077 != 0 {
		return nil
	}
	// An unexpected symlink, other owner, hard link or non-file is not ours to replace.
	err = unix.Fstatat(dir, stampName, &st, unix.AT_SYMLINK_NOFOLLOW)
	if err != unix.ENOENT && (err != nil || st.Mode&unix.S_IFMT != unix.S_IFREG ||
		st.Uid != uint32(os.Geteuid()) || st.Nlink != 1 || st.Mode&07777 != 0600) {
		return nil
	}
	tmp := ".live-ready-" + rand.Text()
	fd, err := unix.Openat(dir, tmp, unix.O_CREAT|unix.O_EXCL|unix.O_WRONLY|unix.O_NOFOLLOW|unix.O_CLOEXEC, 0600)
	if err != nil {
		return nil
	}
	f := os.NewFile(uintptr(fd), tmp)
	defer func() {
		if !published {
			_ = f.Close()
			_ = unix.Unlinkat(dir, tmp, 0)
		}
	}()
	text := strconv.FormatInt(int64(stamp), 10)
	if _, err = f.WriteString(text); err != nil || f.Chmod(0600) != nil || unix.Fstat(fd, &st) != nil ||
		!matchesRequest(opt, stamp) || unix.Renameat(dir, tmp, dir, stampName) != nil {
		return nil
	}
	published = true
	s := &readyStamp{directory: dir, file: f, identity: st}
	if !matchesRequest(opt, stamp) {
		s.remove()
		return nil
	}
	return s
}

func readCommands(ctx context.Context, r io.Reader, stop context.CancelFunc) <-chan liveCommand {
	out := make(chan liveCommand, 8)
	go func() {
		defer close(out)
		defer stop()
		scanner := bufio.NewScanner(r)
		scanner.Buffer(make([]byte, 8192), 512<<10)
		for scanner.Scan() {
			var c liveCommand
			if json.Unmarshal(scanner.Bytes(), &c) != nil || c.Cmd == "close" {
				return
			}
			select {
			case out <- c:
			case <-ctx.Done():
				return
			}
		}
	}()
	return out
}

// Closed vocabulary: never expose SDP, service messages, event contents or
// network addresses. Record failures before a concurrent activation can win
// the select race against a queued disconnect or server close.
func terminalLabel(m message) string {
	switch m.Type {
	case "state":
		switch m.State {
		case "failed":
			return "media_pc_failed"
		case "disconnected":
			return "media_pc_disconnected"
		case "closed":
			return "media_pc_closed"
		}
	case "channel_closed":
		return "media_dc_closed"
	case "error":
		switch m.Code {
		case "encode", "encoder_init":
			return "media_encode"
		case "decode", "decoder_init":
			return "media_decode"
		case "invalid_event":
			return "media_bad_event"
		case "unexpected_track":
			return "media_track"
		case "write_rtp":
			return "media_write_rtp"
		}
		return "media_peer_error"
	case "event":
		var e struct{ Type string }
		if json.Unmarshal(m.Event, &e) != nil {
			return "media_bad_event"
		}
		switch e.Type {
		case "error":
			return "media_service_error"
		case "session.ended":
			return "media_session_ended"
		}
	}
	return ""
}

// No probes or application traffic. A cached connected/open pair is not an
// adequate precondition for consuming an already-buffered user utterance.
func (p *peer) unavailable() string {
	if dc := p.dc.Load(); dc == nil || dc.ReadyState() != webrtc.DataChannelStateOpen {
		return "media_dc_unavailable"
	}
	if !p.active.Load() || p.pc.ConnectionState() != webrtc.PeerConnectionStateConnected {
		return "media_pc_unavailable"
	}
	ice := p.pc.ICEConnectionState()
	if ice != webrtc.ICEConnectionStateConnected && ice != webrtc.ICEConnectionStateCompleted {
		return "media_ice_unavailable"
	}
	sctp := p.pc.SCTP()
	if sctp == nil || sctp.State() != webrtc.SCTPTransportStateConnected {
		return "media_sctp_unavailable"
	}
	dtls := sctp.Transport()
	if dtls == nil || dtls.State() != webrtc.DTLSTransportStateConnected {
		return "media_dtls_unavailable"
	}
	return ""
}

func handleLive(ctx context.Context, stop context.CancelFunc, client *voicebroker.Client,
	commands <-chan liveCommand, host *hostLink, profile string) (result string) {
	headerTimer := time.NewTimer(8 * time.Second)
	defer headerTimer.Stop()
	var start liveCommand
	select {
	case start = <-commands:
	case <-ctx.Done():
		return ""
	case <-headerTimer.C:
		return "missing_start"
	}
	if start.Cmd != "start" || (start.Model != "gpt-live-1.1" && start.Model != "gpt-live-1.2" &&
		start.Model != "gpt-live-1.1-codex") || len(start.Prompt) > 16384 {
		return "bad_start"
	}
	s := callState{model: start.Model, prepareAt: start.PrepareAt}
	var waiting <-chan time.Time
	var deadline time.Time
	var prepared atomic.Bool
	var notice *readyStamp
	defer func() { notice.remove() }()
	if s.prepareAt != 0 {
		now := time.Now()
		remaining := s.prepareAt.remaining(now)
		if remaining <= 0 {
			return "prepare_expired"
		}
		deadline = now.Add(remaining)
		timer := time.NewTimer(remaining)
		defer timer.Stop()
		waiting = timer.C
		prepared.Store(true)
	}
	var terminal atomic.Pointer[string]
	defer func() {
		if fault := terminal.Load(); fault != nil && (result == "" || result == "call_closed" || result == "invalid_pcm") {
			result = *fault
		}
	}()
	events := make(chan message, 32)
	routed := &output{sink: func(m message) {
		// Never queue a private transcript, delegation or audio for delivery
		// after activation. ICE and session-control events still have to flow.
		if prepared.Load() && !setupMessage(m) {
			return
		}
		if m.Type != "pcm" && (m.Type != "event" || prepared.Load()) && terminal.Load() == nil {
			if label := terminalLabel(m); label != "" {
				terminal.CompareAndSwap(nil, &label)
			}
		}
		select {
		case <-ctx.Done():
		case events <- m:
		default:
			label := "media_queue_full"
			terminal.CompareAndSwap(nil, &label)
			stop() // bounded media queue, never replay a stale command
		}
	}}
	peer, err := makePeer(true, routed)
	if err != nil {
		return "media_setup"
	}
	peer.paused.Store(prepared.Load())
	defer peer.close()
	defer host.hasInput.Store(false)
	if peer.negotiate(command{Cmd: "offer"}) != nil {
		return "media_offer"
	}
	var offer message
	select {
	case offer = <-events:
	case <-ctx.Done():
		return ""
	}
	if offer.Type != "offer" || strings.Contains(offer.SDP, "a=candidate:") {
		return "bad_offer"
	}
	request := voicebroker.Call{Model: start.Model, SDP: offer.SDP, Prompt: start.Prompt, Tools: start.Tools, Execute: host.tool}
	setup, cancel := context.WithTimeout(ctx, 25*time.Second)
	defer cancel()
	type reply struct {
		answer string
		err    error
	}
	answers := make(chan reply, 1)
	go func() {
		answer, err := client.Start(setup, request)
		answers <- reply{answer, err}
	}()
	var opening <-chan time.Time
	var clientDone <-chan struct{}
	// Check state on both activation orders, only at the readiness boundary.
	send := func(r liveReply) bool {
		if r.Type == "ready" && start.PrepareAt != 0 {
			if ctx.Err() != nil || terminal.Load() != nil {
				return false
			}
			select {
			case <-clientDone:
				label := "call_closed"
				terminal.CompareAndSwap(nil, &label)
				return false
			default:
			}
			if label := peer.unavailable(); label != "" {
				terminal.CompareAndSwap(nil, &label)
				return false
			}
		}
		return host.send(r)
	}
	attempted := false
	for {
		select {
		case <-ctx.Done():
			return ""
		case <-clientDone:
			return "call_closed"
		case r := <-answers:
			cancel()
			answers = nil
			if r.err != nil {
				return voicebroker.FailureCode(r.err)
			}
			if peer.pc.SetRemoteDescription(webrtc.SessionDescription{Type: webrtc.SDPTypeAnswer, SDP: r.answer}) != nil {
				return "media_answer"
			}
			clientDone = client.Done()
			opening = time.After(12 * time.Second)
		case <-opening:
			if !s.established() {
				return "media_timeout"
			}
		case <-waiting:
			return "prepare_expired"
		case cmd, ok := <-commands:
			if !ok || ctx.Err() != nil {
				return ""
			}
			switch cmd.Cmd {
			case "activate":
				if waiting != nil && !time.Now().Before(deadline) {
					return "prepare_expired"
				}
				if s.activate(cmd.PrepareAt, send) != nil {
					if label := terminal.Load(); label != nil {
						return *label
					}
					return "bad_activation"
				}
				waiting = nil
			case "pcm":
				if !s.input(peer, host, cmd.Audio) {
					return "invalid_pcm"
				}
			case "stats":
				if start.PrepareAt == 0 || s.ready {
					peer.stats()
				}
			case "result":
				if host.hasInput.Load() {
					host.complete(cmd)
				}
			default:
				return "invalid_command"
			}
		case ev := <-events:
			if ctx.Err() != nil {
				return ""
			}
			if s.receive(ev, send) != nil {
				if label := terminalLabel(ev); label != "" {
					return label
				}
				if label := terminal.Load(); label != nil {
					return *label
				}
				switch ev.Type {
				case "open":
					return "media_bad_channel"
				case "event":
					return "media_event_schema"
				default:
					return "media_pipe"
				}
			}
		}
		if s.established() {
			opening = nil
			if waiting != nil && !attempted && terminal.Load() == nil {
				attempted = true
				notice = publishReady(profile, s.prepareAt)
			}
		}
		if s.activated && s.ready && prepared.Load() {
			notice.remove()
			prepared.Store(false)
			peer.paused.Store(false)
		}
	}
}

func setupMessage(m message) bool {
	switch m.Type {
	case "offer", "state", "open", "error", "channel_closed":
		return true
	case "event":
		var e struct{ Type string }
		return json.Unmarshal(m.Event, &e) != nil || e.Type == "session.started" || e.Type == "session.ended" || e.Type == "error"
	}
	return false
}

// Use a profile separate from the launcher and the working Realtime client.
// For a local developer check only, use the installed CLI's normal login.
func appConfig(dir string, desktop bool) (voicebroker.Config, func(), error) {
	var cfg voicebroker.Config
	var resolver *androiddns.Adapter
	if runtime.GOOS == "android" && (desktop || os.Geteuid() == 0) {
		return cfg, nil, protocol
	}
	if dir == "" || !filepath.IsAbs(dir) {
		return cfg, nil, protocol
	}
	if err := os.MkdirAll(dir, 0700); err != nil {
		return cfg, nil, err
	}
	st, err := os.Lstat(dir)
	if err != nil || !st.IsDir() || st.Mode().Perm()&0077 != 0 {
		return cfg, nil, protocol
	}
	scratch, err := os.MkdirTemp(dir, "tmp-")
	if err != nil {
		return cfg, nil, err
	}
	cleanup := func() {
		if resolver != nil {
			_ = resolver.Close()
		}
		_ = os.RemoveAll(scratch)
	}
	cfg.Dir = filepath.Join(scratch, "empty")
	if err = os.Mkdir(cfg.Dir, 0700); err != nil {
		cleanup()
		return cfg, nil, err
	}
	cfg.Env = []string{"TMPDIR=" + scratch}
	if desktop {
		cli := os.Getenv("STATION_CODEX_BIN")
		if cli == "" {
			cli, _ = exec.LookPath("codex")
		}
		cli, e := filepath.EvalSymlinks(cli)
		if e != nil || !filepath.IsAbs(cli) || filepath.Base(cli) != "codex" || os.Getenv("HOME") == "" {
			cleanup()
			return cfg, nil, protocol
		}
		// Never start a package manager shim with a restricted environment.
		// The native executable is required. No shell is involved.
		f, e := os.Open(cli)
		if e != nil {
			cleanup()
			return cfg, nil, protocol
		}
		var magic [4]byte
		_, e = io.ReadFull(f, magic[:])
		_ = f.Close()
		if e != nil || (string(magic[:]) != "\xcf\xfa\xed\xfe" && string(magic[:]) != "\x7fELF") {
			cleanup()
			return cfg, nil, protocol
		}
		cfg.Command = []string{cli, "app-server"}
		cfg.Env = append(cfg.Env, "HOME="+os.Getenv("HOME"), "PATH="+os.Getenv("PATH"))
		if os.Getenv("CODEX_HOME") != "" {
			cfg.Env = append(cfg.Env, "CODEX_HOME="+os.Getenv("CODEX_HOME"))
		}
	} else {
		bin, e := os.Executable()
		if e != nil {
			cleanup()
			return cfg, nil, e
		}
		cfg.Command = []string{filepath.Join(filepath.Dir(bin), "codex-app-server")}
		cfg.Env = append(cfg.Env, "HOME="+dir, "CODEX_HOME="+dir, "PATH=/system/bin:/usr/bin:/bin")
		if runtime.GOOS == "android" {
			resolver, e = androiddns.Start()
			if e != nil {
				cleanup()
				return cfg, nil, e
			}
			cfg.Env = append(cfg.Env, "HTTPS_PROXY="+resolver.URL(), "CODEX_CA_CERTIFICATE=/data/local/openstation/cacert.pem")
		}
	}
	return cfg, cleanup, nil
}

func codexMain(mode, dir string, desktop bool) int {
	ctx, terminate := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer terminate()
	ctx, stop := context.WithTimeout(ctx, 15*time.Minute)
	defer stop()
	var mu sync.Mutex
	encoder := json.NewEncoder(os.Stdout)
	send := func(msg liveReply) bool {
		mu.Lock()
		defer mu.Unlock()
		if encoder.Encode(msg) != nil {
			stop()
			return false
		}
		return true
	}
	fail := func(code string) int { send(liveReply{Type: "error", Code: code}); return 1 }
	if mode == "check" {
		if runtime.GOOS != "android" || os.Geteuid() == 0 || desktop {
			return fail("android_only")
		}
		stats, err := checkNetwork(ctx)
		if err != nil {
			return fail("network_check_failed")
		}
		send(liveReply{Type: "network", Stats: stats})
		return 0
	}
	if mode != "status" && mode != "login" && mode != "call" {
		return fail("unknown_mode")
	}
	if mode == "login" {
		st, err := os.Stdout.Stat()
		if err != nil || runtime.GOOS != "android" || desktop || os.Geteuid() < 10000 || os.Geteuid() > 19999 ||
			st.Mode()&os.ModeNamedPipe == 0 || !appProfile(dir) {
			return fail("login_requires_tv")
		}
		go func() { _, _ = io.Copy(io.Discard, os.Stdin); stop() }()
	}
	cfg, cleanup, err := appConfig(dir, desktop)
	if err != nil {
		return fail("invalid_profile")
	}
	defer cleanup()
	client, err := voicebroker.New(ctx, cfg)
	if err != nil {
		return fail("server_unavailable")
	}
	defer client.Close()
	// Each operation checks its own account. LoginDevice checks the
	// existing account and verifies a new login. Start validates ChatGPT
	// immediately before thread/start, even for a prepared connection.
	if mode == "login" {
		err = client.LoginDevice(ctx, func(address, code string) {
			send(liveReply{Type: "login", URL: address, Code: code})
		})
		if err != nil {
			return fail("login_failed")
		}
		logged := true
		send(liveReply{Type: "status", Login: &logged})
		return 0
	}
	if mode == "status" {
		logged, err := client.LoggedIn(ctx)
		if err != nil {
			return fail("account_check_failed")
		}
		send(liveReply{Type: "status", Login: &logged})
		return 0
	}
	// End the call if the parent closes the pipe. A tool cannot survive
	// this session or be resubmitted to another voice provider.
	link := hostLink{send: send}
	callContext, stopCall := context.WithCancel(ctx)
	defer stopCall()
	result := handleLive(callContext, stopCall, client, readCommands(callContext, os.Stdin, stopCall), &link, dir)
	finish, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	_ = client.Stop(finish)
	if result != "" && !errors.Is(ctx.Err(), context.Canceled) {
		return fail(result)
	}
	return 0
}

func appProfile(path string) bool {
	switch filepath.Clean(path) {
	case "/data/user/0/com.perkthefox.station.live/no_backup/codex", "/data/data/com.perkthefox.station.live/no_backup/codex":
		return true
	}
	return false
}

// A credential-free TLS diagnostic for the Android resolver. HTTP errors
// (including 401) still prove that the peer's certificate was verified.
func checkNetwork(parent context.Context) (map[string]uint64, error) {
	adapter, err := androiddns.Start()
	if err != nil {
		return nil, err
	}
	defer adapter.Close()
	proxy, err := url.Parse(adapter.URL())
	if err != nil {
		return nil, err
	}
	certs, err := os.ReadFile("/data/local/openstation/cacert.pem")
	roots := x509.NewCertPool()
	if err != nil || !roots.AppendCertsFromPEM(certs) {
		return nil, protocol
	}
	conn := &http.Transport{Proxy: http.ProxyURL(proxy), TLSClientConfig: &tls.Config{RootCAs: roots, MinVersion: tls.VersionTLS12}}
	defer conn.CloseIdleConnections()
	cl := &http.Client{Transport: conn, Timeout: 6 * time.Second, CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }}
	out := map[string]uint64{}
	for name, host := range map[string]string{"auth": "auth.openai.com", "chat": "chatgpt.com", "media": "api.openai.com"} {
		out[name] = 0
		req, err := http.NewRequestWithContext(parent, http.MethodHead, "https://"+host+"/", nil)
		if err != nil {
			return nil, err
		}
		res, err := cl.Do(req)
		if err != nil {
			continue
		}
		out[name] = uint64(res.StatusCode)
		_ = res.Body.Close()
	}
	return out, nil
}
