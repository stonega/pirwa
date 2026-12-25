/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pirwa-clipboard.h"
#include <spice/vd_agent.h>
#include <string.h>

#define PIRWA_CLIPBOARD_SELECTIONS 2

typedef struct
{
  GdkContentProvider parent_instance;
  GWeakRef owner;
  GdkContentFormats *formats;
  guint selection;
} PirwaClipboardContent;

typedef struct
{
  GdkContentProviderClass parent_class;
} PirwaClipboardContentClass;

static GType pirwa_clipboard_content_get_type (void);
G_DEFINE_FINAL_TYPE (PirwaClipboardContent, pirwa_clipboard_content, GDK_TYPE_CONTENT_PROVIDER)

typedef struct
{
  PirwaClipboard *clipboard;
  GTask *task;
  GOutputStream *stream;
  guint selection;
  guint32 spice_type;
  guint timeout_id;
  gulong cancel_id;
} GuestRead;

struct _PirwaClipboard
{
  GObject parent_instance;
  SpiceMainChannel *channel;
  GtkWindow *host; /* Borrowed while rooted. */
  GdkClipboard *clipboards[PIRWA_CLIPBOARD_SELECTIONS];
  gulong changed_ids[PIRWA_CLIPBOARD_SELECTIONS];
  GdkContentProvider *guest_content[PIRWA_CLIPBOARD_SELECTIONS];
  GCancellable *host_reads[PIRWA_CLIPBOARD_SELECTIONS];
  GPtrArray *guest_reads[PIRWA_CLIPBOARD_SELECTIONS];
  gboolean host_grabbed[PIRWA_CLIPBOARD_SELECTIONS];
  guint generation;
};

G_DEFINE_FINAL_TYPE (PirwaClipboard, pirwa_clipboard, G_TYPE_OBJECT)

static const char *const text_mimes[] = { "text/plain;charset=utf-8", "text/plain", NULL };
static const char *const png_mimes[] = { "image/png", NULL };
static const char *const bmp_mimes[] = { "image/bmp", NULL };
static const char *const tiff_mimes[] = { "image/tiff", NULL };
static const char *const jpg_mimes[] = { "image/jpeg", NULL };

gsize
pirwa_clipboard_formats_to_spice (GdkContentFormats *formats, guint32 *types, gsize capacity)
{
  if (!formats || !types || capacity == 0)
    return 0;
  gsize count = 0;
  if ((gdk_content_formats_contain_mime_type (formats, "text/plain;charset=utf-8")
       || gdk_content_formats_contain_mime_type (formats, "text/plain")
       || gdk_content_formats_contain_mime_type (formats, "UTF8_STRING")
       || gdk_content_formats_contain_gtype (formats, G_TYPE_STRING))
      && count < capacity)
    types[count++] = VD_AGENT_CLIPBOARD_UTF8_TEXT;
  if (gdk_content_formats_contain_mime_type (formats, "image/png") && count < capacity)
    types[count++] = VD_AGENT_CLIPBOARD_IMAGE_PNG;
  if (gdk_content_formats_contain_mime_type (formats, "image/bmp") && count < capacity)
    types[count++] = VD_AGENT_CLIPBOARD_IMAGE_BMP;
  if (gdk_content_formats_contain_mime_type (formats, "image/tiff") && count < capacity)
    types[count++] = VD_AGENT_CLIPBOARD_IMAGE_TIFF;
  if (gdk_content_formats_contain_mime_type (formats, "image/jpeg") && count < capacity)
    types[count++] = VD_AGENT_CLIPBOARD_IMAGE_JPG;
  return count;
}

GdkContentFormats *
pirwa_clipboard_spice_to_formats (const guint32 *types, gsize ntypes)
{
  if (!types || ntypes == 0)
    return NULL;
  GdkContentFormatsBuilder *builder = gdk_content_formats_builder_new ();
  gboolean any = FALSE;
  for (gsize i = 0; i < ntypes; i++)
    {
      const char *const *mimes = pirwa_clipboard_spice_to_mimes (types[i]);
      for (gsize j = 0; mimes && mimes[j]; j++)
        {
          gdk_content_formats_builder_add_mime_type (builder, mimes[j]);
          any = TRUE;
        }
    }
  if (!any)
    {
      gdk_content_formats_builder_unref (builder);
      return NULL;
    }
  return gdk_content_formats_builder_free_to_formats (builder);
}

