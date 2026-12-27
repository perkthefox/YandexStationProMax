package main

import (
	"sync"
	"time"
)

// This FIFO absorbs scheduling jitter on stdin, not network jitter.
// Never replay a growing backlog after the parent process has paused.
const (
	queueCapacity = 4
	prefill       = 26 * time.Millisecond
	expiry        = 80 * time.Millisecond
)

type sample struct {
	f  speechFrame
	at time.Time
}
type pcmQueue struct {
	mu                                       sync.Mutex
	frames                                   [queueCapacity]sample
	head, count                              int
	primed                                   bool
	in, overflow, expired, highwater, starts uint64
}

func (q *pcmQueue) discard() {
	q.frames[q.head] = sample{}
	q.head = (q.head + 1) % queueCapacity
	q.count--
}
func (q *pcmQueue) expire(now time.Time) {
	for q.count > 0 && now.Sub(q.frames[q.head].at) > expiry {
		q.expired++
		q.discard()
		if q.count == 0 {
			q.primed = false
		}
	}
}
func (q *pcmQueue) push(x sample) {
	q.mu.Lock()
	defer q.mu.Unlock()
	q.in++
	q.expire(x.at)
	if q.count == queueCapacity {
		q.overflow++
		q.discard()
	}
	q.frames[(q.head+q.count)%queueCapacity] = x
	q.count++
	if uint64(q.count) > q.highwater {
		q.highwater = uint64(q.count)
	}
}
func (q *pcmQueue) pop(now time.Time) (speechFrame, bool) {
	q.mu.Lock()
	defer q.mu.Unlock()
	q.expire(now)
	if q.count == 0 {
		q.primed = false
		return speechFrame{}, false
	}
	if !q.primed {
		// Cover up to +/-12ms jitter between successive scheduling slots.
		if q.count < 3 && now.Sub(q.frames[q.head].at) < prefill {
			return speechFrame{}, false
		}
		q.primed = true
		q.starts++
	}
	x := q.frames[q.head].f
	q.discard()
	return x, true
}
func (q *pcmQueue) stats() map[string]uint64 {
	q.mu.Lock()
	defer q.mu.Unlock()
	return map[string]uint64{
		"input": q.in, "dropped": q.expired + q.overflow, "expired": q.expired, "overflow": q.overflow,
		"queued": uint64(q.count), "max_queue": q.highwater, "bursts": q.starts,
	}
}
