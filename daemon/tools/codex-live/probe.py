#!/usr/bin/env python3
"""Exercise a Codex V3 voice call with synthetic speech. No microphone or speakers."""
import argparse
import array
import asyncio
import base64
import contextlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

MODELS = ("gpt-live-1.2", "gpt-live-1.1", "gpt-live-1.1-codex")
FRAME = 640  # 20 ms, signed 16-bit mono at 16 kHz


class CheckFailed(Exception):
    """Only predefined status codes are printed, never account or SDP data."""


def question(directory, tool=False):
    prompt = "Сколько будет восемнадцать плюс семь? Скажи только число."
    if tool:
        prompt = "Проверь, какая температура на тестовом датчике? Скажи только число."
    file = Path(directory) / "fixture.aiff"
    if sys.platform == "darwin":
        make = ["say", "-v", "Milena", "-r", "180", "-o", str(file), prompt]
    else:
        make = ["espeak-ng", "-v", "ru", "-s", "165", "-w", str(file), prompt]
    subprocess.run(make, check=True, timeout=10, stderr=subprocess.DEVNULL)
    raw = subprocess.check_output(
        ["ffmpeg", "-nostdin", "-loglevel", "error", "-i", str(file),
         "-ar", "16000", "-ac", "1", "-f", "s16le", "pipe:1"],
        timeout=10, stderr=subprocess.DEVNULL)
    if not FRAME * 30 <= len(raw) <= FRAME * 500:
        raise CheckFailed("bad_fixture")
    return raw


class Endpoint:
    def __init__(self, process):
        self.proc = process

    @classmethod
    async def open(cls, command, folder):
        env = {k: v for k, v in os.environ.items() if k not in (
            "OPENAI_API_KEY", "CODEX_API_KEY", "OPENAI_BASE_URL", "OPENAI_PROJECT_ID",
            "OPENAI_ORG_ID", "CODEX_THREAD_ID", "CODEX_INTERNAL_ORIGINATOR_OVERRIDE")}
        proc = await asyncio.create_subprocess_exec(
            *command, cwd=folder, env=env, stdin=asyncio.subprocess.PIPE,
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.DEVNULL,
            limit=4 * 1024 * 1024)
        return cls(proc)

    async def send(self, **data):
        self.proc.stdin.write((json.dumps(data, separators=(",", ":")) + "\n").encode())
        await self.proc.stdin.drain()

    async def read(self):
        line = await self.proc.stdout.readline()
        if not line:
            raise CheckFailed("process_closed")
        return json.loads(line)

    async def close(self):
        self.proc.stdin.close()
        try:
            await asyncio.wait_for(self.proc.wait(), 4)
        except asyncio.TimeoutError:
            self.proc.terminate()
            try:
                await asyncio.wait_for(self.proc.wait(), 2)
            except asyncio.TimeoutError:
                self.proc.kill()
                await self.proc.wait()