guint32
pirwa_clipboard_mime_to_spice (const char *mime_type)
{
  if (!mime_type)
    return VD_AGENT_CLIPBOARD_NONE;
  if (g_str_equal (mime_type, "text/plain;charset=utf-8") || g_str_equal (mime_type, "text/plain"))
    return VD_AGENT_CLIPBOARD_UTF8_TEXT;
  if (g_str_equal (mime_type, "image/png"))
    return VD_AGENT_CLIPBOARD_IMAGE_PNG;
  if (g_str_equal (mime_type, "image/bmp"))
    return VD_AGENT_CLIPBOARD_IMAGE_BMP;
  if (g_str_equal (mime_type, "image/tiff"))
    return VD_AGENT_CLIPBOARD_IMAGE_TIFF;
  if (g_str_equal (mime_type, "image/jpeg"))
    return VD_AGENT_CLIPBOARD_IMAGE_JPG;
  return VD_AGENT_CLIPBOARD_NONE;
}

const char *const *
pirwa_clipboard_spice_to_mimes (guint32 spice_type)
{
  switch (spice_type)
    {
    case VD_AGENT_CLIPBOARD_UTF8_TEXT:
      return text_mimes;
    case VD_AGENT_CLIPBOARD_IMAGE_PNG:
      return png_mimes;
    case VD_AGENT_CLIPBOARD_IMAGE_BMP:
      return bmp_mimes;
    case VD_AGENT_CLIPBOARD_IMAGE_TIFF:
      return tiff_mimes;
    case VD_AGENT_CLIPBOARD_IMAGE_JPG:
      return jpg_mimes;
    default:
      return NULL;
    }
}

GBytes *
pirwa_clipboard_text_to_guest (const char *text, gboolean crlf, gsize max_bytes)
{
  if (!text || max_bytes == 0)
    return NULL;
  gsize len = strlen (text);
  if (len > max_bytes)
    return NULL;
  if (!crlf)
    return g_bytes_new (text, len);
  GByteArray *out = g_byte_array_sized_new (len);
  for (gsize i = 0; i < len; i++)
    {
      if (text[i] == '\n' && (i == 0 || text[i - 1] != '\r'))
        {
          if (out->len + 2 > max_bytes)
            {
              g_byte_array_unref (out);
              return NULL;
            }
          const guint8 pair[2] = { '\r', '\n' };
          g_byte_array_append (out, pair, 2);
        }
      else
        {
          if (out->len + 1 > max_bytes)
            {
              g_byte_array_unref (out);
              return NULL;
            }
          guint8 byte = (guint8)text[i];
          g_byte_array_append (out, &byte, 1);
        }
    }
  return g_byte_array_free_to_bytes (out);
}

GBytes *
pirwa_clipboard_text_from_guest (const guint8 *data, gsize size, gboolean crlf, gsize max_bytes)
{
  if (!data || max_bytes == 0)
    return NULL;
  /* Some agents include a trailing NUL byte in UTF-8 clipboard payloads. */
  while (size > 0 && data[size - 1] == '\0')
    size--;
  if (size > max_bytes)
    return NULL;
  if (!crlf)
    return g_bytes_new (data, size);
  GByteArray *out = g_byte_array_sized_new (size);
  for (gsize i = 0; i < size; i++)
    {
      if (data[i] == '\r' && i + 1 < size && data[i + 1] == '\n')
        continue;
      g_byte_array_append (out, &data[i], 1);
    }
  return g_byte_array_free_to_bytes (out);
}

static gsize
effective_max_bytes (PirwaClipboard *self)
{
  if (!self->channel)
    return 0;
  gint max_clipboard = -1;
  g_object_get (self->channel, "max-clipboard", &max_clipboard, NULL);
  if (max_clipboard == 0)
    return 0;
  if (max_clipboard > 0 && (gsize)max_clipboard < PIRWA_CLIPBOARD_MAX_BYTES)
    return (gsize)max_clipboard;
  return PIRWA_CLIPBOARD_MAX_BYTES;
}

