#!/usr/bin/env python3
"""Judge a board's echo reference from a recording made with audio_debug_server.py.

The recording is what the AEC gets: 16 kHz, channel 1 the microphone, channel 2
the playback reference. Record a reply in a quiet room, without talking over it.
"""
import argparse
import array
import math
import sys
import wave
from itertools import accumulate
from operator import mul

RATE = 16000
FRAME = RATE // 100  # 10 ms
CLIP = 32700
MAX_LAG = RATE * 40 // 1000


def dbfs(value):
    return 20 * math.log10(value / 32768) if value > 0 else -120.0


def rms(samples):
    return math.sqrt(sum(map(mul, samples, samples)) / len(samples)) if samples else 0.0


def percentile(values, share):
    return sorted(values)[min(len(values) - 1, int(len(values) * share))]


def correlate(mic, ref):
    """Strongest correlation of the two and its lag; positive: the microphone is later."""
    best, best_lag = 0.0, 0
    middle = ref[MAX_LAG:len(ref) - MAX_LAG]
    ref_energy = sum(map(mul, middle, middle))
    energy_until = list(accumulate(map(mul, mic, mic), initial=0))
    for lag in range(-MAX_LAG, MAX_LAG + 1):
        begin, end = MAX_LAG + lag, MAX_LAG + lag + len(middle)
        part = mic[begin:end]
        energy = (energy_until[end] - energy_until[begin]) * ref_energy
        value = abs(sum(map(mul, part, middle))) / math.sqrt(energy) if energy else 0.0
        if value > best:
            best, best_lag = value, lag
    return best, best_lag


def analyze(samples):
    """samples: interleaved microphone and reference."""
    mic, ref = samples[0::2], samples[1::2]
    count = min(len(mic), len(ref)) // FRAME
    if count < 100:
        raise ValueError("record at least one second")
    mic_db = [dbfs(rms(mic[i * FRAME:(i + 1) * FRAME])) for i in range(count)]
    ref_db = [dbfs(rms(ref[i * FRAME:(i + 1) * FRAME])) for i in range(count)]
    # Speech has pauses, so the quietest tenth is the reference's own noise.
    floor = percentile(ref_db, 0.1)
    playing = [i for i in range(count) if ref_db[i] > max(floor + 15, -65)]
    result = {
        "seconds": count / 100, "playing_seconds": len(playing) / 100, "ref_floor_db": floor,
        "ref_peak_db": dbfs(max(map(abs, ref))), "mic_peak_db": dbfs(max(map(abs, mic))),
        "ref_clipped": sum(abs(x) >= CLIP for x in ref),
        "mic_clipped": sum(abs(x) >= CLIP for x in mic),
    }
    if len(playing) < 50:
        return result
    result["ref_level_db"] = percentile([ref_db[i] for i in playing], 0.5)
    result["mic_level_db"] = percentile([mic_db[i] for i in playing], 0.5)
    # The loudest two seconds of playback. Voiced speech repeats itself, so in a
    # shorter window the delay can be off by one period of the voice.
    width = min(200, count)
    start = max(range(count - width + 1), key=lambda i: sum(ref_db[i:i + width]))
    window = slice(start * FRAME, (start + width) * FRAME)
    result["correlation"], lag = correlate(mic[window], ref[window])
    result["lag_ms"] = lag * 1000 / RATE
    return result


def findings(r):
    if "ref_level_db" not in r:
        return ["No playback in channel 2: nothing was playing, or it is the wrong slot or not "
                "wired. The AEC cannot work without it."]
    found = []
    if r["ref_clipped"]:
        found.append("The reference clips: lower its gain, or the codec volume if it is at 0 dB.")
    elif r["ref_peak_db"] < -30:
        found.append("The reference is weak even at its peak: raise its gain "
                     "in 6 dB steps (BoxAudioCodec: reference_gain_channel 2 and reference_gain).")
    if r["mic_clipped"]:
        found.append("The microphone clips on the echo, which the AEC cannot undo: "
                     "lower input_gain or the top volume.")
    if r["correlation"] < 0.2:
        found.append("Microphone and reference hardly match: distortion, a noisy room, "
                     "or channel 2 is not the speaker signal.")
    elif r["lag_ms"] < -0.5:  # filters in the path move it by about 0.1 ms
        found.append("The microphone is ahead of the reference: check the reference path.")
    return found or ["The reference looks usable. Next, compare the AEC settings by ear."]


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("wav", nargs="+")
    for path in parser.parse_args().wav:
        with wave.open(path, "rb") as f:
            if (f.getnchannels(), f.getsampwidth(), f.getframerate()) != (2, 2, RATE):
                sys.exit(f"{path}: need 16-bit stereo at {RATE} Hz")
            samples = array.array("h", f.readframes(f.getnframes()))
        if sys.byteorder == "big":
            samples.byteswap()
        try:
            result = analyze(samples)
        except ValueError as error:
            sys.exit(f"{path}: {error}")
        print(path)
        for key, value in result.items():
            print(f"  {key:16} {value:.2f}" if isinstance(value, float) else f"  {key:16} {value}")
        for line in findings(result):
            print(f"  -> {line}")


if __name__ == "__main__":
    main()
