package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"testing"
	"time"
)

func TestTrialHandshakeOrder(t *testing.T) {
	events := []message{
		{Type: "state", State: "connected"},
		{Type: "open", Label: "oai-events"},
		{Type: "event", Event: json.RawMessage("{\"type\":\"session.started\",\"session\":{\"id\":\"not-disclosed\"}}")},
	}
	for _, order := range [][3]int{{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 1, 0}, {2, 0, 1}} {
		state := callState{model: "gpt-live-1.2"}
		var logs []liveReply
		send := func(r liveReply) bool { logs = append(logs, r); return true }
		for i, k := range order {
			if err := state.receive(events[k], send); err != nil {
				t.Fatal(err)
			}
			if (i == 2) != state.ready {
				t.Fatalf("early/late ready %v", order)
			}
		}
		if len(logs) != 1 || logs[0].Type != "ready" || logs[0].Confirmed {
			t.Fatal("unconfirmed model reported as verified")
		}
		if state.receive(message{Type: "state", State: "disconnected"}, send) == nil {
			t.Fatal("continued after disconnect")
		}
	}
}

func TestTrialEvents(t *testing.T) {
	state := callState{model: "gpt-live-1.2", open: true, connected: true}
	var b bytes.Buffer
	send := func(r liveReply) bool { return json.NewEncoder(&b).Encode(r) == nil }
	deliver := func(event string) error {
		return state.receive(message{Type: "event", Event: json.RawMessage(event)}, send)
	}
	if deliver("{\"type\":\"session.started\",\"session\":{\"model\":\"other\"}}") == nil {
		t.Fatal("accepted a different model")
	}
	if deliver("{\"type\":\"session.started\",\"session\":{\"model\":\"gpt-live-1.2\",\"id\":\"PRIVATE\"}}") != nil || !state.confirmed {
		t.Fatal("model check")
	}
	for _, e := range []string{
		"{\"type\":\"input_transcript.added\",\"item\":{\"id\":\"PRIVATE\",\"text\":\"Али\"}}",
		"{\"type\":\"turn.done\",\"turn\":{\"role\":\"user\",\"transcript\":\"Алиса, время?\",\"id\":\"PRIVATE\"}}",
		"{\"type\":\"output_transcript.added\",\"item\":{\"text\":\"Семь\"}}",
		"{\"type\":\"delegation.context.appended\",\"data\":\"PRIVATE\"}",
		"{\"type\":\"turn.done\",\"turn\":{\"role\":\"assistant\",\"transcript\":\"Семь часов.\"}}",
	} {
		if err := deliver(e); err != nil {
			t.Fatal(err)
		}
	}
	for _, v := range []string{"user_final", "Алиса, время?", "Семь", "turn_end", "\"confirmed\":true"} {
		if !bytes.Contains(b.Bytes(), []byte(v)) {
			t.Fatalf("missing %s", v)
		}
	}
	if bytes.Contains(b.Bytes(), []byte("PRIVATE")) {
		t.Fatal("private session data disclosed")
	}
}

func TestSingleReceiptAndCancel(t *testing.T) {
	posted := make(chan liveReply, 2)
	host := hostLink{send: func(r liveReply) bool { posted <- r; return true }}
	host.hasInput.Store(true)
	for _, abort := range []bool{false, true} {
		ctx, cancel := context.WithTimeout(context.Background(), time.Second)
		results := make(chan error, 1)
		go func() {
			s, err := host.tool(ctx, "test", "sensor", json.RawMessage("{}"))
			if err == nil && s != "37" {
				err = errors.New("unmatched response")
			}
			results <- err
		}()
		var p liveReply
		select {
		case p = <-posted:
		case <-ctx.Done():
			cancel()
			t.Fatal("request timeout")
		}
		host.complete(liveCommand{Cmd: "result", ID: p.ID + 1, Text: "wrong", OK: true})
		if abort {
			cancel()
		} else {
			host.complete(liveCommand{Cmd: "result", ID: p.ID, Text: "37", OK: true})
			host.complete(liveCommand{Cmd: "result", ID: p.ID, Text: "duplicate", OK: true})
		}
		if err := <-results; (err != nil) != abort {
			t.Errorf("cancellation mismatch %v", err)
		}
		cancel()
	}
	if len(host.responses) != 0 {
		t.Fatal("pending after shutdown")
	}
}

func TestNoImplicitLogin(t *testing.T) {
	if appProfile("/tmp/no_backup/codex") || appProfile("/data/user/0/com.other/no_backup/codex") {
		t.Fatal("login escape")
	}
	if !appProfile("/data/user/0/com.perkthefox.station.live/no_backup/codex") {
		t.Fatal("package profile")
	}
}
