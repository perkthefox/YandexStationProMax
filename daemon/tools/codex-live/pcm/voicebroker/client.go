// Package voicebroker owns one local Codex app-server process and at most
// one WebRTC voice session. It never reads or forwards login credentials.
package voicebroker

import (
	"bufio"
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strings"
	"sync"
	"time"
)

type Config struct {
	// Absolute path to codex-app-server, or absolute path to codex and "app-server".
	Command []string
	// Explicit child environment. The parent environment is never inherited.
	Env []string
	// Existing, empty, private working directory provided by the caller.
	Dir string
}

type Tool struct {
	Name        string          `json:"name"`
	Description string          `json:"description"`
	InputSchema json.RawMessage `json:"inputSchema"`
}

type Call struct {
	Model, SDP, Prompt string
	Tools              []Tool
	// Execute must honor cancellation and enforce argument validation, device
	// authorization and required confirmations. Only return voice-safe output.
	Execute func(context.Context, string, string, json.RawMessage) (string, error)
}

const (
	maxFrame = 1 << 20
	maxSDP   = 64 << 10
	maxArgs  = 16 << 10
	maxCalls = 64
)

var (
	errClosed    = errors.New("voice broker closed")
	errBusy      = errors.New("voice broker already used or busy")
	errInvalid   = errors.New("invalid voice request")
	errAuth      = errors.New("ChatGPT login required")
	errDenied    = errors.New("voice request rejected")
	errProtocol  = errors.New("invalid voice protocol")
	errIsolation = errors.New("voice isolation unavailable")
)

type object = map[string]any
type frame struct {
	ID     json.RawMessage `json:"id"`
	Method string          `json:"method"`
	Params json.RawMessage `json:"params"`
	Result json.RawMessage `json:"result"`
	Error  json.RawMessage `json:"error"`
}
type loginEvent struct {
	LoginID string `json:"loginId"`
	Success bool
}
type Client struct {
	servers             object
	ctx                 context.Context
	cancel              context.CancelFunc
	cwd, logs           string
	loginProfile        bool
	input               io.WriteCloser
	outbound            chan []byte
	exited              chan struct{}
	done                chan struct{}
	jobs                chan job
	ready               chan struct{}
	stopOnce, closeOnce sync.Once
	stopErr             error

	mu                                             sync.Mutex
	seq                                            uint64
	pending                                        map[uint64]chan frame
	login                                          chan loginEvent
	started, stopped, active, gotStarted, signaled bool
	thread, answer                                 string
	tools                                          map[string]bool
	execute                                        func(context.Context, string, string, json.RawMessage) (string, error)
	callCtx                                        context.Context
	callCancel                                     context.CancelFunc
}

// No real tools are passed by the OS. Use both process and per-thread
// overrides. IsolatedDynamicTools isn't compatible with realtime in 0.180.
var disabled = strings.Fields("shell_tool unified_exec shell_snapshot js_repl code_mode apps hooks plugin_hooks plugins memories external_agent_memory_import multi_agent multi_agent_v2 view_image image_generation request_permissions_tool enable_mcp_apps")