static gboolean
agent_ready (PirwaClipboard *self, guint selection)
{
  if (!self->channel || selection >= PIRWA_CLIPBOARD_SELECTIONS || effective_max_bytes (self) == 0)
    return FALSE;
  gboolean connected = FALSE;
  g_object_get (self->channel, "agent-connected", &connected, NULL);
  if (!connected
      || !spice_main_channel_agent_test_capability (self->channel,
                                                    VD_AGENT_CAP_CLIPBOARD_BY_DEMAND))
    return FALSE;
  if (selection != VD_AGENT_CLIPBOARD_SELECTION_CLIPBOARD
      && !spice_main_channel_agent_test_capability (self->channel,
                                                    VD_AGENT_CAP_CLIPBOARD_SELECTION))
    return FALSE;
  return TRUE;
}

static void
guest_read_free (GuestRead *read)
{
  g_clear_handle_id (&read->timeout_id, g_source_remove);
  GCancellable *cancellable = read->task ? g_task_get_cancellable (read->task) : NULL;
  if (cancellable && read->cancel_id)
    g_cancellable_disconnect (cancellable, read->cancel_id);
  read->cancel_id = 0;
  g_clear_object (&read->task);
  g_clear_object (&read->stream);
  g_free (read);
}

static void
fail_guest_reads (PirwaClipboard *self, guint selection, const char *message)
{
  if (selection >= PIRWA_CLIPBOARD_SELECTIONS || !self->guest_reads[selection])
    return;
  g_autoptr (GPtrArray) pending = g_steal_pointer (&self->guest_reads[selection]);
  self->guest_reads[selection] = g_ptr_array_new ();
  for (guint i = 0; i < pending->len; i++)
    {
      GuestRead *read = g_ptr_array_index (pending, i);
      g_task_return_new_error (read->task, G_IO_ERROR, G_IO_ERROR_FAILED, "%s", message);
      guest_read_free (read);
    }
}

static void
guest_read_cancelled (GCancellable *cancellable, gpointer data)
{
  (void)cancellable;
  GuestRead *read = data;
  PirwaClipboard *self = read->clipboard;
  if (g_ptr_array_remove_fast (self->guest_reads[read->selection], read))
    {
      g_task_return_new_error (read->task, G_IO_ERROR, G_IO_ERROR_CANCELLED,
                               "Clipboard read cancelled");
      guest_read_free (read);
    }
}

static gboolean
guest_read_timeout (gpointer data)
{
  GuestRead *read = data;
  read->timeout_id = 0;
  PirwaClipboard *self = read->clipboard;
  if (g_ptr_array_remove_fast (self->guest_reads[read->selection], read))
    {
      g_task_return_new_error (read->task, G_IO_ERROR, G_IO_ERROR_TIMED_OUT,
                               "Guest clipboard request timed out");
      guest_read_free (read);
    }
  return G_SOURCE_REMOVE;
}

typedef struct
{
  GTask *task;
  GBytes *bytes;
} WriteContext;

static void
write_context_free (WriteContext *context)
{
  g_clear_object (&context->task);
  g_clear_pointer (&context->bytes, g_bytes_unref);
  g_free (context);
}

static void
guest_write_done (GObject *source, GAsyncResult *result, gpointer data)
{
  WriteContext *context = data;
  g_autoptr (GError) error = NULL;
  if (g_output_stream_write_all_finish (G_OUTPUT_STREAM (source), result, NULL, &error))
    g_task_return_boolean (context->task, TRUE);
  else
    g_task_return_error (context->task, g_steal_pointer (&error));
  write_context_free (context);
}

static void
pirwa_clipboard_content_detach (GdkContentProvider *provider, GdkClipboard *clipboard)
{
  (void)clipboard;
  PirwaClipboardContent *content = (PirwaClipboardContent *)provider;
  g_autoptr (PirwaClipboard) owner = g_weak_ref_get (&content->owner);
  if (owner && content->selection < PIRWA_CLIPBOARD_SELECTIONS
      && owner->guest_content[content->selection] == provider)
    g_clear_object (&owner->guest_content[content->selection]);
}

