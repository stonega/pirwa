/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include <spice-client.h>

#define PIRWA_TYPE_CLIPBOARD (pirwa_clipboard_get_type ())
G_DECLARE_FINAL_TYPE (PirwaClipboard, pirwa_clipboard, PIRWA, CLIPBOARD, GObject)

#define PIRWA_CLIPBOARD_MAX_BYTES (16u * 1024u * 1024u)

PirwaClipboard *pirwa_clipboard_new (void);
void pirwa_clipboard_set_channel (PirwaClipboard *self, SpiceMainChannel *channel);
void pirwa_clipboard_set_host (PirwaClipboard *self, GtkWindow *host);
void pirwa_clipboard_agent_updated (PirwaClipboard *self);
void pirwa_clipboard_sync_host (PirwaClipboard *self, gboolean force);

/* Pure protocol conversion helpers exposed for headless unit tests. */
gsize pirwa_clipboard_formats_to_spice (GdkContentFormats *formats, guint32 *types, gsize capacity);
GdkContentFormats *pirwa_clipboard_spice_to_formats (const guint32 *types, gsize ntypes);
guint32 pirwa_clipboard_mime_to_spice (const char *mime_type);
const char *const *pirwa_clipboard_spice_to_mimes (guint32 spice_type);
GBytes *pirwa_clipboard_text_to_guest (const char *text, gboolean crlf, gsize max_bytes);
GBytes *pirwa_clipboard_text_from_guest (const guint8 *data, gsize size, gboolean crlf,
                                         gsize max_bytes);
