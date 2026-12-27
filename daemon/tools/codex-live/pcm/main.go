// PCM <-> WebRTC over NDJSON pipes. No audio devices. Optional signalling via a local app-server.
package main

import (
	"bufio"
	"bytes"
	"encoding/binary"
	"encoding/json"
	"errors"
	"flag"
	"io"
	"net"
	"os"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/pion/ice/v4"
	"github.com/pion/interceptor"
	"github.com/pion/logging"
	"github.com/pion/webrtc/v4"
	"github.com/pion/webrtc/v4/pkg/media"
)

const channelLabel = "oai-events"
const maxEvent = 1024 * 1024

var protocol = errors.New("invalid request")

type command struct {
	Cmd   string          `json:"cmd"`
	SDP   string          `json:"sdp"`
	Audio []byte          `json:"audio"`
	Event json.RawMessage `json:"event"`
}
type message struct {
	Type  string            `json:"type"`
	SDP   string            `json:"sdp,omitempty"`
	State string            `json:"state,omitempty"`
	Label string            `json:"label,omitempty"`
	Code  string            `json:"code,omitempty"`
	Audio []byte            `json:"audio,omitempty"`
	Event json.RawMessage   `json:"event,omitempty"`
	Stats map[string]uint64 `json:"stats,omitempty"`
}
type output struct {
	sink    func(message)
	mu      sync.Mutex
	encoder *json.Encoder
}

func (o *output) send(m message) {
	if o.sink != nil {
		o.sink(m)
		return
	}
	o.mu.Lock()
	defer o.mu.Unlock()
	if o.encoder.Encode(m) != nil {
		os.Exit(1)
	}
}
func (o *output) fail(code string) { o.send(message{Type: "error", Code: code}) }

type peer struct {
	*output
	pc                                  *webrtc.PeerConnection
	track                               *webrtc.TrackLocalStaticSample
	dc                                  atomic.Pointer[webrtc.DataChannel]
	network                             bool
	done                                chan struct{}
	inputs                              pcmQueue
	active                              atomic.Bool
	paused                              atomic.Bool // prepared Codex call: no audio, even silence
	reading                             atomic.Bool
	sent, silence, received, late, lost atomic.Uint64
}

func makePeer(network bool, out *output) (*peer, error) {
	engine := &webrtc.MediaEngine{}
	codec := webrtc.RTPCodecCapability{
		MimeType: webrtc.MimeTypeOpus, ClockRate: 48000, Channels: 2,
		SDPFmtpLine: "minptime=10;useinbandfec=1",
	}
	if err := engine.RegisterCodec(webrtc.RTPCodecParameters{RTPCodecCapability: codec, PayloadType: 111}, webrtc.RTPCodecTypeAudio); err != nil {
		return nil, err
	}
	registry := &interceptor.Registry{}
	if err := webrtc.RegisterDefaultInterceptors(engine, registry); err != nil {
		return nil, err
	}
	cfg := webrtc.SettingEngine{}
	logs := logging.NewDefaultLoggerFactory()
	logs.DefaultLogLevel = logging.LogLevelDisabled
	logs.Writer = io.Discard
	cfg.LoggerFactory = logs
	cfg.SetICEMulticastDNSMode(ice.MulticastDNSModeDisabled)
	if !network {
		cfg.SetNetworkTypes([]webrtc.NetworkType{webrtc.NetworkTypeUDP4})
		cfg.SetIncludeLoopbackCandidate(true)
		loop := func(ip net.IP) bool { return ip.IsLoopback() }
		cfg.SetIPFilter(loop)
		cfg.SetRemoteIPFilter(loop)
	}
	api := webrtc.NewAPI(webrtc.WithMediaEngine(engine), webrtc.WithInterceptorRegistry(registry), webrtc.WithSettingEngine(cfg))
	pc, err := api.NewPeerConnection(webrtc.Configuration{})
	if err != nil {
		return nil, err
	}
	track, err := webrtc.NewTrackLocalStaticSample(codec, "pcm", "station")
	if err != nil {
		_ = pc.Close()
		return nil, err
	}
	sender, err := pc.AddTrack(track)
	if err != nil {
		_ = pc.Close()
		return nil, err
	}
	p := &peer{output: out, pc: pc, track: track, network: network, done: make(chan struct{})}
	go func() {
		for {
			if _, _, err := sender.ReadRTCP(); err != nil {
				return
			}
		}
	}()
	pc.OnConnectionStateChange(func(s webrtc.PeerConnectionState) {
		p.active.Store(s == webrtc.PeerConnectionStateConnected)
		select {
		case <-p.done:
			return
		default:
		}
		p.send(message{Type: "state", State: s.String()})
	})
	pc.OnTrack(p.readTrack)
	pc.OnDataChannel(p.useChannel)
	go p.transmit()
	return p, nil
}
func (p *peer) close() {
	close(p.done)
	p.active.Store(false)
	_ = p.pc.Close()
}
func validEvent(data []byte) bool {
	d := bytes.TrimSpace(data)
	return len(d) >= 2 && len(d) <= maxEvent && d[0] == '{' && json.Valid(d)
}
func (p *peer) useChannel(c *webrtc.DataChannel) {
	if c.Label() != channelLabel || !c.Ordered() || !p.dc.CompareAndSwap(nil, c) {
		_ = c.Close()
		return
	}
	c.OnOpen(func() { p.send(message{Type: "open", Label: channelLabel}) })
	c.OnClose(func() {
		select {
		case <-p.done:
			return
		default:
		}
		p.send(message{Type: "channel_closed", Label: channelLabel})
	})
	c.OnMessage(func(m webrtc.DataChannelMessage) {
		if validEvent(m.Data) {
			p.send(message{Type: "event", Event: m.Data})
		} else {
			p.fail("invalid_event")
		}
	})
}

