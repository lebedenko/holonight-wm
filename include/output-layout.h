/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include <stdbool.h>

void output_layout_init(void);
void output_layout_sync(void);
void do_output_layout_change(void);
bool output_layout_busy(void);
void output_layout_cancel(void);
