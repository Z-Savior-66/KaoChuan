Host runtime test boundary

Only vendor USB I/O and hardware registers are simulated. The test compiles the
real host_hid.c, host_hub_km002.c, hid_report_map.c and state.c together.
The stub structures expose only fields used by these modules; they are not an ABI
replacement for the WCH headers. The firmware must also cross-compile against the
real vendor headers, including the fallback-result collision guard.

Coverage: idle poll must not re-enumerate, FS fallback occurs once, the port-2
bitmap enumerates slot 1, simulated mouse reports reach merged output, HS devices
retain their speed, and failed fallback does not loop or disable the shared PLL.
These tests do not establish physical USB compatibility, SPLIT or PRE support.

The runtime suite also covers multiple device/interface maps, Consumer reports
being ignored, 16-bit Y not becoming a wheel, insertion order, aggregate held
buttons/keys, quick replacement and removal of one device preserving another.