static GdkContentFormats *
pirwa_clipboard_content_ref_formats (GdkContentProvider *provider)
{
  PirwaClipboardContent *content = (PirwaClipboardContent *)provider;
  return gdk_content_formats_ref (content->formats);
}

static void
pirwa_clipboard_content_write_async (GdkContentProvider *provider, const char *mime_type,
                                     GOutputStream *stream, int io_priority,
                                     GCancellable *cancellable, GAsyncReadyCallback callback,
                                     gpointer user_data)
{
  (void)io_priority;
  PirwaClipboardContent *content = (PirwaClipboardContent *)provider;
  g_autoptr (GTask) task = g_task_new (provider, cancellable, callback, user_data);
  g_autoptr (PirwaClipboard) owner = g_weak_ref_get (&content->owner);
  guint32 spice_type = pirwa_clipboard_mime_to_spice (mime_type);
  if (!owner || !agent_ready (owner, content->selection) || spice_type == VD_AGENT_CLIPBOARD_NONE)
    {
      g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                               "Guest clipboard data is unavailable");
      return;
    }
  if (g_cancellable_is_cancelled (cancellable))
    {
      g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_CANCELLED, "Clipboard read cancelled");
      return;
    }
  GuestRead *read = g_new0 (GuestRead, 1);
  read->clipboard = owner;
  read->task = g_steal_pointer (&task);
  read->stream = g_object_ref (stream);
  read->selection = content->selection;
  read->spice_type = spice_type;
  read->timeout_id = g_timeout_add_seconds (5, guest_read_timeout, read);
  g_ptr_array_add (owner->guest_reads[content->selection], read);
  if (cancellable)
    read->cancel_id
        = g_cancellable_connect (cancellable, G_CALLBACK (guest_read_cancelled), read, NULL);
  spice_main_channel_clipboard_selection_request (owner->channel, content->selection, spice_type);
}

static gboolean
pirwa_clipboard_content_write_finish (GdkContentProvider *provider, GAsyncResult *result,
                                      GError **error)
{
  (void)provider;
  return g_task_propagate_boolean (G_TASK (result), error);
}

static void
pirwa_clipboard_content_finalize (GObject *object)
{
  PirwaClipboardContent *content = (PirwaClipboardContent *)object;
  g_weak_ref_clear (&content->owner);
  g_clear_pointer (&content->formats, gdk_content_formats_unref);
  G_OBJECT_CLASS (pirwa_clipboard_content_parent_class)->finalize (object);
}

static void
pirwa_clipboard_content_class_init (PirwaClipboardContentClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = pirwa_clipboard_content_finalize;
  GdkContentProviderClass *provider_class = GDK_CONTENT_PROVIDER_CLASS (klass);
  provider_class->detach_clipboard = pirwa_clipboard_content_detach;
  provider_class->ref_formats = pirwa_clipboard_content_ref_formats;
  provider_class->write_mime_type_async = pirwa_clipboard_content_write_async;
  provider_class->write_mime_type_finish = pirwa_clipboard_content_write_finish;
}

static void
pirwa_clipboard_content_init (PirwaClipboardContent *self)
{
  g_weak_ref_init (&self->owner, NULL);
}

static GdkContentProvider *
pirwa_clipboard_content_new (PirwaClipboard *owner, guint selection, GdkContentFormats *formats)
{
  PirwaClipboardContent *content = g_object_new (pirwa_clipboard_content_get_type (), NULL);
  g_weak_ref_set (&content->owner, owner);
  content->selection = selection;
  content->formats = gdk_content_formats_ref (formats);
  return GDK_CONTENT_PROVIDER (content);
}

static void
release_guest_content (PirwaClipboard *self, guint selection)
{
  if (selection >= PIRWA_CLIPBOARD_SELECTIONS)
    return;
  GdkContentProvider *provider = g_steal_pointer (&self->guest_content[selection]);
  if (provider)
    {
      if (self->clipboards[selection]
          && gdk_clipboard_get_content (self->clipboards[selection]) == provider)
        gdk_clipboard_set_content (self->clipboards[selection], NULL);
      g_object_unref (provider);
    }
}

