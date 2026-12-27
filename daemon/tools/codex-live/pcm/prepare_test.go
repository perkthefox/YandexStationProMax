package main

import (
	"context"
	"encoding/json"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
	"time"

	"github.com/pion/webrtc/v4"
)

func TestPrepareField(t *testing.T) {
	for _, bad := range []string{"0", "-1", "null", "1.5", "true", "\"42\"", "9223372036854775808"} {
		var c liveCommand
		if json.Unmarshal([]byte(`{"cmd":"start","prepareAt":`+bad+`}`), &c) == nil {
			t.Errorf("bad prepareAt %s", bad)
		}
	}
	for _, cmd := range []string{"start", "activate"} {
		var c liveCommand
		if json.Unmarshal([]byte(`{"cmd":"`+cmd+`","prepareAt":1800000000123}`), &c) != nil || c.PrepareAt != 1800000000123 {
			t.Fatal(cmd)
		}
	}
}

func TestPreparationDeadline(t *testing.T) {
	base := time.UnixMilli(1800000000123)
	stamp := prepareMillis(base.UnixMilli())
	for _, c := range []struct{ age, expected time.Duration }{
		{-time.Millisecond, 0}, {0, time.Minute}, {8 * time.Second, 52 * time.Second},
		{59999 * time.Millisecond, time.Millisecond}, {time.Minute, 0}, {61 * time.Second, 0},
	} {
		if stamp.remaining(base.Add(c.age)) != c.expected {
			t.Errorf("age %v", c.age)
		}
	}
	if stamp.remaining(base.Add(time.Minute-time.Nanosecond)) != time.Nanosecond {
		t.Fatal("rounded deadline")
	}
}

func TestPreparedOrderAndGates(t *testing.T) {
	control := []message{
		{Type: "state", State: "connected"},
		{Type: "open", Label: channelLabel},
		{Type: "event", Event: json.RawMessage(`{"type":"session.started","session":{"model":"gpt-live-1.2"}}`)},
	}
	blocked := []message{
		{Type: "pcm", Audio: []byte{1, 2}}, {Type: "stats"},
		{Type: "event", Event: json.RawMessage(`{"type":"output_transcript.added","item":{"text":"synthetic"}}`)},
		{Type: "event", Event: json.RawMessage(`{"type":"input_transcript.added","item":{"text":"synthetic"}}`)},
		{Type: "event", Event: json.RawMessage(`{"type":"turn.done","turn":{"role":"user","transcript":"synthetic"}}`)},
		{Type: "event", Event: json.RawMessage(`{"type":"delegation.created"}`)},
	}
	for _, order := range [][3]int{{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}} {
		for activation := 0; activation <= 3; activation++ {
			s := callState{model: "gpt-live-1.2", prepareAt: 77}
			var output []liveReply
			send := func(r liveReply) bool { output = append(output, r); return true }
			if s.activate(78, send) == nil || s.activated {
				t.Fatal("wrong key")
			}
			for i := 0; i <= 3; i++ {
				for _, ev := range blocked {
					if setupMessage(ev) || s.receive(ev, send) != nil || len(output) != 0 {
						t.Fatal("early release", order, activation, i)
					}
				}
				if i == activation {
					if s.activate(77, send) != nil {
						t.Fatal("activate")
					}
				} else {
					j := i
					if i > activation {
						j--
					}
					ev := control[order[j]]
					if !setupMessage(ev) || s.receive(ev, send) != nil {
						t.Fatal("setup event")
					}
				}
				if (i == 3) != s.ready {
					t.Fatal("readiness", order, activation, i)
				}
			}
			if s.activate(77, send) != nil || s.receive(control[2], send) != nil || len(output) != 1 || output[0].Type != "ready" || !output[0].Confirmed {
				t.Fatal("duplicate readiness")
			}
			if s.receive(blocked[2], send) != nil || len(output) != 2 || output[1].Type != "output" {
				t.Fatal("missing release")
			}
		}
	}
}