func New(ctx context.Context, cfg Config) (*Client, error) {
	if len(cfg.Command) < 1 || len(cfg.Command) > 2 || (len(cfg.Command) == 2 && cfg.Command[1] != "app-server") ||
		!filepath.IsAbs(cfg.Command[0]) || !filepath.IsAbs(cfg.Dir) {
		return nil, errInvalid
	}
	dir, err := filepath.EvalSymlinks(cfg.Dir)
	if err != nil {
		return nil, errIsolation
	}
	entries, err := os.ReadDir(dir)
	if err != nil || len(entries) != 0 {
		return nil, errIsolation
	}
	env := map[string]string{}
	for _, entry := range cfg.Env {
		k, v, ok := strings.Cut(entry, "=")
		if !ok || v == "" || env[k] != "" {
			return nil, errIsolation
		}
		switch k {
		case "HOME", "CODEX_HOME", "TMPDIR", "PATH", "CODEX_CA_CERTIFICATE", "HTTPS_PROXY":
			env[k] = v
		default:
			return nil, errIsolation
		}
	}
	if !filepath.IsAbs(env["HOME"]) || (env["CODEX_HOME"] != "" && !filepath.IsAbs(env["CODEX_HOME"])) {
		return nil, errIsolation
	}
	tmp := env["TMPDIR"]
	if tmp == "" {
		tmp = filepath.Dir(dir)
	}
	if !filepath.IsAbs(tmp) || filepath.Clean(tmp) == dir {
		return nil, errIsolation
	}
	logs, err := os.MkdirTemp(tmp, "voice-logs-")
	if err != nil {
		return nil, errIsolation
	}
	life, cancel := context.WithCancel(ctx)
	c := &Client{ctx: life, cancel: cancel, cwd: dir, logs: logs, loginProfile: env["CODEX_HOME"] != "",
		outbound: make(chan []byte, 16), exited: make(chan struct{}), done: make(chan struct{}), jobs: make(chan job, 8),
		ready: make(chan struct{}), pending: make(map[uint64]chan frame)}
	args := append([]string{}, cfg.Command[1:]...)
	args = append(args, "--forced-login-method", "chatgpt", "--listen", "stdio://", "--log-dir", logs,
		"-c", "analytics.enabled=false", "-c", `model_provider="openai"`, "-c", `web_search="disabled"`,
		"-c", "mcp_servers={}", "-c", "memories.use_memories=false", "-c", "memories.generate_memories=false",
		"-c", "features.skip_host_skill_discovery=true", "-c", `history.persistence="none"`)
	for _, name := range disabled {
		args = append(args, "-c", "features."+name+"=false")
	}
	if len(cfg.Command) == 2 {
		home := env["CODEX_HOME"]
		if home == "" {
			home = filepath.Join(env["HOME"], ".codex")
		}
		names, e := inactiveServerNames(home)
		if e != nil {
			cancel()
			_ = os.RemoveAll(logs)
			return nil, e
		}
		c.servers = make(object)
		for _, name := range names {
			args = append(args, "-c", "mcp_servers."+name+".enabled=false")
			c.servers[name] = object{"enabled": false}
		}
	}
	cmd := exec.CommandContext(life, cfg.Command[0], args...)
	cmd.Dir = dir
	cmd.Env = append([]string{}, cfg.Env...) // nil stderr discards raw server diagnostics
	var out io.ReadCloser
	c.input, err = cmd.StdinPipe()
	if err == nil {
		out, err = cmd.StdoutPipe()
	}
	if err == nil {
		err = cmd.Start()
	}
	if err != nil {
		if c.input != nil {
			_ = c.input.Close()
		}
		if out != nil {
			_ = out.Close()
		}
		cancel()
		_ = os.RemoveAll(logs)
		return nil, errors.New("voice server start failed")
	}
	go func() { _ = cmd.Wait(); c.shutdown(); close(c.exited) }()
	go c.read(out)
	go c.write()
	go c.runTools()
	var result struct{}
	if err = c.rpc(ctx, "initialize", object{
		"clientInfo":   object{"name": "station_voice", "version": "0.1.0"},
		"capabilities": object{"experimentalApi": true},
	}, &result); err == nil {
		err = c.send(object{"method": "initialized"})
	}
	if err != nil {
		_ = c.Close()
		return nil, err
	}
	return c, nil
}

// Done closes on local stop, remote closure or error, or process exit.
func (c *Client) Done() <-chan struct{} { return c.done }

func (c *Client) finish() {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.stopped {
		return
	}
	c.stopped = true
	c.active = false
	if c.callCancel != nil {
		c.callCancel()
	}
	close(c.done)
}

func (c *Client) shutdown() { c.cancel(); c.finish() }