static void
sync_selection (PirwaClipboard *self, guint selection, gboolean force)
{
  if (selection >= PIRWA_CLIPBOARD_SELECTIONS || !self->clipboards[selection] || !self->host
      || !gtk_window_is_active (self->host) || !agent_ready (self, selection))
    return;
  GdkClipboard *clipboard = self->clipboards[selection];
  if (self->guest_content[selection]
      && gdk_clipboard_get_content (clipboard) == self->guest_content[selection])
    return;
  if (!force && self->host_grabbed[selection])
    return;
  guint32 types[5];
  gsize ntypes = pirwa_clipboard_formats_to_spice (gdk_clipboard_get_formats (clipboard), types,
                                                   G_N_ELEMENTS (types));
  if (ntypes > 0)
    {
      spice_main_channel_clipboard_selection_grab (self->channel, selection, types, (int)ntypes);
      self->host_grabbed[selection] = TRUE;
    }
  else if (self->host_grabbed[selection])
    {
      spice_main_channel_clipboard_selection_release (self->channel, selection);
      self->host_grabbed[selection] = FALSE;
    }
}

static void
host_clipboard_changed (GdkClipboard *clipboard, PirwaClipboard *self)
{
  for (guint i = 0; i < PIRWA_CLIPBOARD_SELECTIONS; i++)
    if (self->clipboards[i] == clipboard)
      {
        sync_selection (self, i, TRUE);
        return;
      }
}

typedef struct
{
  GWeakRef clipboard;
  guint generation;
  guint selection;
  guint32 spice_type;
  gsize max_bytes;
  GInputStream *stream;
  GByteArray *buffer;
  GCancellable *cancellable;
} HostRead;

static void
host_read_free (HostRead *read)
{
  g_weak_ref_clear (&read->clipboard);
  g_clear_object (&read->stream);
  g_clear_pointer (&read->buffer, g_byte_array_unref);
  g_clear_object (&read->cancellable);
  g_free (read);
}

static void
host_read_reply (HostRead *read, guint32 type, const guint8 *data, gsize size)
{
  g_autoptr (PirwaClipboard) self = g_weak_ref_get (&read->clipboard);
  if (!self || self->generation != read->generation || !self->channel)
    return;
  if (self->host_reads[read->selection] == read->cancellable)
    g_clear_object (&self->host_reads[read->selection]);
  spice_main_channel_clipboard_selection_notify (self->channel, read->selection, type, data, size);
}

static void
host_text_ready (GObject *source, GAsyncResult *result, gpointer data)
{
  HostRead *read = data;
  g_autoptr (GError) error = NULL;
  g_autofree char *text = gdk_clipboard_read_text_finish (GDK_CLIPBOARD (source), result, &error);
  g_autoptr (PirwaClipboard) self = g_weak_ref_get (&read->clipboard);
  if (!self || self->generation != read->generation || !self->channel)
    {
      host_read_free (read);
      return;
    }
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      host_read_free (read);
      return;
    }
  gboolean crlf
      = spice_main_channel_agent_test_capability (self->channel, VD_AGENT_CAP_GUEST_LINEEND_CRLF);
  g_autoptr (GBytes) payload
      = text ? pirwa_clipboard_text_to_guest (text, crlf, read->max_bytes) : NULL;
  if (payload)
    {
      gsize size = 0;
      const guint8 *bytes = g_bytes_get_data (payload, &size);
      host_read_reply (read, read->spice_type, bytes, size);
    }
  else
    host_read_reply (read, VD_AGENT_CLIPBOARD_NONE, NULL, 0);
  host_read_free (read);
}

static void host_chunk_ready (GObject *source, GAsyncResult *result, gpointer data);

static void
host_read_next_chunk (HostRead *read)
{
  gsize remaining = read->max_bytes - read->buffer->len;
  g_input_stream_read_bytes_async (read->stream, MIN (remaining + 1, 65536u), G_PRIORITY_DEFAULT,
                                   read->cancellable, host_chunk_ready, read);
}

