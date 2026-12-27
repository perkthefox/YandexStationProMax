"""Generate two offline prompts on a Mac with the Milena voice already installed."""
from pathlib import Path
import struct
import subprocess
import tempfile
import wave


def encode(samples):
    if not 0 < len(samples) <= 32000:
        raise ValueError("Expected at most two seconds of synthetic speech")
    seed = 0x44AA
    data = bytearray()
    for i in range(128000):
        t = i % 64000 - 16000
        voice = int(samples[t] / 2) if 0 <= t < len(samples) else 0
        seed = (1664525 * seed + 1013904223) & 0xFFFFFFFF
        x = voice + (seed >> 28) - 8
        data.extend(struct.pack("<hhh", x, x, max(-32768, min(32767, 2 * x))))
    return data


def main():
    # No playback and no user-supplied audio, text or filesystem path.
    with tempfile.TemporaryDirectory(dir="/private/tmp") as tmp:
        speech = Path(tmp) / "prompt.aiff"
        mono = Path(tmp) / "prompt.wav"
        subprocess.run(["/usr/bin/say", "-v", "Milena", "-o", speech, "Алиса"], check=True)
        subprocess.run(["/usr/bin/afconvert", "-f", "WAVE", "-d", "LEI16@16000", "-c", "1",
                        speech, mono], check=True)
        with wave.open(str(mono), "rb") as wav:
            if (wav.getframerate(), wav.getnchannels(), wav.getsampwidth()) != (16000, 1, 2):
                raise ValueError("Unexpected synthesizer output")
            data = encode([v for (v,) in struct.iter_unpack("<h", wav.readframes(wav.getnframes()))])
    with tempfile.NamedTemporaryFile(dir="/private/tmp", prefix="ca-synthetic-", delete=False) as out:
        out.write(data)
    print(out.name)


if __name__ == "__main__":
    main()
