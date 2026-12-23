# Workspace placement

Membership v5 extends the private layout subscription. Output IDs last for
one output lifetime. Changes in topology or usable area invalidate the batch
generation. The compositor publishes policy with each observed view and
calculates edge and region destinations using its normal tiling functions.

The client submits one place request on the original observation. Check
permissions, lock, workspace, output, generation, rules and geometry before
moving the view. A closed observation stays terminal. Keep the current
workspace and use the existing focus fallback when moving its active window
away. Completion reports application of the request. Layout batches report
committed geometry after clients handle configure events.

Run the coordinated comparative smoke test against stock and private labwc.
Check older observations, stale requests, managed transfers and output changes.