static void
host_chunk_ready (GObject *source, GAsyncResult *result, gpointer data)
{
  HostRead *read = data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GBytes) chunk
      = g_input_stream_read_bytes_finish (G_INPUT_STREAM (source), result, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      g_input_stream_close_async (read->stream, G_PRIORITY_DEFAULT, NULL, NULL, NULL);
      host_read_free (read);
      return;
    }
  if (!chunk)
    {
      g_input_stream_close_async (read->stream, G_PRIORITY_DEFAULT, NULL, NULL, NULL);
      host_read_reply (read, VD_AGENT_CLIPBOARD_NONE, NULL, 0);
      host_read_free (read);
      return;
    }
  gsize size = 0;
  const guint8 *bytes = g_bytes_get_data (chunk, &size);
  if (size == 0)
    {
      g_input_stream_close_async (read->stream, G_PRIORITY_DEFAULT, NULL, NULL, NULL);
      host_read_reply (read, read->spice_type, read->buffer->data, read->buffer->len);
      host_read_free (read);
      return;
    }
  if (size > read->max_bytes - read->buffer->len)
    {
      g_input_stream_close_async (read->stream, G_PRIORITY_DEFAULT, NULL, NULL, NULL);
      host_read_reply (read, VD_AGENT_CLIPBOARD_NONE, NULL, 0);
      host_read_free (read);
      return;
    }
  g_byte_array_append (read->buffer, bytes, (guint)size);
  host_read_next_chunk (read);
}

static void
host_stream_ready (GObject *source, GAsyncResult *result, gpointer data)
{
  HostRead *read = data;
  g_autoptr (GError) error = NULL;
  GInputStream *stream = gdk_clipboard_read_finish (GDK_CLIPBOARD (source), result, NULL, &error);
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      host_read_free (read);
      return;
    }
  if (!stream)
    {
      host_read_reply (read, VD_AGENT_CLIPBOARD_NONE, NULL, 0);
      host_read_free (read);
      return;
    }
  read->stream = stream;
  read->buffer = g_byte_array_new ();
  host_read_next_chunk (read);
}

static gboolean
spice_clipboard_grab (SpiceMainChannel *channel, guint selection, gpointer types_ptr, guint ntypes,
                      PirwaClipboard *self)
{
  if (channel != self->channel || selection >= PIRWA_CLIPBOARD_SELECTIONS
      || !self->clipboards[selection] || !self->host || !gtk_window_is_active (self->host)
      || effective_max_bytes (self) == 0)
    return FALSE;
  self->host_grabbed[selection] = FALSE;
  fail_guest_reads (self, selection, "Guest clipboard changed");
  g_autoptr (GdkContentFormats) formats
      = pirwa_clipboard_spice_to_formats ((const guint32 *)types_ptr, ntypes);
  if (!formats)
    {
      release_guest_content (self, selection);
      return FALSE;
    }
  GdkContentProvider *provider = pirwa_clipboard_content_new (self, selection, formats);
  g_clear_object (&self->guest_content[selection]);
  self->guest_content[selection] = provider;
  if (!gdk_clipboard_set_content (self->clipboards[selection], provider))
    {
      g_clear_object (&self->guest_content[selection]);
      return FALSE;
    }
  return TRUE;
}

static gboolean
spice_clipboard_request (SpiceMainChannel *channel, guint selection, guint type,
                         PirwaClipboard *self)
{
  if (channel != self->channel || selection >= PIRWA_CLIPBOARD_SELECTIONS
      || !self->clipboards[selection])
    return FALSE;
  gsize max_bytes = effective_max_bytes (self);
  const char *const *mimes = pirwa_clipboard_spice_to_mimes (type);
  if (max_bytes == 0 || !mimes)
    {
      spice_main_channel_clipboard_selection_notify (channel, selection, VD_AGENT_CLIPBOARD_NONE,
                                                     NULL, 0);
      return TRUE;
    }
  if (self->host_reads[selection])
    g_cancellable_cancel (self->host_reads[selection]);
  g_clear_object (&self->host_reads[selection]);
  GCancellable *cancellable = g_cancellable_new ();
  self->host_reads[selection] = cancellable;
  HostRead *read = g_new0 (HostRead, 1);
  g_weak_ref_init (&read->clipboard, self);
  read->generation = self->generation;
  read->selection = selection;
  read->spice_type = type;
  read->max_bytes = max_bytes;
  read->cancellable = g_object_ref (cancellable);
  if (type == VD_AGENT_CLIPBOARD_UTF8_TEXT)
    gdk_clipboard_read_text_async (self->clipboards[selection], cancellable, host_text_ready, read);
  else
    gdk_clipboard_read_async (self->clipboards[selection], (const char **)mimes, G_PRIORITY_DEFAULT,
                              cancellable, host_stream_ready, read);
  return TRUE;
}