class Voice:
    """One local stdio connection. Never use an existing thread or external tools."""
    def __init__(self, client):
        self.client = client
        self.seq = 0
        self.thread = None
        self.in_call = False
        self.ready = asyncio.Event()
        self.sdp = asyncio.get_running_loop().create_future()
        self.responses = {}
        self.reader = asyncio.create_task(self.listen())

    async def listen(self):
        try:
            while True:
                obj = await self.client.read()
                method, params = obj.get("method"), obj.get("params") or {}
                if "id" in obj and method:
                    await self.client.send(id=obj["id"], error={"code": -32601, "message": "No client actions"})
                    continue
                if "id" in obj:
                    future = self.responses.get(obj["id"])
                    if future is not None and not future.done():
                        future.set_result(obj)
                    continue
                if not self.thread or params.get("threadId") != self.thread:
                    continue
                if method == "thread/realtime/started" and params.get("version") == "v3":
                    self.ready.set()
                if method == "thread/realtime/sdp" and not self.sdp.done():
                    self.sdp.set_result(params["sdp"])
                if method in ("thread/realtime/error", "thread/realtime/closed") and self.in_call:
                    raise CheckFailed("call_rejected" if not self.ready.is_set() else "call_closed")
        except Exception as exc:
            for future in [*self.responses.values(), self.sdp]:
                if not future.done():
                    future.cancel()
            raise exc

    async def rpc(self, method, params, timeout=12):
        self.seq += 1
        seq = self.seq
        future = asyncio.get_running_loop().create_future()
        self.responses[seq] = future
        try:
            await self.client.send(id=seq, method=method, params=params)
            done, _ = await asyncio.wait([future, self.reader], timeout=timeout, return_when=asyncio.FIRST_COMPLETED)
            if self.reader in done:
                await self.reader
            if not done:
                raise CheckFailed("timeout_" + method)
            response = future.result()
            if "error" in response:
                raise CheckFailed("rejected_" + method)
            return response.get("result") or {}
        finally:
            self.responses.pop(seq, None)

    async def start(self, cwd, offer, model):
        if model not in MODELS or "a=candidate:" in offer or "m=audio" not in offer or "m=application" not in offer:
            raise CheckFailed("bad_offer_or_model")
        await self.rpc("initialize", {
            "clientInfo": {"name": "station_voice_check", "version": "0.1.0"},
            "capabilities": {"experimentalApi": True}})
        await self.client.send(method="initialized")
        account = await self.rpc("account/read", {"refreshToken": False})
        if (account.get("account") or {}).get("type") != "chatgpt":
            raise CheckFailed("chatgpt_login_required")
        del account
        # The 0.180.0 app-server rejects Realtime in isolatedDynamicTools mode.
        # Use a blank ephemeral thread, no environments, and no startup context.
        services = disabled_services()
        thread = await self.rpc("thread/start", {
            "cwd": str(cwd), "ephemeral": True, "environments": [], "dynamicTools": [],
            "modelProvider": "openai", "allowProviderModelFallback": False,
            "approvalPolicy": "never", "sandbox": "read-only",
            "baseInstructions": "Isolated voice test. No tools or actions.",
            "developerInstructions": "Answer one arithmetic question. No delegation, tools or files.",
            "config": {"mcp_servers": services, "web_search": "disabled"}})
        self.thread = thread["thread"]["id"]
        if thread.get("modelProvider") != "openai":
            raise CheckFailed("unexpected_provider")
        sandbox = thread.get("sandbox", {})
        if (not thread["thread"].get("ephemeral") or sandbox.get("type") != "readOnly"
                or sandbox.get("networkAccess") or thread.get("approvalPolicy") != "never"):
            raise CheckFailed("unexpected_scope")
        listing = await self.rpc("mcpServerStatus/list", {
            "threadId": self.thread, "limit": 100, "detail": "toolsAndAuthOnly"})
        if listing.get("nextCursor") or not isinstance(listing.get("data"), list):
            raise CheckFailed("incomplete_server_list")
        if any(s.get("name") not in services or s.get("runtimeStatus") != "disabled"
               or s.get("tools") != {} for s in listing["data"]):
            raise CheckFailed("unwanted_service")
        self.in_call = True
        await self.rpc("thread/realtime/start", {
            "threadId": self.thread, "version": "v3", "model": model,
            "outputModality": "audio", "includeStartupContext": False,
            "clientManagedHandoffs": True, "transport": {"type": "webrtc", "sdp": offer},
            "prompt": "Коротко ответь на вопрос по-русски. Не здоровайся. Не вызывай инструменты. "
                      "Без вопроса молчи."}, timeout=24)
        await asyncio.wait_for(self.ready.wait(), 5)
        return await asyncio.wait_for(self.sdp, 10)

    async def close(self):
        if self.thread and self.in_call:
            self.in_call = False
            with contextlib.suppress(Exception):
                await self.rpc("thread/realtime/stop", {"threadId": self.thread}, 3)
        if self.thread:
            with contextlib.suppress(Exception):
                await self.rpc("thread/unsubscribe", {"threadId": self.thread}, 3)
        self.reader.cancel()
        await asyncio.gather(self.reader, return_exceptions=True)


def disabled_services():
    # Match the native client. Override named servers on this thread only.
    profile = Path(os.environ.get("CODEX_HOME") or Path.home() / ".codex")
    conf = profile / "config.toml"
    services = {}
    if conf.is_file():
        with conf.open() as stream:
            for row in stream:
                match = re.match(r'^\s*\[mcp_servers\.([a-zA-Z0-9_-]{1,99})[.\]]', row)
                if match:
                    services[match[1]] = {"enabled": False}
    return services


def server_command():
    binary = os.environ.get("STATION_CODEX_BIN") or shutil.which("codex")
    if not binary:
        raise CheckFailed("codex_not_found")
    binary = Path(binary).resolve(strict=True)
    with binary.open("rb") as f:
        if binary.name != "codex" or f.read(4) not in (b"\xcf\xfa\xed\xfe", b"\x7fELF"):
            raise CheckFailed("set_STATION_CODEX_BIN_to_native_executable")
    cmd = [str(binary), "app-server", "--forced-login-method", "chatgpt", "--listen", "stdio://",
           "-c", "analytics.enabled=false", "-c", 'model_provider="openai"']
    for name in ("shell_tool", "unified_exec", "apps", "hooks", "plugins", "memories"):
        cmd += ["--disable", name]
    for key in disabled_services():
        cmd += ["-c", f"mcp_servers.{key}.enabled=false"]
    return cmd


def peer_command(peer, serial):
    if not serial:
        return [str(Path(peer).resolve(strict=True)), "--network"]
    if not re.fullmatch(r"/data/local/tmp/[A-Za-z0-9._-]+/rt-pcm", peer) or "/../" in peer:
        raise CheckFailed("invalid_device_path")
    # Only the PCM peer runs on Android. There is no inbound network listener.
    return ["adb", "-s", serial, "shell", "-T", "timeout", "65", peer, "--network"]


