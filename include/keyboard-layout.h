/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
struct view;
void keyboard_layout_init(void);
void keyboard_layout_finish(void);
void keyboard_layout_reload(void);
void keyboard_layout_focus(struct view *view);
void keyboard_layout_identity(struct view *view);
void keyboard_layout_changed(unsigned index);
void keyboard_publish_modifiers(void);
