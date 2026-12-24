# M9 display transactions

The private output layout global inherits the output manager permission.
Version 3 adds hardware modes and a configure request. Each output has an
ordered mode list. Index zero keeps its current timing, even on a nested
backend with no hardware modes. Compare physical dimensions, exact mHz,
ordered mode metadata, transform, scale and logical boxes before accepting
a generation. The earlier position and pointer requests remain available.

Capture values instead of retaining backend mode pointers across requests.
Rebuild changed state fields, test all heads together, commit, verify and run
the same layout processing used by output management. Preserve existing
transform, adaptive sync and color state. Suppress intermediate processing.
Only the owner can confirm within 15 seconds. Reject competing management
writes. On failure, lock, disconnect, expiry or owner loss, restore surviving
heads. If a batch fails, retry individual heads, recover working timings and
report the observed layout with degraded status to a surviving owner.

The outputs-v2 directory under the user's HoloNight state directory retains
M8's sorted identity keys. Each v2 record contains x, y, physical width,
height, mHz and a fixed-mode flag. The scale group holds decimal scale by
identity. Only restore an advertised exact match or an unchanged custom mode.
Resolve once at idle after topology changes. Read outputs-v1 only when the
new file is absent. Save by atomic replacement only on Keep.

Exercise the Meson output-arrangement fixtures and umbrella headless smoke.
The user confirmed that physical mode changes and recovery passed on the
laptop and external monitor. Repeat these checks on new hardware to verify
link bandwidth and modesets.