// Responses to server requests must not block reading stop notifications.
// Terminate an overloaded transport instead of accumulating an unbounded queue.
func (c *Client) send(v object) error {
	data, err := json.Marshal(v)
	if err != nil || len(data) >= maxFrame {
		return errInvalid
	}
	select {
	case <-c.ctx.Done():
		return errClosed
	case c.outbound <- append(data, '\n'):
		return nil
	default:
		c.shutdown()
		return errClosed
	}
}
func (c *Client) write() {
	for {
		select {
		case <-c.ctx.Done():
			return
		case b := <-c.outbound:
			if n, err := c.input.Write(b); err != nil || n != len(b) {
				c.shutdown()
				return
			}
		}
	}
}

func (c *Client) rpc(ctx context.Context, method string, params object, result any) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	c.mu.Lock()
	c.seq++
	id := c.seq
	ch := make(chan frame, 1)
	c.pending[id] = ch
	c.mu.Unlock()
	defer func() { c.mu.Lock(); delete(c.pending, id); c.mu.Unlock() }()
	if err := c.send(object{"id": id, "method": method, "params": params}); err != nil {
		return err
	}
	wait := 12 * time.Second
	if method == "thread/realtime/start" {
		wait = 25 * time.Second
	}
	timer := time.NewTimer(wait)
	defer timer.Stop()
	select {
	case <-ctx.Done():
		return ctx.Err()
	case <-c.ctx.Done():
		return errClosed
	case <-timer.C:
		return context.DeadlineExceeded
	case msg := <-ch:
		if len(msg.Error) > 0 {
			return errDenied
		}
		if len(msg.Result) == 0 || (result != nil && json.Unmarshal(msg.Result, result) != nil) {
			return errProtocol
		}
		return nil
	}
}

func (c *Client) read(r io.Reader) {
	defer c.shutdown()
	scanner := bufio.NewScanner(r)
	scanner.Buffer(make([]byte, 8192), maxFrame)
	for scanner.Scan() {
		var m frame
		if json.Unmarshal(scanner.Bytes(), &m) != nil {
			return
		}
		switch {
		case m.Method != "" && len(m.ID) > 0:
			if !c.serverRequest(m) {
				return
			}
		case m.Method != "":
			if !c.notify(m) {
				return
			}
		case len(m.ID) > 0:
			var id uint64
			if json.Unmarshal(m.ID, &id) != nil || id == 0 {
				return
			}
			c.mu.Lock()
			ch := c.pending[id]
			delete(c.pending, id)
			c.mu.Unlock()
			if ch != nil {
				ch <- m
			}
		default:
			return
		}
	}
}

func (c *Client) notify(m frame) bool {
	c.mu.Lock()
	defer c.mu.Unlock()
	switch m.Method {
	case "account/updated":
		if c.thread != "" && !c.stopped {
			var ev struct{ AuthMode string }
			if json.Unmarshal(m.Params, &ev) != nil || ev.AuthMode != "chatgpt" {
				return false
			}
		}
	case "account/login/completed":
		var ev loginEvent
		if c.login != nil && json.Unmarshal(m.Params, &ev) == nil {
			select {
			case c.login <- ev:
			default:
				return false
			}
		}
	case "thread/realtime/started", "thread/realtime/sdp", "thread/realtime/error", "thread/realtime/closed":
		var ev struct {
			ThreadID     string `json:"threadId"`
			Version, SDP string
		}
		if json.Unmarshal(m.Params, &ev) != nil {
			return false
		}
		if c.stopped || c.thread == "" || ev.ThreadID != c.thread {
			return true
		}
		switch m.Method {
		case "thread/realtime/started":
			if ev.Version != "v3" {
				return false
			}
			c.gotStarted = true
		case "thread/realtime/sdp":
			if len(ev.SDP) > maxSDP || !validDescription(ev.SDP) || c.answer != "" && c.answer != ev.SDP {
				return false
			}
			c.answer = ev.SDP
		default:
			return false
		}
		if c.answer != "" && c.gotStarted && !c.signaled {
			c.signaled = true
			close(c.ready)
		}
	}
	return true
}

