"""Migrate an assembled vendor app_km.c to device/interface-aware HID callbacks."""
from pathlib import Path
import re
import sys

def patch(directory: Path) -> None:
    path = directory / "app_km.c"
    original = text = path.read_text(encoding="utf-8")
    replacements = {
        "host_hid_on_report_desc( ( HostCtl[ index ].Interface[ num ].Type == DEC_KEY ) ? 1u : 0u,":
            "host_hid_on_report_desc( index, num,",
        "host_hid_on_report( ( HostCtl[ index ].Interface[ intf_num ].Type == DEC_KEY ) ? 1u : 0u,":
            "host_hid_on_report( index, intf_num,",
        "host_hid_on_device( 1u, 1u, km_vid, km_pid );":
            "host_hid_on_device( km_idx, 1u, km_vid, km_pid );",
        "host_hid_on_device( 0u, 1u, km_vid, km_pid );":
            "host_hid_on_device( km_idx, 1u, km_vid, km_pid );",
        "host_hid_on_device( 1u, 0u, 0u, 0u );\n            host_hid_on_device( 0u, 0u, 0u, 0u );":
            "host_hid_forget_device( RootHubDev[ usb_port ].DeviceIndex );",
    }
    for before, after in replacements.items():
        text = text.replace(before, after)
    if re.search(r"host_hid_on_report(?:_desc)?\s*\(\s*\(", text):
        raise SystemExit("Legacy HID callbacks remain; inspect vendor source before building")
    if ("host_hid_on_report_desc( index, num," not in text and
            "return host_hid_capture_reports(usb_port, index, ep0_size);" not in text):
        raise SystemExit("Missing HID report-descriptor capture")
    if not re.search(r"host_hid_on_(?:report|packet)\( index, intf_num,",text):
        raise SystemExit("Missing input packet callback")
    if text != original:
        path.write_text(text, encoding="utf-8", newline="\n")
    print(f"Device/interface HID callbacks verified: {path}")

if __name__ == "__main__":
    patch(Path(sys.argv[1]))
