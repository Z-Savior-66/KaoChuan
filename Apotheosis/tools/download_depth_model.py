"""Download the pinned, spatially dynamic Depth Anything V2 Small ONNX export."""
import argparse
import hashlib
from pathlib import Path
import urllib.request

REVISION = "7b0b39796621cf66ed2292fe459082eddbfeb1cd"
SHA256 = "4e456781eac92f7f8e79da50f721f65eb1876a10ed90d59ab2b7d7df04f59e71"
MODEL = "mtbui2010/depth-anything-v2-small-ONNX"


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--directory", type=Path, default=Path(__file__).resolve().parents[2] / "build/Apotheosis/models/depth")
    args = parser.parse_args()
    args.directory.mkdir(parents=True, exist_ok=True)
    target = args.directory / "depth_anything_v2_small_dynamic.onnx"
    if target.exists():
        if digest(target) != SHA256:
            raise RuntimeError(f"Existing model has a different checksum: {target}")
    else:
        temporary = target.with_suffix(".download")
        url = f"https://huggingface.co/{MODEL}/resolve/{REVISION}/model.onnx"
        with urllib.request.urlopen(url, timeout=120) as response, temporary.open("wb") as stream:
            while chunk := response.read(1024 * 1024):
                stream.write(chunk)
        if digest(temporary) != SHA256:
            raise RuntimeError(f"Downloaded model checksum mismatch: {temporary}")
        temporary.replace(target)
    (args.directory / "MODEL-SOURCE.txt").write_text(
        f"Depth Anything V2 Small, Apache-2.0\nExport: https://huggingface.co/{MODEL}\n"
        f"Revision: {REVISION}\nSHA256: {SHA256}\n"
        "Original: https://github.com/DepthAnything/Depth-Anything-V2\n"
        "Input: float32 RGB NCHW, /255 then ImageNet mean/std; H/W multiples of 14.\n"
        "Output: float32 [1,H,W], unnormalised relative inverse depth; larger = nearer.\n",
        encoding="utf-8",
    )
    license_path = args.directory / "LICENSE-Depth-Anything-V2.txt"
    if not license_path.exists():
        with urllib.request.urlopen("https://raw.githubusercontent.com/DepthAnything/Depth-Anything-V2/main/LICENSE", timeout=30) as response:
            license_path.write_bytes(response.read())
    print(f"Verified model: {target.resolve()} ({target.stat().st_size:,} bytes)")


if __name__ == "__main__":
    main()