func (c *Client) Stop(ctx context.Context) error {
	c.finish()
	c.stopOnce.Do(func() {
		c.mu.Lock()
		thread := c.thread
		c.mu.Unlock()
		if thread == "" || c.ctx.Err() != nil {
			return
		}
		limit, cancel := context.WithTimeout(ctx, 3*time.Second)
		defer cancel()
		c.stopErr = c.rpc(limit, "thread/realtime/stop", object{"threadId": thread}, nil)
		if err := c.rpc(limit, "thread/unsubscribe", object{"threadId": thread}, nil); c.stopErr == nil {
			c.stopErr = err
		}
		if c.stopErr != nil {
			c.cancel()
		}
	})
	return c.stopErr
}
func (c *Client) Close() error {
	c.closeOnce.Do(func() {
		_ = c.Stop(context.Background())
		// Closing stdin allows app-server to exit and persist an explicit device login.
		// Arm the kill deadline first in case the writer is blocked in a full pipe.
		kill := time.AfterFunc(time.Second, c.cancel)
		_ = c.input.Close()
		<-c.exited
		kill.Stop()
		c.cancel()
		_ = os.RemoveAll(c.logs)
	})
	return nil
}

// FailureCode exposes no provider message or request identifiers.
var (
	errThread    = errors.New("thread rejected")
	errPolicy    = errors.New("thread policy mismatch")
	errMCP       = errors.New("unexpected servers")
	errMCPCheck  = errors.New("server check failed")
	errDirectory = errors.New("work directory changed")
)

func FailureCode(err error) string {
	switch err {
	case errInvalid:
		return "invalid_request"
	case errClosed:
		return "client_closed"
	case errAuth:
		return "login_required"
	case errBusy:
		return "client_busy"
	case errIsolation:
		return "isolation_error"
	case errThread:
		return "thread_rejected"
	case errPolicy:
		return "policy_mismatch"
	case errMCP:
		return "unexpected_servers"
	case errMCPCheck:
		return "server_check_failed"
	case errDirectory:
		return "directory_changed"
	case errProtocol:
		return "protocol_error"
	case context.DeadlineExceeded:
		return "call_timeout"
	default:
		return "call_rejected"
	}
}

// Read only section names, never command arguments, addresses or credentials.
// These overrides apply to this child only. The thread still must confirm
// that there are no external tool providers before requesting a Live call.
func inactiveServerNames(home string) ([]string, error) {
	f, err := os.Open(filepath.Join(home, "config.toml"))
	if errors.Is(err, os.ErrNotExist) {
		return nil, nil
	}
	if err != nil {
		return nil, errIsolation
	}
	defer f.Close()
	if stat, err := f.Stat(); err != nil || !stat.Mode().IsRegular() || stat.Size() > 4<<20 {
		return nil, errIsolation
	}
	seen := make(map[string]bool)
	names := []string{}
	scan := bufio.NewScanner(f)
	scan.Buffer(make([]byte, 4096), 1<<20)
	for scan.Scan() {
		head := bytes.TrimSpace(scan.Bytes())
		if !bytes.HasPrefix(head, []byte("[mcp_servers.")) {
			continue
		}
		key := head[len("[mcp_servers."):]
		end := bytes.IndexAny(key, ".]")
		if end < 1 || end > 99 {
			return nil, errIsolation
		}
		name := strings.Trim(string(key[:end]), "'\"")
		if !serverKey.MatchString(name) {
			return nil, errIsolation
		}
		if seen[name] {
			continue
		}
		seen[name] = true
		if len(seen) > 100 {
			return nil, errIsolation
		}
		names = append(names, name)
	}
	if scan.Err() != nil {
		return nil, errIsolation
	}
	return names, nil
}

var serverKey = regexp.MustCompile("^[A-Za-z0-9_-]+$")
