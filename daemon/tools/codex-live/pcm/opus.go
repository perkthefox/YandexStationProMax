package main

/*
#cgo LDFLAGS: -lopus -lm
#include <opus.h>

static OpusEncoder* speech_encoder() {
    int err;
    OpusEncoder *enc = opus_encoder_create(16000,1,OPUS_APPLICATION_VOIP,&err);
    if (!enc) return NULL;
    if (opus_encoder_ctl(enc,OPUS_SET_BITRATE(24000)) != OPUS_OK ||
        opus_encoder_ctl(enc,OPUS_SET_COMPLEXITY(5)) != OPUS_OK ||
        opus_encoder_ctl(enc,OPUS_SET_DTX(0)) != OPUS_OK) {
        opus_encoder_destroy(enc);
        return NULL;
    }
    return enc;
}
static OpusDecoder* speech_decoder() {
    int err;
    return opus_decoder_create(24000,1,&err);
}
*/
import "C"

import (
	"encoding/binary"
	"unsafe"
)

const frameSamples = 320 // 20ms at 16 kHz
type speechFrame [frameSamples]int16

type encoder struct {
	p      *C.OpusEncoder
	packet [1500]byte
}

func newEncoder() *encoder {
	p := C.speech_encoder()
	if p == nil {
		return nil
	}
	return &encoder{p: p}
}
func (e *encoder) close() { C.opus_encoder_destroy(e.p) }
func (e *encoder) encode(f *speechFrame) []byte {
	n := C.opus_encode(e.p, (*C.opus_int16)(unsafe.Pointer(&f[0])), frameSamples,
		(*C.uchar)(unsafe.Pointer(&e.packet[0])), C.opus_int32(len(e.packet)))
	if n <= 0 {
		return nil
	}
	return e.packet[:n]
}

type decoder struct {
	p   *C.OpusDecoder
	pcm [2880]int16
}

func newDecoder() *decoder {
	p := C.speech_decoder()
	if p == nil {
		return nil
	}
	return &decoder{p: p}
}
func (d *decoder) close() { C.opus_decoder_destroy(d.p) }
func (d *decoder) decode(packet []byte, plcSamples int) []byte {
	frameSize := len(d.pcm)
	var ptr *C.uchar
	if len(packet) > 0 {
		ptr = (*C.uchar)(unsafe.Pointer(&packet[0]))
	} else {
		if plcSamples <= 0 || plcSamples > frameSize {
			return nil
		}
		frameSize = plcSamples
	}
	n := C.opus_decode(d.p, ptr, C.opus_int32(len(packet)),
		(*C.opus_int16)(unsafe.Pointer(&d.pcm[0])), C.int(frameSize), 0)
	if n <= 0 {
		return nil
	}
	raw := make([]byte, 2*int(n))
	for i, x := range d.pcm[:n] {
		binary.LittleEndian.PutUint16(raw[2*i:], uint16(x))
	}
	return raw
}
