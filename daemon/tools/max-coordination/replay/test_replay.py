import unittest
from replay import SLICES, check_candidate, frozen, synthetic

real = frozen()


def events(case, kind):
    return [e for e in real[case] if e.kind == kind]


class ReplayTest(unittest.TestCase):
    def test_real_projections(self):
        self.assertEqual(list(SLICES), list(real))
        self.assertEqual(sum(map(len, real.values())), 136)
        for rows in real.values():
            self.assertEqual(rows[0].ms, 0)
            self.assertEqual(rows, sorted(rows, key=lambda e: e.ms))

    def test_native_both(self):
        case = "native_both"
        self.assertEqual([e.path for e in events(case, "priority_no_session")], [0, 2, 1])
        self.assertEqual([e.path for e in events(case, "listening")[:3]], [2, 0, 1])
        # These are temporal associations. This legacy log carries no turn label.
        self.assertFalse(any(e.turn for e in real[case]))
        early = events(case, "final")[0]
        reject = events(case, "error")[0]
        self.assertEqual((early.path, reject.path, reject.value), (1, 1, 8))
        self.assertEqual(reject.ms - early.ms, 553)
        responses = events(case, "responding")
        self.assertEqual([e.path for e in responses], [2, 0])
        self.assertEqual(responses[1].ms - responses[0].ms, 11)
        # Later NoSpeech responses cannot invalidate earlier Responding phases.
        self.assertEqual([e.value for e in events(case, "error")], [8, 9, 9])

    def test_only_one_route_activated_in_a_house_with_two(self):
        self.assertEqual({e.path for e in real["native_peer"]}, {1})
        self.assertEqual([e.ms for e in events("native_peer", "responding")], [2133])
        self.assertEqual([e.value for e in events("native_peer", "error")], [9])

    def test_bare_names(self):
        for case, expected in (("name_1", [3961, 3961, 4068]), ("name_2", [4373, 4385, 4353])):
            starts = {e.path: e for e in events(case, "listening")}
            self.assertEqual(starts[0].turn, starts[1].turn)
            self.assertNotEqual(starts[0].turn, starts[2].turn)
            self.assertEqual(len(events(case, "priority_no_session")), 3)
            self.assertFalse(events(case, "responding") or events(case, "final"))
            self.assertEqual(len(events(case, "error")), 3)
            for err in events(case, "error"):
                start = starts[err.path]
                self.assertEqual((err.turn, err.value, err.ms-start.ms),
                                 (start.turn, 9, expected[err.path]))

    def test_gpt_asymmetric_feed(self):
        bursts = []
        for e in real["gpt_peer_only_feed"]:
            if e.kind == "priority":
                self.assertEqual((e.path, e.value), (1, 0))
                bursts.append(0)
            if e.kind == "responding":
                self.assertEqual(e.path, 1)
                bursts[-1] += 1
        self.assertEqual(bursts, [2, 4, 1, 4])

    def test_paths_reordered_between_measurements(self):
        for case, expected in (("native_models", {71: 2, 63: 2, 46: 2}),
                               ("gpt_models", {71: 0, 63: 0, 46: 2}),
                               ("gpt_observer_timeout", {71: 0, 63: 0, 46: 2})):
            caps = {e.path: e.value for e in events(case, "caps")}
            self.assertEqual({caps[e.path]: e.value for e in events(case, "models")}, expected)
        self.assertEqual(events("gpt_observer_timeout", "observer_timeout")[0].path, -1)
        self.assertFalse(events("gpt_observer_timeout", "error"))

    def test_synthetic_evades_decision_by_elimination(self):
        cases = synthetic()
        self.assertEqual(cases["synthetic_single"][:-1], cases["synthetic_reject"][:-1])
        self.assertEqual(cases["synthetic_single"][:-1], cases["synthetic_incomplete"][:-1])
        many = cases["synthetic_many"]
        active = {e.turn for e in many if e.kind == "listening"}
        failed = {e.turn for e in many if e.kind == "error"}
        self.assertEqual(active - failed, {1})  # no grant to this remaining request

    def test_all_prefixes_are_delivered(self):
        seen = []
        check_candidate(seen.append)
        self.assertEqual(len(seen), 194)
        for case in (real, synthetic()):
            for trace in case.values():
                for i in range(len(trace)+1):
                    self.assertIn(tuple(trace[:i]), seen)

    def test_speculative_policies_are_caught(self):
        for signal in ("priority", "priority_no_session", "final", "thinking", "responding",
                       "error", "observer_timeout"):
            with self.subTest(signal=signal), self.assertRaises(AssertionError):
                check_candidate(lambda prefix: next((e.path for e in prefix if e.kind == signal), None))


if __name__ == "__main__":
    unittest.main()