func (p *peer) putPCM(raw []byte) bool {
	if len(raw) != 2*frameSamples || !p.active.Load() || p.paused.Load() {
		return false
	}
	x := sample{at: time.Now()}
	for i := range x.f {
		x.f[i] = int16(binary.LittleEndian.Uint16(raw[2*i:]))
	}
	p.inputs.push(x)
	return true
}
func (p *peer) transmit() {
	enc := newEncoder()
	if enc == nil {
		p.fail("encoder_init")
		return
	}
	defer enc.close()
	clock := time.NewTicker(20 * time.Millisecond)
	defer clock.Stop()
	for {
		select {
		case <-p.done:
			return
		case <-clock.C:
		}
		if !p.active.Load() || p.paused.Load() {
			continue
		}
		buf, present := p.inputs.pop(time.Now())
		pkt := enc.encode(&buf)
		if len(pkt) == 0 {
			p.fail("encode")
			return
		}
		if p.track.WriteSample(media.Sample{Data: pkt, Duration: 20 * time.Millisecond}) != nil {
			select {
			case <-p.done:
				return
			default:
				p.fail("write_rtp")
				return
			}
		}
		if !present {
			p.silence.Add(1)
		}
		p.sent.Add(1)
	}
}
func (p *peer) readTrack(track *webrtc.TrackRemote, _ *webrtc.RTPReceiver) {
	if !strings.EqualFold(track.Codec().MimeType, webrtc.MimeTypeOpus) || !p.reading.CompareAndSwap(false, true) {
		p.fail("unexpected_track")
		return
	}
	defer p.reading.Store(false)
	dec := newDecoder()
	if dec == nil {
		p.fail("decoder_init")
		return
	}
	defer dec.close()
	var seq uint16
	prevSamples := 0
	for {
		pkt, _, err := track.ReadRTP()
		if err != nil {
			return
		}
		if len(pkt.Payload) == 0 || p.paused.Load() {
			continue
		}
		if prevSamples > 0 {
			diff := int16(pkt.SequenceNumber - seq)
			if diff <= 0 {
				p.late.Add(1)
				continue
			}
			if diff > 1 {
				p.lost.Add(uint64(diff - 1))
				if diff <= 4 {
					for i := int16(1); i < diff; i++ {
						if raw := dec.decode(nil, prevSamples); len(raw) > 0 {
							p.send(message{Type: "pcm", Audio: raw})
						}
					}
				}
			}
		}
		raw := dec.decode(pkt.Payload, 0)
		if len(raw) == 0 {
			p.fail("decode")
			continue
		}
		seq = pkt.SequenceNumber
		prevSamples = len(raw) / 2
		p.received.Add(1)
		p.send(message{Type: "pcm", Audio: raw})
	}
}
func (p *peer) negotiate(cmd command) error {
	var local webrtc.SessionDescription
	var err error
	switch cmd.Cmd {
	case "offer":
		dc, e := p.pc.CreateDataChannel(channelLabel, nil)
		if e != nil {
			return e
		}
		p.useChannel(dc)
		local, err = p.pc.CreateOffer(nil)
	case "accept":
		if p.network || cmd.SDP == "" {
			return protocol
		}
		err = p.pc.SetRemoteDescription(webrtc.SessionDescription{Type: webrtc.SDPTypeOffer, SDP: cmd.SDP})
		if err == nil {
			local, err = p.pc.CreateAnswer(nil)
		}
	default:
		return protocol
	}
	if err != nil {
		return err
	}
	ready := webrtc.GatheringCompletePromise(p.pc)
	if err = p.pc.SetLocalDescription(local); err != nil {
		return err
	}
	if p.network {
		// Send the original offer, before host candidates are added by ICE.
		if strings.Contains(local.SDP, "a=candidate:") {
			return protocol
		}
	} else {
		select {
		case <-ready:
		case <-time.After(5 * time.Second):
			return protocol
		}
		desc := p.pc.LocalDescription()
		if desc == nil {
			return protocol
		}
		local = *desc
	}
	p.send(message{Type: local.Type.String(), SDP: local.SDP})
	return nil
}
func (p *peer) stats() {
	st := p.inputs.stats()
	st["sent"], st["silence"], st["received"] = p.sent.Load(), p.silence.Load(), p.received.Load()
	st["late"], st["lost"] = p.late.Load(), p.lost.Load()
	p.send(message{Type: "stats", Stats: st})
}

