/*
 * Xournal++
 *
 * Unified Modern Studio styling, 144 DPI calibration, and Win11 dark titlebar
 * integration for all Settings & configuration dialogs.
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <gtk/gtk.h>

namespace ModernDialogStyler {
void apply(GtkWindow* win, GtkWindow* parent = nullptr);
}  // namespace ModernDialogStyler