static void
spice_clipboard_data (SpiceMainChannel *channel, guint selection, guint type, gpointer data,
                      guint size, PirwaClipboard *self)
{
  if (channel != self->channel || selection >= PIRWA_CLIPBOARD_SELECTIONS)
    return;
  GPtrArray *reads = self->guest_reads[selection];
  if (!reads || reads->len == 0)
    return;
  gsize max_bytes = effective_max_bytes (self);
  g_autoptr (GBytes) payload = NULL;
  if (type != VD_AGENT_CLIPBOARD_NONE && data && max_bytes > 0)
    {
      if (type == VD_AGENT_CLIPBOARD_UTF8_TEXT)
        {
          gboolean crlf
              = spice_main_channel_agent_test_capability (channel, VD_AGENT_CAP_GUEST_LINEEND_CRLF);
          payload = pirwa_clipboard_text_from_guest (data, size, crlf, max_bytes);
        }
      else if (size <= max_bytes)
        payload = g_bytes_new (data, size);
    }
  g_autoptr (GPtrArray) matched = g_ptr_array_new ();
  for (guint i = 0; i < reads->len;)
    {
      GuestRead *read = g_ptr_array_index (reads, i);
      if (type == VD_AGENT_CLIPBOARD_NONE || read->spice_type == type)
        {
          g_ptr_array_add (matched, read);
          g_ptr_array_remove_index_fast (reads, i);
        }
      else
        i++;
    }
  for (guint i = 0; i < matched->len; i++)
    {
      GuestRead *read = g_ptr_array_index (matched, i);
      if (!payload)
        {
          g_task_return_new_error (read->task, G_IO_ERROR, G_IO_ERROR_FAILED,
                                   "Guest clipboard data was empty or rejected");
          guest_read_free (read);
          continue;
        }
      g_clear_handle_id (&read->timeout_id, g_source_remove);
      GCancellable *cancellable = g_task_get_cancellable (read->task);
      if (cancellable && read->cancel_id)
        g_cancellable_disconnect (cancellable, read->cancel_id);
      read->cancel_id = 0;
      WriteContext *context = g_new0 (WriteContext, 1);
      context->task = g_steal_pointer (&read->task);
      context->bytes = g_bytes_ref (payload);
      gsize out_size = 0;
      const void *out_data = g_bytes_get_data (context->bytes, &out_size);
      g_output_stream_write_all_async (read->stream, out_data, out_size, G_PRIORITY_DEFAULT,
                                       g_task_get_cancellable (context->task), guest_write_done,
                                       context);
      guest_read_free (read);
    }
}

static void
spice_clipboard_release (SpiceMainChannel *channel, guint selection, PirwaClipboard *self)
{
  if (channel != self->channel || selection >= PIRWA_CLIPBOARD_SELECTIONS)
    return;
  fail_guest_reads (self, selection, "Guest released clipboard");
  release_guest_content (self, selection);
}

static void
clear_channel_state (PirwaClipboard *self)
{
  self->generation++;
  if (self->channel)
    g_signal_handlers_disconnect_by_data (self->channel, self);
  self->channel = NULL;
  for (guint i = 0; i < PIRWA_CLIPBOARD_SELECTIONS; i++)
    {
      self->host_grabbed[i] = FALSE;
      if (self->host_reads[i])
        g_cancellable_cancel (self->host_reads[i]);
      g_clear_object (&self->host_reads[i]);
      fail_guest_reads (self, i, "Console disconnected");
      release_guest_content (self, i);
    }
}

static void
disconnect_host_clipboards (PirwaClipboard *self)
{
  for (guint i = 0; i < PIRWA_CLIPBOARD_SELECTIONS; i++)
    {
      if (self->clipboards[i] && self->changed_ids[i])
        g_signal_handler_disconnect (self->clipboards[i], self->changed_ids[i]);
      self->changed_ids[i] = 0;
      g_clear_object (&self->clipboards[i]);
    }
}

