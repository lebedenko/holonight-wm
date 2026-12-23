# Output arrangement

The private compositor places an enabled desktop output at the desktop's
right edge. It aligns the top edges unless this would strand the new output,
in which case it uses the top of the rightmost edge. Removal of a bridge
display can require a horizontal fallback. Explicit external position changes
on the same set stay under the existing output management policy.

The private output layout global uses the output manager permission and sandbox filter.
It accepts complete logical coordinate pairs in snapshot order, checks the
generation, lock and resource ownership, and rejects overlaps or islands.
Reachability requires positive shared edge length. Only the final layout runs
the normal view, layer, cursor and workspace update path. The owner has 15
seconds to confirm. Destruction, timeout or an interrupted preview restores
surviving monitors before resolving the new set.

Version 2 adds a one-shot pointer output query for shortcut placement.
It returns only the connector name, or an empty string while locked, when
access is revoked or when no output is usable. Version 1 remains supported.

Each confirmed set has an atomically replaced key file in
`$XDG_STATE_HOME/holonight/outputs-v1` (default `~/.local/state`). Sorted
identity hashes make the file independent of discovery order. Missing or
duplicate serial identities use connector names. Reject ambiguous keys,
changed logical sizes and invalid geometry as a unit.

Run the Meson output-arrangement test and the umbrella comparative smoke.
Physical testing covers reconnect, login, pointer crossings and managed views.