async def feed(peer, fixture, metrics):
    await asyncio.sleep(.27)
    began = time.monotonic()
    for pos in range(0, len(fixture), FRAME):
        await asyncio.sleep(max(0, began + pos / 32000 - time.monotonic()))
        data = fixture[pos:pos + FRAME].ljust(FRAME, b"\x00")
        await peer.send(cmd="pcm", audio=base64.b64encode(data).decode())
    metrics["end"] = time.monotonic()


async def exchange(peer, fixture, model):
    started_at = time.monotonic()
    metrics = {}
    parts = []
    loud = 0
    opened = started = done = False
    sender = None
    try:
        until = started_at + 20
        while time.monotonic() < until:
            if sender and sender.done():
                sender.result()
            msg = await asyncio.wait_for(peer.read(), 10)
            kind = msg.get("type")
            if kind in ("error", "channel_closed"):
                raise CheckFailed("peer_error")
            if kind == "open":
                opened = msg.get("label") == "oai-events"
            if kind == "event":
                event = msg.get("event") or {}
                typ = event.get("type", "")
                if typ == "session.started":
                    started = True
                    reported = (event.get("session") or {}).get("model")
                    if reported and reported != model:
                        raise CheckFailed("reported_model_mismatch")
                    metrics["model_confirmed"] = reported == model
                elif typ == "output_transcript.added":
                    text = (event.get("item") or {}).get("text", "")
                    if isinstance(text, str) and len(parts) < 200:
                        parts.append(text[:256])
                elif typ == "turn.done":
                    done = True
                elif typ == "error" or "delegat" in typ or "handoff" in typ:
                    raise CheckFailed("unexpected_event")
            if opened and started and not sender:
                metrics["peer_ready_ms"] = round((time.monotonic() - started_at) * 1000)
                sender = asyncio.create_task(feed(peer, fixture, metrics))
            if kind == "pcm" and "end" in metrics:
                pcm = array.array("h", base64.b64decode(msg["audio"], validate=True))
                if pcm and max(map(abs, pcm)) > 310:
                    loud += 1
                    metrics.setdefault("first_audio_ms", round((time.monotonic() - metrics["end"]) * 1000))
            if done and loud >= 10 and time.monotonic() - metrics.get("end", until) > .3:
                break
        metrics.pop("end", None)
        metrics["answer_25"] = bool(re.search(r"\b25\b|двадцать\s*пять", "".join(parts).lower()))
        metrics["turn_done"] = done
        metrics["audio"] = loud >= 10
        await peer.send(cmd="stats")
        for _ in range(150):
            event = await asyncio.wait_for(peer.read(), 2)
            if event.get("type") == "stats":
                for k in ("sent", "silence", "received", "dropped", "lost", "late"):
                    value = event.get("stats", {}).get(k)
                    if isinstance(value, int):
                        metrics[k] = value
                break
        return metrics
    finally:
        if sender:
            sender.cancel()
            await asyncio.gather(sender, return_exceptions=True)


async def probe(options):
    with tempfile.TemporaryDirectory(prefix="station-voice-") as directory:
        folder = Path(directory)
        fixture = question(folder)
        cwd = folder / "empty"
        cwd.mkdir(mode=0o700)
        async with contextlib.AsyncExitStack() as stack:
            peer = await Endpoint.open(peer_command(options.peer, options.serial), cwd)
            stack.push_async_callback(peer.close)
            await peer.send(cmd="offer")
            offer = await asyncio.wait_for(peer.read(), 7)
            if offer.get("type") != "offer":
                raise CheckFailed("no_offer")
            service = await Endpoint.open(server_command() + ["--log-dir", str(folder / "logs")], cwd)
            stack.push_async_callback(service.close)
            voice = Voice(service)
            stack.push_async_callback(voice.close)
            t0 = time.monotonic()
            sdp = await voice.start(cwd, offer["sdp"], options.model)
            t1 = time.monotonic()
            await peer.send(cmd="answer", sdp=sdp)
            metrics = await exchange(peer, fixture, options.model)
            if voice.reader.done():
                await voice.reader
            await peer.send(cmd="close")
            metrics["signaling_ms"] = round((t1 - t0) * 1000)
            metrics["requested"] = options.model
            metrics["transport"] = "android" if options.serial else "local"
            print(json.dumps(metrics, sort_keys=True))
            return 0 if all(metrics.get(k) for k in ("answer_25", "audio", "turn_done")) else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--model", default=MODELS[0], choices=MODELS)
    parser.add_argument("--serial", help="Run the media peer on this ADB device")
    parser.add_argument("--peer", required=True, help="Local binary or full device path")
    args = parser.parse_args()
    try:
        return asyncio.run(probe(args))
    except CheckFailed as e:
        print("probe failed:", e, file=sys.stderr)
    except Exception as e:
        print("probe failed:", type(e).__name__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main())
