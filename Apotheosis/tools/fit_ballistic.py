"""Estimate an editable mouse-count timeline from calibrated game recordings.

Usage: python fit_ballistic.py session.json output.csv
Requires numpy and OpenCV with video decoding. A session looks like this:

{
  "roi": [0.10, 0.14, 0.90, 0.64],
  "calibration": [
    {"before": "before-x.png", "after": "after-x.png", "counts": [50, 0]},
    {"before": "before-y.png", "after": "after-y.png", "counts": [0, 50]}
  ],
  "samples": [
    {"video": "sample-1.mp4", "start_ms": 1000, "end_ms": 2400}
  ]
}

Paths are relative to the manifest. Each calibration pair records a known device
movement in a stationary scene. Use the same video size, field of view, zoom
and input settings for calibration and samples. Pick a background ROI clear of
the HUD and foreground, and bracket each burst from just before the first shot
through the last shot. Entering several aligned samples reduces shot-to-shot
variation. The output represents correction of visible view displacement.
"""
from __future__ import annotations

import argparse
import json
from dataclasses import dataclass
from pathlib import Path

import cv2 as cv
import numpy as np


class UnreliableMotion(ValueError):
    """The visible background could not be measured reliably."""


@dataclass
class Keyframe:
    image: np.ndarray
    points: np.ndarray
    transform: np.ndarray


@dataclass
class Trace:
    times: np.ndarray
    shifts: np.ndarray
    frame_period: float
    missed_frames: int


IDENTITY = np.eye(3, dtype=np.float64)
FLOW_OPTIONS = {"winSize": (25, 25), "maxLevel": 4}
DEFAULT_REGION = (0.10, 0.14, 0.90, 0.64)
MAX_STEPS = 4096
MAX_DURATION_MS = 180_000


def image_mask(shape: tuple[int, ...], fractions: list[float] | tuple[float, ...]) -> np.ndarray:
    left, top, right, bottom = fractions
    if not (0 <= left < right <= 1 and 0 <= top < bottom <= 1):
        raise ValueError("roi must be [left, top, right, bottom] as fractions between 0 and 1")
    h, w = shape[:2]
    mask = np.zeros((h, w), dtype=np.uint8)
    mask[round(h * top):round(h * bottom), round(w * left):round(w * right)] = 255
    return mask


def keyframe(gray: np.ndarray, mask: np.ndarray, transform: np.ndarray = IDENTITY) -> Keyframe:
    points = cv.goodFeaturesToTrack(gray, maxCorners=200, qualityLevel=0.012, minDistance=9, mask=mask)
    if points is None or len(points) < 18:
        raise UnreliableMotion("too few background features in the ROI")
    return Keyframe(gray, points, transform)


def estimate_motion(
    reference: Keyframe, target: np.ndarray, initial: np.ndarray | None = None
) -> np.ndarray:
    points = reference.points
    guess = None if initial is None else cv.transform(points, initial[:2]).astype(np.float32)
    flags = 0 if guess is None else cv.OPTFLOW_USE_INITIAL_FLOW
    tracked, forward, _ = cv.calcOpticalFlowPyrLK(
        reference.image, target, points, guess, flags=flags, **FLOW_OPTIONS
    )
    if tracked is None or forward is None:
        raise UnreliableMotion("background tracking failed")
    back, backward, _ = cv.calcOpticalFlowPyrLK(
        target, reference.image, tracked, points.copy(),
        flags=cv.OPTFLOW_USE_INITIAL_FLOW, **FLOW_OPTIONS
    )
    if back is None or backward is None:
        raise UnreliableMotion("background tracking could not be verified")
    round_trip = np.linalg.norm((back - points).reshape(-1, 2), axis=1)
    keep = (forward.ravel() != 0) & (backward.ravel() != 0) & (round_trip <= 1.5)
    start, end = points[keep].reshape(-1, 2), tracked[keep].reshape(-1, 2)
    if len(start) < 14:
        raise UnreliableMotion("too few features survived forward/backward tracking")

    affine, inliers = cv.estimateAffinePartial2D(start, end, method=cv.RANSAC, ransacReprojThreshold=2.5)
    if affine is None or inliers is None:
        raise UnreliableMotion("the background has no consistent motion")
    used = inliers.ravel() != 0
    if np.count_nonzero(used) < 14 or np.mean(used) < 0.62:
        raise UnreliableMotion("inconsistent background motion or foreground occlusion")
    original_span = np.maximum(np.ptp(points.reshape(-1, 2), axis=0), 1)
    if np.any(np.ptp(start[used], axis=0) < original_span * 0.32):
        raise UnreliableMotion("tracked features cover too little of the original region")

    scale = np.hypot(affine[0, 0], affine[1, 0])
    roll = np.rad2deg(np.arctan2(affine[1, 0], affine[0, 0]))
    if not 0.92 <= scale <= 1.08 or abs(roll) > 9:
        raise UnreliableMotion("large zoom or roll during the sample")
    return np.vstack((affine, IDENTITY[2]))