func main() {
	network := flag.Bool("network", false, "allow non-loopback peer, emit a candidate-free offer")
	mode := flag.String("codex", "", "use the official local app-server: status, login, call")
	profile := flag.String("profile", "", "private, absolute directory for app-server")
	desktop := flag.Bool("desktop", false, "use installed desktop login for developer checks")
	flag.Parse()
	if *mode != "" {
		os.Exit(codexMain(*mode, *profile, *desktop))
	}
	out := &output{encoder: json.NewEncoder(os.Stdout)}
	lines := bufio.NewScanner(os.Stdin)
	lines.Buffer(make([]byte, 64*1024), maxEvent+65536)
	var p *peer
	defer func() {
		if p != nil {
			p.close()
		}
	}()
	for lines.Scan() {
		var c command
		if json.Unmarshal(lines.Bytes(), &c) != nil {
			out.fail("bad_json")
			continue
		}
		if c.Cmd == "close" {
			return
		}
		if c.Cmd == "offer" || c.Cmd == "accept" {
			if p != nil {
				out.fail("already_started")
				continue
			}
			var err error
			p, err = makePeer(*network, out)
			if err != nil {
				out.fail("setup")
				return
			}
			if p.negotiate(c) != nil {
				out.fail("negotiation")
				return
			}
			continue
		}
		if p == nil {
			out.fail("not_started")
			continue
		}
		switch c.Cmd {
		case "answer":
			if c.SDP == "" || p.pc.SetRemoteDescription(webrtc.SessionDescription{Type: webrtc.SDPTypeAnswer, SDP: c.SDP}) != nil {
				out.fail("answer")
			}
		case "pcm":
			if !p.putPCM(c.Audio) {
				out.fail("pcm_requires_connected_640_bytes")
			}
		case "event":
			dc := p.dc.Load()
			if !validEvent(c.Event) || dc == nil || dc.ReadyState() != webrtc.DataChannelStateOpen ||
				dc.BufferedAmount() > 2*maxEvent || dc.SendText(string(c.Event)) != nil {
				out.fail("event_send")
			}
		case "stats":
			p.stats()
		default:
			out.fail("unknown_command")
		}
	}
	if lines.Err() != nil {
		out.fail("stdin")
	}
}
