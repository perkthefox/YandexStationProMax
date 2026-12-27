package voicebroker

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"reflect"
	"slices"
	"strings"
	"testing"
	"time"
)

// All profiles, including the fallback HOME/.codex, are local fixtures.
// config() launches this package's test binary as the fake app-server.
func writeFixtureProfile(t *testing.T, home, text string) string {
	t.Helper()
	if err := os.MkdirAll(home, 0700); err != nil {
		t.Fatal(err)
	}
	path := filepath.Join(home, "config.toml")
	if err := os.WriteFile(path, []byte(text), 0600); err != nil {
		t.Fatal(err)
	}
	return path
}

func TestInactiveServerNames(t *testing.T) {
	home := t.TempDir()
	if got, err := inactiveServerNames(home); err != nil || len(got) != 0 {
		t.Fatal("missing profile must be empty")
	}
	profile := `
   # [mcp_servers.comment]
   [mcp_servers.combiner] # main registration
   command = "fixture-only"
   args = ["[mcp_servers.argument]"]
   [mcp_servers.combiner.env]
   EXAMPLE = "test value"
   [mcp_servers.combiner.tools.status]
   enabled = true
   [profiles.ordinary]
   name = "fixture"
   [mcp_servers.'second-one']
   enabled = false
   [mcp_servers."LOCAL_3".env]
   EXAMPLE = "test value"
`
	path := writeFixtureProfile(t, home, strings.ReplaceAll(profile, "\n", "\r\n"))
	names, err := inactiveServerNames(home)
	if err != nil || !slices.Equal(names, []string{"combiner", "second-one", "LOCAL_3"}) {
		t.Fatal("unexpected server names or duplicate registration")
	}
	if _, err := inactiveServerNames(path); !errors.Is(err, errIsolation) {
		t.Fatal("a file used as the profile directory must fail closed")
	}
	if err := os.Remove(path); err != nil {
		t.Fatal(err)
	}
	if err := os.Mkdir(path, 0700); err != nil {
		t.Fatal(err)
	}
	if _, err := inactiveServerNames(home); !errors.Is(err, errIsolation) {
		t.Fatal("non-regular profile accepted")
	}
}

func TestInactiveServerLimits(t *testing.T) {
	home := t.TempDir()
	var sections strings.Builder
	for i := 0; i < 100; i++ {
		fmt.Fprintf(&sections, "[mcp_servers.f%d]\n", i)
	}
	writeFixtureProfile(t, home, sections.String()+"[mcp_servers.f0.env]\n")
	if names, err := inactiveServerNames(home); err != nil || len(names) != 100 {
		t.Fatal("100 distinct names must fit")
	}
	for _, tc := range []struct{ name, text string }{
		{"too_many", sections.String() + "[mcp_servers.extra]\n"},
		{"key_too_long", "[mcp_servers." + strings.Repeat("x", 100) + "]"},
		{"empty", "[mcp_servers.]"},
		{"unterminated", "[mcp_servers.unfinished"},
		{"unsafe", "[mcp_servers.'other=value']"},
		{"long_line", "[mcp_servers.combiner]\n#" + strings.Repeat("x", 1<<20)},
		{"oversized", strings.Repeat("#012345\n", 1<<19) + "#"},
	} {
		t.Run(tc.name, func(t *testing.T) {
			writeFixtureProfile(t, home, tc.text)
			names, err := inactiveServerNames(home)
			if !errors.Is(err, errIsolation) || len(names) != 0 {
				t.Fatal("invalid profile returned a usable or partial list")
			}
		})
	}
}