def image_center(shape: tuple[int, ...]) -> np.ndarray:
    h, w = shape[:2]
    return np.array([(w - 1) / 2, (h - 1) / 2, 1.0])


def read_gray(path: Path) -> np.ndarray:
    image = cv.imdecode(np.frombuffer(path.read_bytes(), dtype=np.uint8), cv.IMREAD_GRAYSCALE)
    if image is None:
        raise ValueError(f"cannot decode calibration image: {path}")
    return image


def calibrate(specs: list[dict], base: Path, roi: list[float]) -> tuple[np.ndarray, tuple[int, int], float]:
    counts, shifts = [], []
    shape = None
    for spec in specs:
        before = read_gray(base / spec["before"])
        after = read_gray(base / spec["after"])
        if shape is None:
            shape = before.shape
        if before.shape != shape or after.shape != shape:
            raise ValueError("calibration images must all have the same dimensions")
        reference = keyframe(before, image_mask(shape, roi))
        transform = estimate_motion(reference, after)
        center = image_center(shape)
        counts.append(spec["counts"])
        shifts.append((transform @ center - center)[:2])
    inputs, observed = np.asarray(counts, dtype=float), np.asarray(shifts, dtype=float)
    if len(inputs) < 2 or inputs.shape != observed.shape or not np.all(np.isfinite(inputs)):
        raise ValueError("calibration needs finite X/Y input counts in at least two independent pairs")
    model, _, rank, _ = np.linalg.lstsq(inputs, observed, rcond=None)
    if rank != 2 or np.linalg.cond(inputs) > 30:
        raise ValueError("calibration moves must cover both axes with comparable magnitudes")
    if np.min(np.linalg.norm(observed, axis=1)) < 7 or np.linalg.cond(model) > 35:
        raise UnreliableMotion("calibration moves are too small or the screen-to-input map is singular")
    residual = float(np.sqrt(np.mean(np.sum((inputs @ model - observed) ** 2, axis=1))))
    if residual > max(2.0, 0.12 * np.median(np.linalg.norm(observed, axis=1))):
        raise UnreliableMotion("calibration moves disagree; check zoom, sensitivity and background ROI")
    return model.T, shape, residual


def measure_video(spec: dict, base: Path, shape: tuple[int, int], roi: list[float]) -> Trace:
    path = base / spec["video"]
    begin, end = float(spec["start_ms"]), float(spec["end_ms"])
    if not np.isfinite(begin + end) or not (0 <= begin < end <= begin + MAX_DURATION_MS):
        raise ValueError(f"invalid video interval: {path}")
    stream = cv.VideoCapture(str(path), cv.CAP_FFMPEG)
    if not stream.isOpened():
        raise ValueError(f"cannot open video: {path}")
    mask, center = image_mask(shape, roi), image_center(shape)
    times, positions, frame_times = [], [], []
    anchor = None
    relative, absolute = IDENTITY, IDENTITY
    anchor_age = 0
    missed = 0
    try:
        while True:
            available, frame = stream.read()
            if not available:
                break
            stamp = stream.get(cv.CAP_PROP_POS_MSEC)
            if not np.isfinite(stamp):
                raise ValueError(f"video timestamp is unavailable: {path}")
            if stamp < begin:
                continue
            if stamp > end + 0.1:
                break
            if frame_times and stamp <= frame_times[-1]:
                raise ValueError(f"video timestamps are not increasing: {path}")
            frame_times.append(stamp)
            if frame.shape[:2] != shape:
                raise ValueError(f"video and calibration dimensions differ: {path}")
            gray = cv.cvtColor(frame, cv.COLOR_BGR2GRAY)
            if anchor is None:
                anchor = keyframe(gray, mask)
            else:
                try:
                    relative = estimate_motion(anchor, gray, relative)
                except UnreliableMotion as error:
                    missed += 1
                    if stamp - times[-1] <= 75:
                        continue
                    raise UnreliableMotion(f"{path.name} at {stamp:.1f} ms: {error}") from error
                absolute = relative @ anchor.transform
                anchor_age += 1
                if anchor_age >= 20 or np.linalg.norm((relative @ center - center)[:2]) > min(shape) * 0.09:
                    try:
                        refreshed = keyframe(gray, mask, absolute)
                    except UnreliableMotion:
                        pass
                    else:
                        anchor, relative, anchor_age = refreshed, IDENTITY, 0
            times.append(stamp)
            positions.append((absolute @ center - center)[:2])
    finally:
        stream.release()
    if len(times) < 4 or missed > len(frame_times) * 0.18:
        raise UnreliableMotion(f"too few reliable frames: {path}")
    frame_period = float(np.median(np.diff(frame_times)))
    if np.max(np.diff(times)) > max(75.0, 2.25 * frame_period):
        raise UnreliableMotion(f"video has a gap too long to estimate the missing movement: {path}")
    if times[0] - begin > 1.5 * frame_period or end - times[-1] > 1.5 * frame_period:
        raise UnreliableMotion(f"video does not cover the start and end of the requested interval: {path}")
    return Trace(np.asarray(times) - begin, np.asarray(positions), frame_period, missed)


