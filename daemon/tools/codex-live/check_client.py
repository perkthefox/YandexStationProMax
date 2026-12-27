#!/usr/bin/env python3
"""Exercise the integrated Codex client with one local, deterministic fixture."""
import argparse
import asyncio
import array
import base64
import json
import re
import sys
import tempfile
import time
from pathlib import Path
from probe import CheckFailed, Endpoint, MODELS, FRAME, question


async def run(options):
    with tempfile.TemporaryDirectory(prefix="live-check-") as directory:
        folder = Path(directory)
        fixture = question(directory, tool=options.tool)
        command = [str(Path(options.peer).resolve(strict=True)), "--codex", "call",
                   "--profile", str(folder), "--desktop"]
        process = await Endpoint.open(command, directory)
        begin = time.monotonic()
        metrics = {"requested": options.model, "model_confirmed": False, "tool_calls": 0}
        parts = []
        sent, loud = None, 0
        prompt = "Ответь по-русски. До вопроса молчи. "
        tools = []
        if options.tool:
            prompt += ("На вопрос о тестовом датчике запроси у агента показание station_lab_read. "
                       "Это программный имитатор. Когда агент пришлёт число, назови его.")
            tools = [{"name": "station_lab_read",
                      "description": "Read the only synthetic temperature sensor, in degrees Celsius.",
                      "inputSchema": {"type": "object", "properties": {}, "additionalProperties": False}}]
        else:
            prompt += "Назови только число. Не вызывай инструменты."

        async def feed():
            nonlocal sent
            await asyncio.sleep(.27)
            t0 = time.monotonic()
            for pos in range(0, len(fixture), FRAME):
                await asyncio.sleep(max(0, t0 + pos / 32000 - time.monotonic()))
                data = fixture[pos:pos + FRAME].ljust(FRAME, b"\x00")
                await process.send(cmd="pcm", audio=base64.b64encode(data).decode())
            sent = time.monotonic()

        task = None
        try:
            await process.send(cmd="start", model=options.model, prompt=prompt, tools=tools)
            deadline = time.monotonic() + 42
            while time.monotonic() < deadline:
                event = await asyncio.wait_for(process.read(), 34 if task is None else 4)
                kind = event.get("type")
                if kind == "error":
                    code = event.get("code", "")
                    raise CheckFailed(code if re.fullmatch(r"[a-z_]{1,48}", code) else "controller_error")
                if kind == "ready" and task is None:
                    metrics["ready_ms"] = round((time.monotonic() - begin) * 1000)
                    metrics["model_confirmed"] = event.get("confirmed") is True
                    task = asyncio.create_task(feed())
                elif kind == "tool":
                    if (not options.tool or event.get("tool") != "station_lab_read" or
                            event.get("args") != {} or metrics["tool_calls"]):
                        raise CheckFailed("unexpected_tool_call")
                    metrics["tool_calls"] += 1
                    await process.send(cmd="result", id=event["id"], ok=True,
                                       text='{"temperature":37,"unit":"Celsius","synthetic":true}')
                elif kind == "output" and len(parts) < 200:
                    parts.append(event.get("text", "")[:256])
                elif kind == "pcm" and sent is not None:
                    pcm = array.array("h", base64.b64decode(event["audio"], validate=True))
                    if pcm and max(map(abs, pcm)) > 310:
                        loud += 1
                        metrics.setdefault("first_audio_ms", round((time.monotonic() - sent)*1000))
                elif kind == "turn_end" and event.get("text") == "assistant":
                    metrics["spoken_turns"] = metrics.get("spoken_turns", 0) + 1
                elif kind == "stats":
                    for k in ("input", "sent", "silence", "dropped", "expired", "lost", "late"):
                        value = event.get("stats", {}).get(k)
                        if type(value) is int:
                            metrics[k] = value
                    break
                expected = r"\b37\b|тридцать\s*семь" if options.tool else r"\b25\b|двадцать\s*пять"
                if re.search(expected, "".join(parts).lower()) and loud >= 10 and "correct" not in metrics:
                    metrics["correct"] = True
                    await process.send(cmd="stats")
                if task and task.done():
                    task.result()
            ok = metrics.get("correct") and metrics["tool_calls"] == int(options.tool)
            print(json.dumps(metrics, sort_keys=True))
            return 0 if ok else 1
        finally:
            if task:
                task.cancel()
                await asyncio.gather(task, return_exceptions=True)
            try:
                await process.send(cmd="close")
            except (BrokenPipeError, ConnectionResetError):
                pass
            await process.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--peer", required=True, help="Local media peer binary")
    parser.add_argument("--model", default=MODELS[0], choices=MODELS)
    parser.add_argument("--tool", action="store_true", help="Expose only the simulated thermometer")
    try:
        return asyncio.run(run(parser.parse_args()))
    except CheckFailed as exc:
        print("check failed:", exc, file=sys.stderr)
    except Exception as exc:
        print("check failed:", type(exc).__name__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main())
