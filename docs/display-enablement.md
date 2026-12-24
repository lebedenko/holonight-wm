# M10 display enablement

The private output layout global uses labwc's desktop output list for discovery.
It skips the compositor fallback and non-desktop connectors. Layout membership
defines enablement, so DPMS keeps a monitor in the snapshot. A disabled head
retains its logical box and last configured timing even if DRM clears the mode.

Version 4 adds an enablement event after each configuration and a five-integer
request per connected monitor. Earlier bindings see and submit only active
heads. Check the entire draft before changing hardware. The enabled subset must
be nonempty, connected by shared edges and free of overlaps.

When only one monitor needs a hardware change and it is being enabled,
use labwc's per-output test and commit path. This lets wlroots prepare the
first frame on a disabled DRM connector while leaving the other GPU alone.
Keep batch testing and commit for changes spanning several monitors.
Verify hardware state before attaching scene outputs and evacuating disabled
ones. Reuse labwc's workspace, layer, cursor and view
updates. Roll back the captured state on preview interruption. Retry failed
heads individually and prefer eDP, LVDS or DSI if no enabled monitor survives.
The virtual fallback remains labwc's responsibility.

When a single newly enabled monitor disappears during preview, allow up to
three seconds for its connection to return within the original 15 seconds.
The remaining monitors must still provide a usable, unchanged preview.
Block Keep during the gap. Resume once for the same identity and compatible
modes, restoring the preview geometry and binding rollback to the new output.
Other topology changes, including loss of the only active monitor, still
interrupt the preview immediately.

Only Keep atomically replaces the complete set's file in outputs-v3. The v3
list adds an enabled bit to the [M9 record](display-modes.md). An absent file
permits lookup in outputs-v2 then outputs-v1 with all monitors active. Reject
the whole profile on any invalid record. Recovery and discovery never write it.

Run the Meson output-arrangement test for validation, profile migration and
injected hardware failures. Use the umbrella smoke test for protocol lifetime,
physical output simulation and restart.