func TestNoToolsUntilParentPCM(t *testing.T) {
	for _, stamp := range []prepareMillis{0, 99} {
		ctx, cancel := context.WithCancel(context.Background())
		posted := 0
		h := hostLink{send: func(r liveReply) bool { posted++; return false }}
		p := &peer{}
		p.active.Store(true)
		s := callState{prepareAt: stamp}
		attempt := func() { _, _ = h.tool(ctx, "test", "sensor", json.RawMessage("{}")) }
		if s.input(p, &h, make([]byte, 640)) {
			t.Fatal("input before ready")
		}
		s.ready = true
		if s.input(p, &h, make([]byte, 10)) {
			t.Fatal("malformed input")
		}
		attempt()
		if posted != 0 {
			t.Fatal("tool before PCM")
		}
		if !s.input(p, &h, make([]byte, 640)) {
			t.Fatal("input rejected")
		}
		attempt()
		if posted != 1 {
			t.Fatal("missing tool")
		}
		cancel()
	}
}

func fakeProfile(t *testing.T) (string, string, prepareMillis) {
	t.Helper()
	base := filepath.Join(t.TempDir(), "no_backup")
	profile := filepath.Join(base, "codex")
	if os.MkdirAll(profile, 0700) != nil {
		t.Fatal("dir")
	}
	marker := filepath.Join(base, "live-once")
	if os.WriteFile(marker, []byte("synthetic"), 0600) != nil {
		t.Fatal("marker")
	}
	st, err := os.Stat(marker)
	if err != nil {
		t.Fatal(err)
	}
	return profile, marker, prepareMillis(st.ModTime().UnixMilli())
}

func TestPublishReadyAndCleanup(t *testing.T) {
	dir, request, stamp := fakeProfile(t)
	ready := filepath.Join(dir, stampName)
	first := publishReady(dir, stamp)
	if first == nil {
		t.Fatal("no stamp")
	}
	defer first.remove()
	st, err := os.Stat(ready)
	if err != nil || !st.Mode().IsRegular() || st.Mode().Perm() != 0600 {
		t.Fatal("wrong mode")
	}
	b, err := os.ReadFile(ready)
	if err != nil || string(b) != strconv.FormatInt(int64(stamp), 10) {
		t.Fatal("wrong stamp")
	}
	if rows, err := os.ReadDir(dir); err != nil || len(rows) != 1 {
		t.Fatal("tmp not cleaned")
	}
	second := publishReady(dir, stamp)
	if second == nil {
		t.Fatal("replacement")
	}
	defer second.remove()
	first.remove()
	if _, err := os.Stat(ready); err != nil {
		t.Fatal("removed later stamp")
	}
	second.remove()
	if _, err := os.Stat(ready); !os.IsNotExist(err) {
		t.Fatal("cleanup failed")
	}
	if _, err := os.Stat(request); err != nil {
		t.Fatal("consumed opt-in")
	}
}

func TestNoStampForStaleUnsafeOrReplacedMarkers(t *testing.T) {
	for _, mode := range []string{"missing", "expired", "mismatch", "permission", "symlink", "hardlink", "directory", "ready-link", "profile-link", "parent-link"} {
		t.Run(mode, func(t *testing.T) {
			dir, marker, stamp := fakeProfile(t)
			ready := filepath.Join(dir, stampName)
			var err error
			switch mode {
			case "expired":
				stamp = prepareMillis(time.Now().Add(-65 * time.Second).UnixMilli())
				err = os.Chtimes(marker, time.Now(), time.UnixMilli(int64(stamp)))
			case "mismatch":
				stamp--
			case "missing":
				err = os.Remove(marker)
			case "permission":
				err = os.Chmod(marker, 0644)
			case "hardlink":
				err = os.Link(marker, marker+"-copy")
			case "directory":
				if err = os.Remove(marker); err == nil {
					err = os.Mkdir(marker, 0700)
				}
			case "ready-link":
				err = os.Symlink(marker, ready)
			default:
				path := marker
				if mode == "profile-link" {
					path = dir
				}
				if mode == "parent-link" {
					path = filepath.Dir(dir)
				}
				if err = os.Rename(path, path+"-saved"); err == nil {
					err = os.Symlink(path+"-saved", path)
				}
			}
			if err != nil {
				t.Fatal(err)
			}
			result := publishReady(dir, stamp)
			if result != nil {
				result.remove()
				t.Fatal("unexpected ready file")
			}
			if _, err = os.Lstat(ready); mode != "ready-link" && !os.IsNotExist(err) {
				t.Fatal("changed target")
			}
			ents, _ := os.ReadDir(dir)
			for _, e := range ents {
				if strings.HasPrefix(e.Name(), ".live-ready-") {
					t.Fatal("tmp file")
				}
			}
		})
	}
}