func TestProfileOverrides(t *testing.T) {
	for _, mode := range []string{"explicit", "home", "standalone"} {
		t.Run(mode, func(t *testing.T) {
			t.Parallel()
			cfg := config(t, "profile-test")
			root := filepath.Dir(cfg.Dir)
			personal := filepath.Join(root, "profile-test", ".codex")
			isolated := filepath.Join(root, "profile")
			writeFixtureProfile(t, personal, "[mcp_servers.desktop]\n")
			contents := "[mcp_servers.combiner]\ncommand = \"fixture-only\"\n[mcp_servers.combiner.env]\nA = \"fixture-only\"\n"
			path := writeFixtureProfile(t, isolated, contents)
			want := object{"combiner": object{"enabled": false}}
			switch mode {
			case "home":
				cfg.Env = slices.DeleteFunc(cfg.Env, func(v string) bool { return strings.HasPrefix(v, "CODEX_HOME=") })
				want = object{"desktop": object{"enabled": false}}
			case "standalone":
				cfg.Command = cfg.Command[:1]
				want = nil
			}
			ctx, cancel := context.WithTimeout(context.Background(), 6*time.Second)
			defer cancel()
			c, err := New(ctx, cfg)
			if err != nil {
				t.Fatal(err)
			}
			defer c.Close()
			if !reflect.DeepEqual(c.servers, want) {
				t.Fatal("unexpected profile, tool settings or override")
			}
			if mode == "explicit" && !noExternalTools([]json.RawMessage{json.RawMessage(`{"name":"combiner","runtimeStatus":"disabled","tools":{}}`)}, "", c.servers) {
				t.Fatal("disabled combiner unexpectedly blocked")
			}
			unchanged, err := os.ReadFile(path)
			if err != nil || string(unchanged) != contents {
				t.Fatal("profile changed")
			}
		})
	}
}

func TestNoExternalTools(t *testing.T) {
	disabledServers := object{"combiner": object{"enabled": false}, "offline": object{"enabled": false}}
	one := `{"name":"combiner","runtimeStatus":"disabled","tools":{}}`
	two := `{"name":"offline","runtimeStatus":"disabled","tools":{}}`
	for _, tc := range []struct {
		name   string
		rows   []string
		cursor string
		want   bool
	}{
		{"missing_list", nil, "", false},
		{"none", []string{}, "", true},
		{"subset", []string{one}, "", true},
		{"both", []string{two, one}, "", true},
		{"more_pages", []string{one}, "next", false},
		{"empty_page", []string{}, "next", false},
		{"duplicate", []string{one, one}, "", false},
		{"too_many", []string{one, two, one}, "", false},
		{"unknown", []string{strings.Replace(one, "combiner", "other", 1)}, "", false},
		{"active", []string{strings.Replace(one, "disabled", "ready", 1)}, "", false},
		{"missing_status", []string{`{"name":"combiner","tools":{}}`}, "", false},
		{"missing_tools", []string{`{"name":"combiner","runtimeStatus":"disabled"}`}, "", false},
		{"nil_tools", []string{strings.Replace(one, "{}", "null", 1)}, "", false},
		{"tool_present", []string{strings.Replace(one, "{}", `{"unexpected":null}`, 1)}, "", false},
		{"bad_shape", []string{strings.Replace(one, "{}", "[]", 1)}, "", false},
		{"malformed", []string{one, "{"}, "", false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			var rows []json.RawMessage
			if tc.rows != nil {
				rows = make([]json.RawMessage, len(tc.rows))
				for i, s := range tc.rows {
					rows[i] = json.RawMessage(s)
				}
			}
			if got := noExternalTools(rows, tc.cursor, disabledServers); got != tc.want {
				t.Fatalf("allowed=%v, want %v", got, tc.want)
			}
		})
	}
	if !noExternalTools([]json.RawMessage{}, "", nil) || noExternalTools([]json.RawMessage{json.RawMessage(one)}, "", nil) {
		t.Fatal("standalone profile must report a complete empty inventory")
	}
}

func TestFailureCode(t *testing.T) {
	for _, tc := range []struct {
		err  error
		code string
	}{
		{errInvalid, "invalid_request"}, {errClosed, "client_closed"}, {errAuth, "login_required"}, {errBusy, "client_busy"},
		{errIsolation, "isolation_error"}, {errThread, "thread_rejected"}, {errPolicy, "policy_mismatch"},
		{errMCP, "unexpected_servers"}, {errMCPCheck, "server_check_failed"}, {errDirectory, "directory_changed"},
		{errProtocol, "protocol_error"}, {context.DeadlineExceeded, "call_timeout"}, {context.Canceled, "call_rejected"},
		{errDenied, "call_rejected"}, {errors.New("private-fixture"), "call_rejected"},
		{fmt.Errorf("private-fixture: %w", errMCP), "call_rejected"},
	} {
		if got := FailureCode(tc.err); got != tc.code {
			t.Fatalf("unexpected public classification, want %q", tc.code)
		}
	}
}
