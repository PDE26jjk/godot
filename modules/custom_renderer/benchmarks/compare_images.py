#!/usr/bin/env python3

import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image


def parse_arguments() -> argparse.Namespace:
    parser = argparse.ArgumentParser()
    parser.add_argument("expected", type=Path)
    parser.add_argument("actual", type=Path)
    parser.add_argument(
        "--threshold-percent",
        type=float,
        default=0.001,
        help="Maximum percentage of pixels allowed to differ.",
    )
    parser.add_argument(
        "--max-channel-delta",
        type=int,
        default=128,
        help="Maximum per-channel error allowed at every differing pixel.",
    )
    return parser.parse_args()


def load_rgba(path: Path) -> np.ndarray:
    return np.asarray(Image.open(path).convert("RGBA"), dtype=np.int16)


def main() -> int:
    arguments = parse_arguments()
    expected = load_rgba(arguments.expected)
    actual = load_rgba(arguments.actual)
    if expected.shape != actual.shape:
        print(json.dumps({
            "status": "failed",
            "reason": "image_size_mismatch",
            "expected_shape": list(expected.shape),
            "actual_shape": list(actual.shape),
        }))
        return 1

    channel_delta = np.abs(expected - actual)
    pixel_delta = channel_delta.max(axis=2)
    different_pixels = int(np.count_nonzero(pixel_delta))
    total_pixels = int(pixel_delta.size)
    ratio_percent = different_pixels * 100.0 / total_pixels
    max_channel_delta = int(channel_delta.max())
    passed = ratio_percent <= arguments.threshold_percent and \
        max_channel_delta <= arguments.max_channel_delta
    print(json.dumps({
        "status": "passed" if passed else "failed",
        "different_pixels": different_pixels,
        "total_pixels": total_pixels,
        "ratio_percent": ratio_percent,
        "threshold_percent": arguments.threshold_percent,
        "max_channel_delta": max_channel_delta,
        "max_allowed_channel_delta": arguments.max_channel_delta,
    }))
    return 0 if passed else 2


if __name__ == "__main__":
    raise SystemExit(main())
