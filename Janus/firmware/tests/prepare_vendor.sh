#!/bin/sh
# Prepare the same USB sources used by the release cross-build.
set -eu
cd "$(dirname "$0")/.."
SOURCE=${EVT_ZIP:-${EVT:-../../build/wch-downloads/CH32V407EVT.ZIP}}
python3 tools/prepare_clone_vendor.py "$SOURCE" tests/vendor/usb
