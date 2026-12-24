"""Prepare clone-enabled USB vendor files from the unmodified WCH EVT ZIP.

Usage: python prepare_clone_vendor.py CH32V407EVT.ZIP output/usb
The script copies only named source files and preserves WCH copyright headers.
"""
from pathlib import Path
from contextlib import nullcontext
from zipfile import ZipFile
import re
import subprocess
import sys

archive, output = Path(sys.argv[1]), Path(sys.argv[2])
output.mkdir(parents=True, exist_ok=True)
host_files = ('ch32v407_usbhs_host.c', 'ch32v407_usbhs_host.h', 'usb_host_config.h',
              'usb_host_hid.c', 'usb_host_hid.h', 'usb_host_hub.c', 'usb_host_hub.h', 'app_km.c', 'app_km.h')
with (ZipFile(archive) if archive.is_file() else nullcontext()) as source:
    files = [(name, 'Host/HOST_KM/User/USB_Host/') for name in host_files]
    files += [(name, 'Device/CompositeKM/User/') for name in
              ('ch32v407_usbhs_device.c', 'ch32v407_usbhs_device.h')]
    for name, folder in files:
        raw = source.read('EVT/EXAM/USBHS/' + folder + name) if source else (archive / 'USBHS' / folder / name).read_bytes()
        text = raw.decode('utf-8').replace('\r', '')
        # Both stacks must use the controller choice from usb_hs_select.h.
        lines = text.splitlines(keepends=True)
        start = next((i for i, line in enumerate(lines) if line.strip() == '#ifndef USBHS_CONTROLLER'), None)
        if start is not None:
            depth = 0
            for end in range(start, len(lines)):
                line = lines[end].lstrip()
                if line.startswith('#if'):
                    depth += 1
                elif line.startswith('#endif'):
                    depth -= 1
                    if not depth:
                        del lines[start:end + 1]
                        break
            text = ''.join(lines)
        if name == 'usb_host_config.h':
            text, count = re.subn(r'(?m)^(#define\s+DEF_DEBUG_PRINTF\s+)[01][ \t]*$', r'\g<1>0', text)
            if count != 1:
                raise SystemExit('Unknown debug configuration layout')
            text, count = re.subn(r'(?m)^#define\s+DEF_INTERFACE_NUM_MAX\s+4[ \t]*$',
                '#define DEF_INTERFACE_NUM_MAX JANUS_HOST_MAX_INTERFACES', text)
            if count != 1:
                raise SystemExit('Unknown host interface capacity layout')
            text = '#include "host_limits.h"\n' + text
        if name == 'ch32v407_usbhs_host.c':
            text = re.sub(r'\bUSBHS_RCC_Init\b', 'USBHSH_RCC_Init', text)
            text = re.sub(r'\bRCC_HBPeriph_USBHS\b', 'RCC_HBPeriph_USBHSH', text)
            text = re.sub(r'\bRCC_UTMIcmd\b', 'RCC_Host_UTMIcmd', text)
        if name.endswith('.c'):
            text = '#include "usb_hs_select.h"\n#include "usb_stack_app.h"\n' + text
            text = text.replace('#include "usbd_composite_km.h"', '/* Application symbols supplied by dev_hid.c. */')
        if name == 'app_km.c':
            text = '#include "host_hid.h"\n' + text
            # Only bootstrap the application callbacks; the patcher installs the
            # per-device descriptors, parser, EP0 proxy and polling cadence.
            anchor = '            if( s == ERR_SUCCESS )\n            {'
            begin = text.index('uint8_t KM_DealHidReportDesc(')
            end = text.index('uint8_t USBH_EnumHidDevice(', begin)
            part = text[begin:end]
            if part.count(anchor) != 1:
                raise SystemExit('Unknown HID report capture layout')
            part = part.replace(anchor, anchor + '\n                host_hid_on_report_desc( index, num, Com_Buf, HostCtl[index].Interface[num].HidDescLen );', 1)
            text = text[:begin] + part + text[end:]
            anchor = '                            if( s == ERR_SUCCESS )\n                            {'
            begin = text.index('s = USBH_GetHidData( usb_port, index, intf_num, in_num, Com_Buf, &len );')
            pos = text.index(anchor, begin)
            text = text[:pos] + text[pos:].replace(anchor, anchor + '\n                                host_hid_on_report( index, intf_num, Com_Buf, len );', 1)
            begin = text.index('s = USBH_EnumHidDevice(')
            pos = text.index('RootHubDev[ usb_port ].bStatus = ROOT_DEV_SUCCESS;', begin)
            text = text[:pos] + 'host_hid_on_device(RootHubDev[usb_port].DeviceIndex,1u,\n                            (uint16_t)(DevDesc_Buf[8]|((uint16_t)DevDesc_Buf[9]<<8)),\n                            (uint16_t)(DevDesc_Buf[10]|((uint16_t)DevDesc_Buf[11]<<8)));\n                        ' + text[pos:]
            anchor = 'else if( s == ROOT_DEV_DISCONNECT )\n        {'
            if text.count(anchor) != 1:
                raise SystemExit('Unknown device detach layout')
            text = text.replace(anchor, anchor + '\n            host_hid_forget_device(RootHubDev[usb_port].DeviceIndex);', 1)
        (output / name).write_text(text, encoding='utf-8', newline='\n')
subprocess.run([sys.executable, str(Path(__file__).with_name('patch_clone_vendor.py')), str(output)], check=True)
print('Prepared USB source from original EVT:', output)
