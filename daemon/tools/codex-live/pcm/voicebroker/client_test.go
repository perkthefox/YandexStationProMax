package voicebroker

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
	"time"
)

const offerSDP = "v=0\r\nm=audio 9 RTP/AVP 111\r\nm=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n"
const answerSDP = offerSDP + "a=setup:active\r\n"

// Only the test binary is spawned. Its entire environment and fake account
// are constructed from scratch. No network or Codex binary is involved.
func TestMain(m *testing.M) {
	if len(os.Args) > 1 && (os.Args[1] == "app-server" || os.Args[1] == "--forced-login-method") {
		fake()
		return
	}
	os.Exit(m.Run())
}
func fake() {
	check := func(ok bool) {
		if !ok {
			os.Exit(17)
		}
	}
	scenario := filepath.Base(os.Getenv("HOME"))
	wd, _ := os.Getwd()
	flags := strings.Join(os.Args, " ")
	for _, flag := range []string{"--listen stdio://", "--forced-login-method chatgpt", "mcp_servers={}", `model_provider="openai"`, "features.apps=false", "features.shell_tool=false", "features.hooks=false", "features.plugins=false", "features.memories=false"} {
		check(strings.Contains(flags, flag))
	}
	check(os.Getenv("OPENAI_API_KEY") == "" && os.Getenv("CODEX_API_KEY") == "")
	fmt.Fprintln(os.Stderr, "private-fixture")
	dec := json.NewDecoder(os.Stdin)
	enc := json.NewEncoder(os.Stdout)
	send := func(v object) {
		if enc.Encode(v) != nil {
			os.Exit(18)
		}
	}
	read := func() object {
		var f object
		if dec.Decode(&f) != nil {
			os.Exit(0)
		}
		return f
	}
	notice := func(method string, p object) { send(object{"method": method, "params": p}) }
	ok := func(id any, v any) { send(object{"id": id, "result": v}) }
	logged := !strings.HasPrefix(scenario, "login") && scenario != "absent"
	accountReads := 0
	toolsDone := false
	for {
		f := read()
		m := f["method"]
		id := f["id"]
		p, _ := f["params"].(object)
		switch m {
		case "initialize":
			if scenario == "frame" {
				fmt.Println(strings.Repeat("x", maxFrame+1))
				return
			}
			check(p["capabilities"].(object)["experimentalApi"] == true)
			ok(id, object{})
		case "initialized":
		case "account/read":
			accountReads++
			check(p["refreshToken"] == false)
			var account any
			if logged {
				kind := "chatgpt"
				if scenario == "other" {
					kind = "apiKey"
				}
				account = object{"type": kind}
			}
			ok(id, object{"account": account})
		case "account/login/start":
			check(!logged && p["type"] == "chatgptDeviceCode")
			url := "https://auth.openai.com/codex/device"
			if scenario == "loginbad" {
				url = "https://example.invalid/codex/device"
			}
			ok(id, object{"type": "chatgptDeviceCode", "userCode": "TEST-1234", "verificationUrl": url, "loginId": "login"})
			if scenario == "loginok" {
				notice("account/login/completed", object{"loginId": "foreign", "success": false})
				logged = true
				notice("account/login/completed", object{"loginId": "login", "success": true})
			}
		case "account/login/cancel":
			check(p["loginId"] == "login")
			ok(id, object{})
		case "thread/start":
			check(accountReads == 1)
			check(logged && p["cwd"] == wd && p["ephemeral"] == true && p["sandbox"] == "read-only" && p["modelProvider"] == "openai" && p["allowProviderModelFallback"] == false && p["approvalPolicy"] == "never" && len(p["environments"].([]any)) == 0)
			cfg := p["config"].(object)
			check(cfg["web_search"] == "disabled" && len(cfg["mcp_servers"].(object)) == 0 && cfg["features.shell_tool"] == false)
			tools := p["dynamicTools"].([]any)
			check(len(tools) == 1 && tools[0].(object)["name"] == "station_lab_read")
			r := object{"thread": object{"id": "th", "ephemeral": true, "modelProvider": "openai", "environments": []any{}},
				"approvalPolicy": "never", "sandbox": object{"type": "readOnly", "networkAccess": false}, "modelProvider": "openai", "cwd": wd}
			if scenario == "unsafe" {
				r["sandbox"] = object{"type": "readOnly", "networkAccess": true}
			}
			ok(id, r)
		case "mcpServerStatus/list":
			check(p["threadId"] == "th")
			data := []any{}
			if scenario == "mcp" {
				data = append(data, object{"name": "other"})
			}
			ok(id, object{"data": data})
		case "thread/realtime/start":
			check(p["threadId"] == "th" && p["model"] == "gpt-live-1.2" && p["version"] == "v3" && p["clientManagedHandoffs"] == false && p["includeStartupContext"] == false && p["transport"].(object)["sdp"] == offerSDP)
			if scenario == "reject" {
				send(object{"id": id, "error": object{"code": -32111, "message": "private-fixture"}})
				continue
			}
			notice("thread/realtime/error", object{"threadId": "foreign", "message": "private-fixture"})
			notice("thread/realtime/sdp", object{"threadId": "th", "sdp": answerSDP})
			version := "v3"
			if scenario == "version" {
				version = "v2"
			}
			notice("thread/realtime/started", object{"threadId": "th", "version": version})
			ok(id, object{})
		case "test/trigger":
			if scenario == "logout" {
				ok(id, object{})
				notice("account/updated", object{"authMode": "apikey"})
				continue
			}
			if scenario == "remote" {
				ok(id, object{})
				notice("thread/realtime/closed", object{"threadId": "th"})
				continue
			}
			request := func(method, thread, call, name string, args object, ns any) {
				send(object{"method": method, "id": "rpc", "params": object{"namespace": ns, "threadId": thread, "turnId": "t", "tool": name, "callId": call, "arguments": args}})
			}
			for _, bad := range []object{{"threadId": "foreign"}, {"tool": "undeclared"}, {"namespace": "other"}, {"callId": ""}, {"arguments": object{"excess": strings.Repeat("x", maxArgs+1)}}} {
				input := object{"tool": "station_lab_read", "threadId": "th", "callId": "denied", "arguments": object{}}
				for k, v := range bad {
					input[k] = v
				}
				send(object{"id": 45, "method": "item/tool/call", "params": input})
				check(read()["error"] != nil)
			}
			request("item/commandExecution/requestApproval", "th", "call", "station_lab_read", object{}, nil)
			check(read()["error"] != nil)
			request("item/tool/call", "th", "call", "station_lab_read", object{}, nil)
			if scenario == "cancel" {
				ok(id, object{})
				continue
			}
			for i := 0; i < 3; i++ {
				if i > 0 {
					args := object{}
					if i == 2 {
						args["changed"] = true
					}
					request("item/tool/call", "th", "call", "station_lab_read", args, nil)
				}
				res := read()["result"].(object)
				msg := res["contentItems"].([]any)[0].(object)["text"].(string)
				check(!strings.Contains(msg, "private-fixture"))
				if i < 2 && scenario == "success" {
					check(res["success"] == true && msg == "37")
				} else {
					check(res["success"] == false)
				}
			}
			toolsDone = true
			ok(id, object{})
		case "test/check":
			check(toolsDone)
			ok(id, object{})
		case "thread/realtime/stop":
			check(p["threadId"] == "th")
			send(object{"method": "item/tool/call", "id": "late", "params": object{"tool": "station_lab_read", "callId": "late", "arguments": object{}, "threadId": "th"}})
			check(read()["error"] != nil)
			notice("thread/realtime/closed", object{"threadId": "th"})
			ok(id, object{})
		case "thread/unsubscribe":
			check(p["threadId"] == "th")
			ok(id, object{})
		default:
			os.Exit(19)
		}
	}
}