def fit(traces: list[Trace], screen_per_count: np.ndarray) -> tuple[list[tuple[int, int, int]], dict]:
    if not traces:
        raise ValueError("at least one firing sample is required")
    period = max(trace.frame_period for trace in traces)
    finish = min(trace.times[-1] for trace in traces)
    if not np.isfinite(period) or period < 1 or finish < 3 * period:
        raise UnreliableMotion("recordings have insufficient timing resolution")
    interval_count = int(finish // period)
    if interval_count + 1 > MAX_STEPS:
        raise ValueError("recordings exceed the supported number of output steps")
    grid = np.arange(1, interval_count + 1) * period
    # Include the last measured position if it has a distinct integer deadline.
    if round(float(finish)) > round(float(grid[-1])):
        grid = np.append(grid, finish)

    runs = []
    for trace in traces:
        shifts = np.column_stack([np.interp(grid, trace.times, trace.shifts[:, axis]) for axis in range(2)])
        runs.append(np.linalg.solve(screen_per_count, -shifts.T).T)
    runs = np.stack(runs)
    model = np.median(runs, axis=0)
    residuals = np.sqrt(np.mean(np.sum((runs - model) ** 2, axis=2), axis=1))
    variation = float(np.median(residuals))
    excursion = float(np.max(np.linalg.norm(model, axis=1)))
    if excursion < 2:
        raise UnreliableMotion("no repeatable visible view displacement to compensate")
    if variation > max(2.0, excursion * 0.24):
        raise UnreliableMotion("sample trajectories disagree; retake under the same conditions")

    integer_counts = np.rint(model).astype(int)
    deltas = np.diff(integer_counts, axis=0, prepend=[[0, 0]])
    if np.max(np.abs(deltas)) > 2048:
        raise UnreliableMotion("a predicted step exceeds the target format range")
    rows = []
    last_movement = 0
    for now, (dx, dy) in zip(np.rint(grid).astype(int), deltas):
        if dx or dy:
            rows.append((int(now) - last_movement, int(dx), int(dy)))
            last_movement = int(now)
    end_time = round(float(grid[-1]))
    if last_movement < end_time:
        rows.append((end_time - last_movement, 0, 0))
    if last_movement == 0 or len(rows) > MAX_STEPS or any(wait > 60_000 for wait, _, _ in rows):
        raise UnreliableMotion("the measured timeline cannot be represented as timed movement")
    return rows, {
        "samples": len(traces),
        "median_frame_period_ms": round(period, 3),
        "median_between_sample_rms_counts": round(variation, 3) if len(traces) > 1 else None,
        "duration_ms": end_time,
        "missed_frames": [trace.missed_frames for trace in traces],
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=Path, help="calibration image pairs and video time ranges")
    parser.add_argument("output", type=Path, help="new wait_ms,dx,dy CSV file")
    args = parser.parse_args()
    try:
        inputs = json.loads(args.manifest.read_text(encoding="utf-8-sig"))
        roi = inputs.get("roi", DEFAULT_REGION)
        matrix, shape, calibration_error = calibrate(inputs["calibration"], args.manifest.parent, roi)
        traces = [measure_video(sample, args.manifest.parent, shape, roi) for sample in inputs["samples"]]
        rows, report = fit(traces, matrix)
        csv = "wait_ms,dx,dy\n" + "".join(f"{wait},{dx},{dy}\n" for wait, dx, dy in rows)
        with args.output.open("x", encoding="utf-8", newline="\n") as handle:
            handle.write(csv)
    except (ValueError, KeyError, TypeError, OSError, cv.error, np.linalg.LinAlgError) as error:
        parser.exit(1, f"{error}\n")
    report["calibration_rms_px"] = round(calibration_error, 3)
    report["screen_px_per_mouse_count"] = matrix.tolist()
    report["steps"] = len(rows)
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()

