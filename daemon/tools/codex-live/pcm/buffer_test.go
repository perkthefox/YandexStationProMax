package main

import (
	"testing"
	"time"
)

func at(ms int) time.Time     { return time.Unix(5, 0).Add(time.Duration(ms) * time.Millisecond) }
func frame(ms, id int) sample { return sample{at: at(ms), f: speechFrame{int16(id)}} }
func TestFIFO(t *testing.T) {
	var q pcmQueue
	for i := 1; i <= 6; i++ {
		q.push(frame(0, i))
	}
	for i := 3; i <= 6; i++ {
		v, ok := q.pop(at(10 + 20*(i-3)))
		if !ok || v[0] != int16(i) {
			t.Fatalf("expected %d, got %d", i, v[0])
		}
	}
	if _, ok := q.pop(at(90)); ok {
		t.Fatal("must emit silence")
	}
	s := q.stats()
	if s["overflow"] != 2 || s["max_queue"] != 4 || s["queued"] != 0 || s["dropped"] != 2 {
		t.Fatal(s)
	}
}
func TestExpiry(t *testing.T) {
	var q pcmQueue
	q.push(frame(0, 1))
	if _, ok := q.pop(at(20)); ok {
		t.Fatal("no prefill")
	}
	q.push(frame(100, 2))
	if _, ok := q.pop(at(121)); ok {
		t.Fatal("stale packet or skipped prefill")
	}
	if v, ok := q.pop(at(140)); !ok || v[0] != 2 {
		t.Fatal("missing fresh frame")
	}
	q.push(frame(150, 3))
	if _, ok := q.pop(at(231)); ok {
		t.Fatal("stale")
	}
	if q.stats()["expired"] != 2 {
		t.Fatal(q.stats())
	}
}
func TestJitter(t *testing.T) {
	// Exercise every initial offset relative to the 20ms sender ticker.
	for offset := 0; offset < 20; offset++ {
		var q pcmQueue
		next, heard := 1, 0
		for ms := 0; ms < 2200; ms++ {
			for next <= 100 {
				jitter := []int{-12, 12, 8, -8, 0}[next%5]
				if ms < next*20+jitter {
					break
				}
				q.push(frame(ms, next))
				next++
			}
			if ms%20 != offset {
				continue
			}
			if v, ok := q.pop(at(ms)); ok {
				heard++
				if v[0] != int16(heard) {
					t.Fatalf("out of order at %d", offset)
				}
			}
		}
		if heard != 100 || q.stats()["dropped"] != 0 || q.stats()["bursts"] != 1 {
			t.Fatal(offset, heard, q.stats())
		}
	}
}
func TestOpus(t *testing.T) {
	e, d := newEncoder(), newDecoder()
	if e == nil || d == nil {
		t.Fatal("init")
	}
	defer e.close()
	defer d.close()
	var f speechFrame
	for i := range f {
		f[i] = int16(i * 8)
	}
	pkt := e.encode(&f)
	if len(pkt) == 0 || len(d.decode(pkt, 0)) != 960 || len(d.decode(nil, 480)) != 960 {
		t.Fatal("packet sizes")
	}
}