func config(t *testing.T, scenario string) Config {
	t.Helper()
	bin, e := os.Executable()
	if e != nil {
		t.Fatal(e)
	}
	root := t.TempDir()
	cwd := filepath.Join(root, "cwd")
	for _, name := range []string{"cwd", scenario, "profile"} {
		if e := os.Mkdir(filepath.Join(root, name), 0700); e != nil {
			t.Fatal(e)
		}
	}
	return Config{Command: []string{bin, "app-server"}, Dir: cwd, Env: []string{"HOME=" + filepath.Join(root, scenario), "CODEX_HOME=" + filepath.Join(root, "profile"), "TMPDIR=" + root}}
}
func connect(t *testing.T, scenario string) *Client {
	t.Helper()
	cfg := config(t, scenario)
	if scenario == "success" {
		cfg.Command = cfg.Command[:1]
	}
	ctx, cancel := context.WithTimeout(context.Background(), 8*time.Second)
	t.Cleanup(cancel)
	c, err := New(ctx, cfg)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() {
		_ = c.Close()
		if _, err := os.Stat(c.logs); !os.IsNotExist(err) {
			t.Error("logs not cleaned")
		}
	})
	return c
}

func callFixture() Call {
	return Call{Model: "gpt-live-1.2", SDP: offerSDP, Prompt: "Fixture", Tools: []Tool{{"station_lab_read", "Fixture", json.RawMessage(`{"type":"object","properties":{},"additionalProperties":false}`)}}, Execute: func(context.Context, string, string, json.RawMessage) (string, error) { return "37", nil }}
}