static void
spice_agent_connected_changed (GObject *object, GParamSpec *spec, PirwaClipboard *self)
{
  (void)object;
  (void)spec;
  pirwa_clipboard_agent_updated (self);
}

void
pirwa_clipboard_set_channel (PirwaClipboard *self, SpiceMainChannel *channel)
{
  g_return_if_fail (PIRWA_IS_CLIPBOARD (self));
  if (self->channel == channel)
    return;
  clear_channel_state (self);
  if (!channel)
    return;
  self->channel = channel;
  g_signal_connect_object (channel, "notify::agent-connected",
                           G_CALLBACK (spice_agent_connected_changed), self, 0);
  g_signal_connect_object (channel, "main-clipboard-selection-grab",
                           G_CALLBACK (spice_clipboard_grab), self, 0);
  g_signal_connect_object (channel, "main-clipboard-selection-request",
                           G_CALLBACK (spice_clipboard_request), self, 0);
  g_signal_connect_object (channel, "main-clipboard-selection", G_CALLBACK (spice_clipboard_data),
                           self, 0);
  g_signal_connect_object (channel, "main-clipboard-selection-release",
                           G_CALLBACK (spice_clipboard_release), self, 0);
  pirwa_clipboard_sync_host (self, TRUE);
}

void
pirwa_clipboard_set_host (PirwaClipboard *self, GtkWindow *host)
{
  g_return_if_fail (PIRWA_IS_CLIPBOARD (self));
  if (self->host == host)
    return;
  disconnect_host_clipboards (self);
  self->host = host;
  if (!host)
    return;
  GdkDisplay *display = gtk_widget_get_display (GTK_WIDGET (host));
  if (!display)
    return;
  self->clipboards[VD_AGENT_CLIPBOARD_SELECTION_CLIPBOARD]
      = g_object_ref (gdk_display_get_clipboard (display));
  self->clipboards[VD_AGENT_CLIPBOARD_SELECTION_PRIMARY]
      = g_object_ref (gdk_display_get_primary_clipboard (display));
  for (guint i = 0; i < PIRWA_CLIPBOARD_SELECTIONS; i++)
    self->changed_ids[i] = g_signal_connect (self->clipboards[i], "changed",
                                             G_CALLBACK (host_clipboard_changed), self);
  pirwa_clipboard_sync_host (self, TRUE);
}

void
pirwa_clipboard_agent_updated (PirwaClipboard *self)
{
  g_return_if_fail (PIRWA_IS_CLIPBOARD (self));
  for (guint i = 0; i < PIRWA_CLIPBOARD_SELECTIONS; i++)
    if (!agent_ready (self, i))
      self->host_grabbed[i] = FALSE;
  pirwa_clipboard_sync_host (self, TRUE);
}

void
pirwa_clipboard_sync_host (PirwaClipboard *self, gboolean force)
{
  g_return_if_fail (PIRWA_IS_CLIPBOARD (self));
  for (guint i = 0; i < PIRWA_CLIPBOARD_SELECTIONS; i++)
    sync_selection (self, i, force);
}

static void
pirwa_clipboard_dispose (GObject *object)
{
  PirwaClipboard *self = PIRWA_CLIPBOARD (object);
  clear_channel_state (self);
  disconnect_host_clipboards (self);
  self->host = NULL;
  for (guint i = 0; i < PIRWA_CLIPBOARD_SELECTIONS; i++)
    g_clear_pointer (&self->guest_reads[i], g_ptr_array_unref);
  G_OBJECT_CLASS (pirwa_clipboard_parent_class)->dispose (object);
}

static void
pirwa_clipboard_class_init (PirwaClipboardClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = pirwa_clipboard_dispose;
}

static void
pirwa_clipboard_init (PirwaClipboard *self)
{
  for (guint i = 0; i < PIRWA_CLIPBOARD_SELECTIONS; i++)
    self->guest_reads[i] = g_ptr_array_new ();
}

PirwaClipboard *
pirwa_clipboard_new (void)
{
  return g_object_new (PIRWA_TYPE_CLIPBOARD, NULL);
}
