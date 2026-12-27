"""Offline regression fixtures, Python 3.9+. No winner or handoff field in these traces."""
from collections import Counter, defaultdict
from pathlib import Path
import re
import sys
from typing import NamedTuple

# Explicit windows (inclusive, one-based). Never delimit a turn by a guessed timeout.
SLICES = {
    "native_both": ("ca/round3.txt", 13, 42),
    "native_peer": ("ca/round3.txt", 43, 53),
    "name_1": ("ca-name5/two-names.txt", 4, 18),
    "name_2": ("ca-name5/two-names.txt", 19, 33),
    "gpt_peer_only_feed": ("ca/evt2.txt", 1, 155),
    "gpt_models": ("ca/standby-health.txt", 1, 10),
    "native_models": ("ca/round4.txt", 1, 11),
    "gpt_observer_timeout": ("ca-name5/observer-closed.txt", 1, 11),
}
FIXTURE = Path(__file__).with_name("observations.tsv")


class Event(NamedTuple):
    ms: int
    path: int      # 0 self, >0 anonymous route within this run, -1 host
    kind: str
    value: int = -1
    turn: int = 0  # observer's disposable ordinal, 0 if unverified


def project(root):
    """Only numeric fields and allowlisted phases survive. No raw lines in failures."""
    for case, (file, first, last) in SLICES.items():
        lines = (root / file).read_text().splitlines()
        if len(lines) < last:
            raise ValueError(f"{case}: incomplete input")
        origin = None
        phases = {}
        for line in lines[first-1:last]:
            # Only these historical observers. Not a generic log parser.
            def number(key, default=-1):
                m = re.search(rf"\b{key}=(\d{{1,10}})\b", line)
                return int(m[1]) if m else default

            now = number("monoMs")
            if now < 0:
                stamp = re.search(r"\b(\d\d):(\d\d):(\d\d)\.(\d{3})\b", line)
                if not stamp:
                    continue
                h, m, s, fraction = map(int, stamp.groups())
                now = ((h*60 + m)*60 + s)*1000 + fraction
            if origin is None:
                origin = now
            ms = now - origin
            tag = re.search(r"\b(self|(?:member|route)([12]))\b", line)
            path = int(tag[2] or 0) if tag else -1
            if file == "ca/evt2.txt" and number("source") in (6, 7, 8):
                path = number("source") - 6  # HouseScheme.kt:87,124–142
            if path < 0:
                if number("endpointCount") >= 0:
                    yield case, Event(ms, path, "routes", number("endpointCount"))
                elif "end=timeout" in line:
                    yield case, Event(ms, path, "observer_timeout")
                continue
            turn = number("turn", 0)
            for key in ("models", "caps"):
                if number(key) >= 0:
                    yield case, Event(ms, path, key, number(key))
            if number("priority") >= 0 or ("Priority" in line and number("category") >= 0):
                kind = "priority_no_session" if "session=false" in line else "priority"
                yield case, Event(ms, path, kind, number("priority", number("category")))
            if number("requestError") >= 0:
                yield case, Event(ms, path, "error", number("requestError"), turn)
            state = re.search(r"\b(?:sdk|state)=(idle|listening|thinking|responding|speaking)\b", line)
            if state:
                # A continuous phase may produce many updates, notably VoicePower.
                key = (state[1], turn)
                if key != phases.get(path):
                    phases[path] = key
                    yield case, Event(ms, path, state[1], -1, turn)
                if "final=true" in line and state[1] == "listening":
                    yield case, Event(ms, path, "final", -1, turn)


def frozen():
    cases = defaultdict(list)
    for row in FIXTURE.read_text().splitlines():
        case, ms, route, kind, value, turn = row.split("\t")
        cases[case].append(Event(int(ms), int(route), kind, int(value), int(turn)))
    return dict(cases)


def verify(root):
    actual = "".join("\t".join(map(str, (case, *event))) + "\n" for case, event in project(root))
    if actual != FIXTURE.read_text():
        raise ValueError("projected fixtures differ")


def synthetic():
    # Test-only examples. No decision or grant is fabricated.
    one = [Event(0, -1, "routes", 0), Event(1, 0, "priority_no_session", 0),
           Event(2, 0, "listening", turn=1), Event(800, 0, "final", turn=1)]
    many = [Event(0, -1, "routes", 4)]
    for route, turn in enumerate((1, 1, 2, 3, 4)):  # mirror + 3 other requests
        many += [Event(1+2*route, route, "priority_no_session", 0),
                 Event(2+2*route, route, "listening", turn=turn)]
    many += [Event(900, 0, "final", turn=1), Event(910, 2, "error", 8, 2),
             Event(920, 3, "error", 9, 3), Event(930, 4, "error", 8, 4)]
    return {
        "synthetic_single": one + [Event(1250, 0, "responding", turn=1)],
        "synthetic_reject": one + [Event(1250, 0, "error", 8, 1)],
        "synthetic_incomplete": one + [Event(5000, -1, "observer_timeout")],
        "synthetic_many": many,
        "synthetic_mirror_first": [e._replace(path=1-e.path) if e.path in (0, 1)
                                   else e for e in many],
    }


def check_candidate(choose):
    """Run a prospective implementation on every prefix. No prefix authorizes GPT."""
    for case, rows in {**frozen(), **synthetic()}.items():
        for i in range(len(rows)+1):
            if choose(tuple(rows[:i])) is not None:
                raise AssertionError(f"{case} prefix {i}: no exclusive handoff evidence")


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--verify":
        verify(Path(sys.argv[2]))
        print("Source projections match")
    elif len(sys.argv) != 1:
        raise SystemExit("usage: replay.py [--verify ARCHIVE_ROOT]")
    for case, rows in frozen().items():
        counts = Counter(e.kind for e in rows)
        legacy = case == "gpt_peer_only_feed"
        print(f"{case:22} paths={len({e.path for e in rows if e.path>=0})} "
              f"priority={counts['priority']+counts['priority_no_session']} "
              f"final={'?' if legacy else counts['final']} responding={counts['responding']} "
              f"errors={'?' if legacy else counts['error']}")
