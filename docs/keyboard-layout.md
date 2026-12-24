# Desktop keyboard layouts

The physical keyboard group owns the working keymap. The initial unmanaged
snapshot uses XKB environment names, the effective group count and the XML
scope. The first successful apply transfers ownership to keyboard.ini.
Only group switching options are replaced. A single layout retains the
shortcut preference without installing a toggle.

Validate the generation and permission on every request, then parse the
ordered pairs and compile the full keymap. Check the resulting group count.
Keep the previous map and modifier masks while installing the candidate
and writing the file atomically. Roll back on failure. Only a successful
commit updates memory, generation and observers.

Store a selection on physical group changes with a focused application.
Keep anonymous selections on the view until its identity arrives. An existing
application selection wins over the temporary view selection. App IDs and
XWayland classes share the view identity field. Scope changes reset both
stores. Other edits remap indices through layout and variant pairs.
Notify unfocused keyboards after replacement and on bind for Shell restarts.

The version 2 select_layout request switches the active group without
writing preferences. Check permission, lock state, generation, group index
and XKB name before switching. A popup selection explicitly updates the
application or window beneath the layer surface.

Run the keyboard-config Meson test for XKB cycling, validation, remapping
and file round trips. Exercise focus, hotplug and locking in a disposable
desktop session with the System Services probe.