// A real localhost DTLS/data channel must work during preparation while RTP,
// including the normal silence clock, stays stopped in both callback paths.
func TestPausedPeerLoopback(t *testing.T) {
	ctx, cancel := context.WithTimeout(context.Background(), 8*time.Second)
	defer cancel()
	makeLocal := func() (*peer, chan message) {
		events := make(chan message, 128)
		p, err := makePeer(false, &output{sink: func(m message) {
			select {
			case events <- m:
			case <-ctx.Done():
			}
		}})
		if err != nil {
			t.Fatal(err)
		}
		return p, events
	}
	a, left := makeLocal()
	defer a.close()
	b, right := makeLocal()
	defer b.close()
	a.paused.Store(true)
	wait := func(ch chan message, kind string) message {
		t.Helper()
		for {
			select {
			case m := <-ch:
				if m.Type == "error" {
					t.Fatal("loopback", m.Code)
				}
				if m.Type == kind {
					return m
				}
			case <-ctx.Done():
				t.Fatal("missing", kind)
			}
		}
	}
	if a.negotiate(command{Cmd: "offer"}) != nil {
		t.Fatal("offer")
	}
	offer := wait(left, "offer")
	if !strings.Contains(offer.SDP, "127.0.0.1") || b.negotiate(command{Cmd: "accept", SDP: offer.SDP}) != nil {
		t.Fatal("accept")
	}
	answer := wait(right, "answer")
	if !strings.Contains(answer.SDP, "127.0.0.1") || a.pc.SetRemoteDescription(webrtc.SessionDescription{Type: webrtc.SDPTypeAnswer, SDP: answer.SDP}) != nil {
		t.Fatal("answer")
	}
	wait(left, "open")
	wait(right, "open")
	if a.dc.Load().SendText(`{"type":"probe"}`) != nil {
		t.Fatal("data unavailable")
	}
	wait(right, "event")
	time.Sleep(260 * time.Millisecond)
	if a.putPCM(make([]byte, 640)) || a.sent.Load() != 0 || a.silence.Load() != 0 || b.received.Load() != 0 || b.sent.Load() < 4 || a.received.Load() != 0 {
		t.Fatal("audio leak or disconnected peer")
	}
	if label := a.unavailable(); label != "" {
		t.Fatal(label)
	}
	a.paused.Store(false)
	if !a.putPCM(make([]byte, 640)) {
		t.Fatal("not accepting audio after activation")
	}
	wait(right, "pcm")
	wait(left, "pcm")
	if a.sent.Load() == 0 || b.received.Load() == 0 {
		t.Fatal("RTP did not resume")
	}
	if err := b.dc.Load().Close(); err != nil {
		t.Fatal("close")
	}
	wait(left, "channel_closed")
	if a.unavailable() != "media_dc_unavailable" {
		t.Fatal("used stale channel")
	}
}

func TestTerminalCodesAreClosedVocabulary(t *testing.T) {
	for _, tc := range []struct {
		m    message
		want string
	}{
		{message{Type: "state", State: "connected"}, ""},
		{message{Type: "state", State: "disconnected"}, "media_pc_disconnected"},
		{message{Type: "state", State: "closed"}, "media_pc_closed"},
		{message{Type: "state", State: "failed"}, "media_pc_failed"},
		{message{Type: "channel_closed"}, "media_dc_closed"},
		{message{Type: "error", Code: "decode"}, "media_decode"},
		{message{Type: "error", Code: "invalid_event"}, "media_bad_event"},
		{message{Type: "error", Code: "PRIVATE"}, "media_peer_error"},
		{message{Type: "event", Event: json.RawMessage(`{"type":"session.ended","session":{"id":"PRIVATE"}}`)}, "media_session_ended"},
		{message{Type: "event", Event: json.RawMessage(`{"type":"error","error":{"message":"PRIVATE"}}`)}, "media_service_error"},
		{message{Type: "event", Event: json.RawMessage(`{"type":"session.started","session":{"id":"PRIVATE"}}`)}, ""},
		{message{Type: "event", Event: json.RawMessage(`{"type":"output_transcript.added","item":{"text":"PRIVATE"}}`)}, ""},
		{message{Type: "event", Event: json.RawMessage(`PRIVATE`)}, "media_bad_event"},
	} {
		if got := terminalLabel(tc.m); got != tc.want {
			t.Fatal("unexpected media label")
		}
	}
}
