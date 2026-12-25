/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pirwa-clipboard.h"
#include <spice/vd_agent.h>
#include <string.h>

static void
test_formats_to_spice (void)
{
  const char *mimes[]
      = { "text/plain;charset=utf-8", "text/plain", "image/png", "image/jpeg", "text/html", NULL };
  g_autoptr (GdkContentFormats) formats = gdk_content_formats_new (mimes, 5);
  guint32 types[5] = { 0 };
  gsize count = pirwa_clipboard_formats_to_spice (formats, types, G_N_ELEMENTS (types));
  g_assert_cmpuint (count, ==, 3);
  g_assert_cmpuint (types[0], ==, VD_AGENT_CLIPBOARD_UTF8_TEXT);
  g_assert_cmpuint (types[1], ==, VD_AGENT_CLIPBOARD_IMAGE_PNG);
  g_assert_cmpuint (types[2], ==, VD_AGENT_CLIPBOARD_IMAGE_JPG);

  g_autoptr (GdkContentFormats) string_only = gdk_content_formats_new_for_gtype (G_TYPE_STRING);
  count = pirwa_clipboard_formats_to_spice (string_only, types, 1);
  g_assert_cmpuint (count, ==, 1);
  g_assert_cmpuint (types[0], ==, VD_AGENT_CLIPBOARD_UTF8_TEXT);

  const char *xwayland[] = { "UTF8_STRING", NULL };
  g_autoptr (GdkContentFormats) xwayland_formats = gdk_content_formats_new (xwayland, 1);
  count = pirwa_clipboard_formats_to_spice (xwayland_formats, types, 1);
  g_assert_cmpuint (count, ==, 1);
  g_assert_cmpuint (types[0], ==, VD_AGENT_CLIPBOARD_UTF8_TEXT);

  const char *unsupported[] = { "text/html", "application/octet-stream", NULL };
  g_autoptr (GdkContentFormats) none = gdk_content_formats_new (unsupported, 2);
  g_assert_cmpuint (pirwa_clipboard_formats_to_spice (none, types, G_N_ELEMENTS (types)), ==, 0);
}

static void
test_spice_to_formats (void)
{
  const guint32 types[] = { VD_AGENT_CLIPBOARD_UTF8_TEXT, VD_AGENT_CLIPBOARD_IMAGE_PNG,
                            VD_AGENT_CLIPBOARD_FILE_LIST, VD_AGENT_CLIPBOARD_IMAGE_BMP };
  g_autoptr (GdkContentFormats) formats
      = pirwa_clipboard_spice_to_formats (types, G_N_ELEMENTS (types));
  g_assert_nonnull (formats);
  g_assert_true (gdk_content_formats_contain_mime_type (formats, "text/plain;charset=utf-8"));
  g_assert_true (gdk_content_formats_contain_mime_type (formats, "text/plain"));
  g_assert_true (gdk_content_formats_contain_mime_type (formats, "image/png"));
  g_assert_true (gdk_content_formats_contain_mime_type (formats, "image/bmp"));
  g_assert_false (gdk_content_formats_contain_mime_type (formats, "image/jpeg"));

  const guint32 ignored[] = { VD_AGENT_CLIPBOARD_NONE, VD_AGENT_CLIPBOARD_FILE_LIST };
  g_assert_null (pirwa_clipboard_spice_to_formats (ignored, G_N_ELEMENTS (ignored)));
  g_assert_cmpuint (pirwa_clipboard_mime_to_spice ("text/plain;charset=utf-8"), ==,
                    VD_AGENT_CLIPBOARD_UTF8_TEXT);
  g_assert_cmpuint (pirwa_clipboard_mime_to_spice ("image/jpeg"), ==, VD_AGENT_CLIPBOARD_IMAGE_JPG);
  g_assert_cmpuint (pirwa_clipboard_mime_to_spice ("text/html"), ==, VD_AGENT_CLIPBOARD_NONE);
}

static void
test_text_line_endings (void)
{
  g_autoptr (GBytes) lf = pirwa_clipboard_text_to_guest ("hello\nworld\n", FALSE, 64);
  g_assert_nonnull (lf);
  gsize size = 0;
  const char *data = g_bytes_get_data (lf, &size);
  g_assert_cmpuint (size, ==, 12);
  g_assert_cmpmem (data, size, "hello\nworld\n", 12);

  g_autoptr (GBytes) crlf = pirwa_clipboard_text_to_guest ("a\nb\r\nc", TRUE, 64);
  g_assert_nonnull (crlf);
  data = g_bytes_get_data (crlf, &size);
  g_assert_cmpuint (size, ==, 7);
  g_assert_cmpmem (data, size, "a\r\nb\r\nc", 7);

  /* Enforce max-bytes limit including CRLF expansion. */
  g_assert_null (pirwa_clipboard_text_to_guest ("a\nb\nc", TRUE, 6));

  /* Strip trailing NULs and convert CRLF back to LF for host paste. */
  const guint8 guest_crlf[] = { 'h', 'i', '\r', '\n', 't', 'h', 'e', 'r', 'e', '\0', '\0' };
  g_autoptr (GBytes) host
      = pirwa_clipboard_text_from_guest (guest_crlf, sizeof guest_crlf, TRUE, 64);
  g_assert_nonnull (host);
  data = g_bytes_get_data (host, &size);
  g_assert_cmpuint (size, ==, 8);
  g_assert_cmpmem (data, size, "hi\nthere", 8);

  const guint8 guest_lf[] = { 'o', 'k', '\n', '\0' };
  g_autoptr (GBytes) host_lf
      = pirwa_clipboard_text_from_guest (guest_lf, sizeof guest_lf, FALSE, 64);
  g_assert_nonnull (host_lf);
  data = g_bytes_get_data (host_lf, &size);
  g_assert_cmpuint (size, ==, 3);
  g_assert_cmpmem (data, size, "ok\n", 3);

  g_assert_null (pirwa_clipboard_text_from_guest (guest_crlf, sizeof guest_crlf, TRUE, 4));
}

static void
test_lifecycle (void)
{
  g_autoptr (PirwaClipboard) clipboard = pirwa_clipboard_new ();
  pirwa_clipboard_set_channel (clipboard, NULL);
  pirwa_clipboard_set_host (clipboard, NULL);
  pirwa_clipboard_agent_updated (clipboard);
  pirwa_clipboard_sync_host (clipboard, TRUE);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/clipboard/formats-to-spice", test_formats_to_spice);
  g_test_add_func ("/clipboard/spice-to-formats", test_spice_to_formats);
  g_test_add_func ("/clipboard/text-line-endings", test_text_line_endings);
  g_test_add_func ("/clipboard/lifecycle", test_lifecycle);
  return g_test_run ();
}
