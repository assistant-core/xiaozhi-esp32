"""Check aec_report.py on made-up recordings with a known echo path."""
import array
import importlib.util
from pathlib import Path
import random
import unittest

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("aec_report", ROOT / "scripts/aec_report.py")
aec_report = importlib.util.module_from_spec(spec)
spec.loader.exec_module(aec_report)


def recording(ref_gain=0.2, echo=0.3, lag=48, mic_noise=10, unrelated=False):
    """Three seconds: noise bursts of 0.5 s with pauses, echoed into the microphone."""
    rng = random.Random(1)
    clip = lambda x: max(-32768, min(32767, int(x)))
    source = [rng.gauss(0, 10000) if i // 8000 % 2 else 0.0 for i in range(48000)]
    other = [rng.gauss(0, 10000) for _ in source] if unrelated else source
    samples = array.array("h")
    for i, value in enumerate(source):
        heard = other[i - lag] * echo if 0 <= i - lag < len(other) else 0
        samples.append(clip(heard + rng.gauss(0, mic_noise)))
        samples.append(clip(value * ref_gain + rng.gauss(0, 3)))
    return aec_report.analyze(samples)


class AecReportTest(unittest.TestCase):
    def assert_finding(self, result, text):
        found = aec_report.findings(result)
        self.assertEqual(len(found), 1, found)
        self.assertIn(text, found[0])

    def test_good(self):
        result = recording()
        self.assertEqual(result["lag_ms"], 3)
        self.assertGreater(result["correlation"], 0.9)
        self.assert_finding(result, "looks usable")

    def test_problems(self):
        self.assert_finding(recording(ref_gain=0), "No playback in channel 2")
        self.assert_finding(recording(ref_gain=0.01), "is weak")
        self.assert_finding(recording(ref_gain=2), "reference clips")
        self.assert_finding(recording(echo=2), "microphone clips")
        self.assert_finding(recording(unrelated=True), "hardly match")
        self.assert_finding(recording(lag=-48), "ahead of the reference")


if __name__ == "__main__":
    unittest.main()
