package voicebroker

import (
	"context"
	"encoding/json"
	"strings"
	"time"
	"unicode/utf8"
)

type job struct {
	id        json.RawMessage
	ThreadID  string `json:"threadId"`
	CallID    string `json:"callId"`
	Tool      string
	Namespace *string
	Arguments json.RawMessage
}

// Handles only requests, never notifications. Approval prompts, login refresh
// requests, MCP elicitation and unknown RPCs are all denied without execution.
func (c *Client) serverRequest(m frame) bool {
	if len(m.ID) > 260 || !validRequestID(m.ID) {
		return false
	}
	var j job
	if m.Method == "item/tool/call" && len(m.Params) <= maxArgs+2048 &&
		json.Unmarshal(m.Params, &j) == nil && validID(j.CallID) && j.Namespace == nil &&
		len(j.Arguments) > 0 && len(j.Arguments) <= maxArgs && j.Arguments[0] == '{' {
		c.mu.Lock()
		ok := c.active && !c.stopped && c.thread == j.ThreadID && c.tools[j.Tool]
		c.mu.Unlock()
		if ok {
			j.id = m.ID
			select {
			case c.jobs <- j:
				return true
			default:
			}
		}
	}
	return c.send(object{"id": m.ID, "error": object{"code": -32601, "message": "Action unavailable"}}) == nil
}
func validRequestID(id json.RawMessage) bool {
	var s string
	var n int64
	if len(id) > 0 && id[0] == '"' {
		return json.Unmarshal(id, &s) == nil && validID(s)
	}
	return string(id) != "null" && json.Unmarshal(id, &n) == nil
}

type receipt struct {
	name, args, text string
	success          bool
}

// One worker serializes side effects. Keep every accepted call ID for this
// session; fail closed at the limit rather than evicting and replaying.
func (c *Client) runTools() {
	seen := make(map[string]receipt)
	for {
		var j job
		select {
		case <-c.done:
			return
		case j = <-c.jobs:
		}
		c.mu.Lock()
		ok := c.active && !c.stopped && c.thread == j.ThreadID && c.tools[j.Tool]
		ctx := c.callCtx
		c.mu.Unlock()
		if !ok || ctx.Err() != nil {
			return
		}
		r, repeat := seen[j.CallID]
		switch {
		case repeat:
			if r.name != j.Tool || r.args != string(j.Arguments) {
				r = receipt{}
			}
		case len(seen) >= maxCalls:
			r = receipt{}
		default:
			r = c.invoke(ctx, j)
			seen[j.CallID] = r
		}
		if ctx.Err() != nil {
			return
		}
		if !r.success {
			r.text = "Station action unavailable."
		}
		if c.send(object{"id": j.id, "result": object{"success": r.success, "contentItems": []object{{"type": "inputText", "text": r.text}}}}) != nil {
			return
		}
	}
}

func (c *Client) invoke(ctx context.Context, j job) (r receipt) {
	r.name, r.args = j.Tool, string(j.Arguments)
	// Handler errors, including panic values, must never be serialized.
	defer func() {
		if recover() != nil {
			r.success = false
			r.text = ""
		}
	}()
	deadline, cancel := context.WithTimeout(ctx, 20*time.Second)
	defer cancel()
	if deadline.Err() != nil {
		return r
	}
	text, err := c.execute(deadline, j.CallID, j.Tool, j.Arguments)
	if err == nil && deadline.Err() == nil && len(text) <= maxArgs && utf8.ValidString(text) && strings.TrimSpace(text) != "" {
		r.success = true
		r.text = text
	}
	return r
}