func TestCalls(t *testing.T) {
	for _, scenario := range []string{"success", "failure", "panic", "cancel", "remote", "logout"} {
		t.Run(scenario, func(t *testing.T) {
			t.Parallel()
			c := connect(t, scenario)
			p := callFixture()
			ctx := context.Background()
			var calls atomic.Int32
			called := make(chan struct{}, 2)
			cancelled := make(chan struct{})
			p.Execute = func(ctx context.Context, id, name string, args json.RawMessage) (string, error) {
				if id != "call" || name != "station_lab_read" || string(args) != "{}" {
					t.Error("wrong execution")
				}
				calls.Add(1)
				called <- struct{}{}
				switch scenario {
				case "cancel":
					<-ctx.Done()
					close(cancelled)
					return "", ctx.Err()
				case "failure":
					return "private-fixture", errors.New("private-fixture")
				case "panic":
					panic("private-fixture")
				}
				return "37", nil
			}
			if s, err := c.Start(ctx, p); err != nil || s != answerSDP {
				t.Fatal("handshake", err)
			}
			if _, err := c.Start(ctx, p); !errors.Is(err, errBusy) {
				t.Fatal("second Start allowed")
			}
			if err := c.rpc(ctx, "test/trigger", object{}, nil); err != nil {
				t.Fatal(err)
			}
			if scenario == "remote" || scenario == "logout" {
				select {
				case <-c.Done():
				case <-time.After(time.Second):
					t.Fatal("no eof")
				}
				return
			}
			select {
			case <-called:
			case <-time.After(2 * time.Second):
				t.Fatal("not called")
			}
			if scenario != "cancel" {
				// Wait until the fake has received the result and both duplicate responses.
				if err := c.rpc(ctx, "test/check", object{}, nil); err != nil {
					t.Fatal(err)
				}
			}
			if err := c.Stop(ctx); err != nil {
				t.Fatal(err)
			}
			if err := c.Stop(ctx); err != nil {
				t.Fatal(err)
			}
			if scenario == "cancel" {
				select {
				case <-cancelled:
				case <-time.After(time.Second):
					t.Fatal("no cancellation")
				}
			}
			if calls.Load() != 1 {
				t.Fatal("duplicate or unauthorized action")
			}
		})
	}
}

func TestRejected(t *testing.T) {
	for _, scenario := range []string{"absent", "other", "unsafe", "mcp", "reject", "version"} {
		t.Run(scenario, func(t *testing.T) {
			t.Parallel()
			c := connect(t, scenario)
			if _, err := c.Start(context.Background(), callFixture()); err == nil || strings.Contains(err.Error(), "private-fixture") {
				t.Fatal("unexpected success or server error disclosure")
			}
		})
	}
}
func TestLoginDevice(t *testing.T) {
	for _, scenario := range []string{"loginok", "loginbad", "logincancel"} {
		t.Run(scenario, func(t *testing.T) {
			t.Parallel()
			c := connect(t, scenario)
			ctx, cancel := context.WithCancel(context.Background())
			defer cancel()
			shown := 0
			err := c.LoginDevice(ctx, func(url, code string) {
				shown++
				if url != "https://auth.openai.com/codex/device" || code != "TEST-1234" {
					t.Error("unexpected offer")
				}
				if scenario == "logincancel" {
					cancel()
				}
			})
			if scenario == "loginbad" && shown != 0 {
				t.Fatal("foreign url passed")
			}
			if (err == nil) != (scenario == "loginok") {
				t.Fatal("incorrect login result")
			}
			if scenario == "logincancel" && !errors.Is(err, context.Canceled) {
				t.Fatal("cancel")
			}
		})
	}
}
func TestBounds(t *testing.T) {
	cfg := config(t, "frame")
	ctx := context.Background()
	if c, err := New(ctx, cfg); err == nil {
		c.Close()
		t.Fatal("oversized input")
	}
	cfg.Env = append(cfg.Env, "OPENAI_API_KEY=forbidden")
	if c, err := New(ctx, cfg); !errors.Is(err, errIsolation) {
		if c != nil {
			c.Close()
		}
		t.Fatal("environment")
	}
	for _, edit := range []func(*Call){
		func(p *Call) { p.Model = "bad" },
		func(p *Call) { p.SDP += "a=candidate:private" },
		func(p *Call) { p.SDP += "m=video 1" },
		func(p *Call) { p.Tools = append(p.Tools, p.Tools...) },
		func(p *Call) { p.Tools[0].InputSchema = json.RawMessage("[]") },
		func(p *Call) { p.Tools[0].Name = "untrusted/tool" },
		func(p *Call) { p.Execute = nil },
	} {
		p := callFixture()
		edit(&p)
		if _, err := validate(p); err == nil {
			t.Fatal("invalid request")
		}
	}
}
