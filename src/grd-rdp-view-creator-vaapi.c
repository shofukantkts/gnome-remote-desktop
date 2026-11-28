/*
 * Copyright (C) 2025 Pascal Nowack
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA
 * 02111-1307, USA.
 */

#include "config.h"

#include "grd-rdp-view-creator-vaapi.h"

#include <drm_fourcc.h>
#include <gio/gio.h>
#include <string.h>
#include <va/va.h>
#include <va/va_vpp.h>

#include "grd-damage-detector-sw.h"
#include "grd-hwaccel-vaapi.h"
#include "grd-image-view-vaapi.h"
#include "grd-local-buffer.h"
#include "grd-local-buffer-wrapper-rdp.h"
#include "grd-rdp-buffer.h"
#include "grd-rdp-buffer-info.h"
#include "grd-rdp-render-state.h"

struct _GrdRdpViewCreatorVaapi
{
  GrdRdpViewCreator parent;

  GrdHwAccelVaapi *hwaccel_vaapi;
  VADisplay va_display;
  GRecMutex *va_mutex;

  uint32_t target_width;
  uint32_t target_height;
  uint32_t source_width;
  uint32_t source_height;

  VAConfigID vpp_config;
  VAContextID vpp_context;
  VASurfaceID bgrx_surface;

  GrdDamageDetectorSw *damage_detector;
  GrdLocalBufferWrapperRdp *buffer_wrapper_new;
  GrdLocalBufferWrapperRdp *buffer_wrapper_old;

  GrdImageViewVaapi *pending_image_view;
  GrdRdpBuffer *pending_buffer_new;
  GrdRdpBuffer *pending_buffer_old;
};

G_DEFINE_TYPE (GrdRdpViewCreatorVaapi, grd_rdp_view_creator_vaapi,
               GRD_TYPE_RDP_VIEW_CREATOR)

static gboolean
grd_rdp_view_creator_vaapi_create_view (GrdRdpViewCreator  *view_creator,
                                        GList              *image_views,
                                        GrdRdpBuffer       *src_buffer_new,
                                        GrdRdpBuffer       *src_buffer_old,
                                        GError            **error)
{
  GrdRdpViewCreatorVaapi *view_creator_vaapi =
    GRD_RDP_VIEW_CREATOR_VAAPI (view_creator);
  const GrdRdpBufferInfo *buffer_info;

  g_assert (!view_creator_vaapi->pending_image_view);
  g_assert (image_views);
  g_assert (src_buffer_new);

  buffer_info = grd_rdp_buffer_get_rdp_buffer_info (src_buffer_new);
  g_assert (buffer_info->buffer_type == GRD_RDP_BUFFER_TYPE_MEM_FD);

  view_creator_vaapi->pending_image_view =
    GRD_IMAGE_VIEW_VAAPI (image_views->data);
  view_creator_vaapi->pending_buffer_new = src_buffer_new;
  view_creator_vaapi->pending_buffer_old = src_buffer_old;

  return TRUE;
}

static gboolean
has_any_damage (const uint32_t *damage_buffer,
                uint32_t        damage_buffer_length)
{
  uint32_t i;

  for (i = 0; i < damage_buffer_length; ++i)
    {
      if (damage_buffer[i] != 0)
        return TRUE;
    }

  return FALSE;
}

static gboolean
upload_bgrx_to_va_surface (GrdRdpViewCreatorVaapi  *view_creator_vaapi,
                           VASurfaceID              dst_va_surface,
                           GrdLocalBuffer          *local_buffer,
                           GError                 **error)
{
  VADisplay va_display = view_creator_vaapi->va_display;
  uint32_t src_width = view_creator_vaapi->source_width;
  uint32_t src_height = view_creator_vaapi->source_height;
  uint32_t row_bytes = src_width * 4;
  uint8_t *src_data = grd_local_buffer_get_buffer (local_buffer);
  uint32_t src_stride = grd_local_buffer_get_buffer_stride (local_buffer);
  VAImage va_image = {};
  void *mapped_ptr = NULL;
  VAProcPipelineParameterBuffer vpp_param = {};
  VARectangle region = { 0, 0, src_width, src_height };
  VABufferID vpp_param_buf = VA_INVALID_ID;
  VAStatus va_status;

  g_rec_mutex_lock (view_creator_vaapi->va_mutex);
  va_status = vaDeriveImage (va_display, view_creator_vaapi->bgrx_surface,
                             &va_image);
  if (va_status != VA_STATUS_SUCCESS)
    {
      g_rec_mutex_unlock (view_creator_vaapi->va_mutex);
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                   "Failed to derive VA BGRX image: %s", vaErrorStr (va_status));
      return FALSE;
    }

  va_status = vaMapBuffer (va_display, va_image.buf, &mapped_ptr);
  if (va_status != VA_STATUS_SUCCESS)
    {
      vaDestroyImage (va_display, va_image.image_id);
      g_rec_mutex_unlock (view_creator_vaapi->va_mutex);
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                   "Failed to map VA BGRX image buffer: %s", vaErrorStr (va_status));
      return FALSE;
    }
  g_rec_mutex_unlock (view_creator_vaapi->va_mutex);

  if (src_stride == row_bytes && va_image.pitches[0] == row_bytes)
    {
      memcpy (mapped_ptr, src_data, (size_t) row_bytes * src_height);
    }
  else
    {
      uint8_t *dst_data = mapped_ptr;
      uint32_t dst_stride = va_image.pitches[0];
      uint32_t y;

      for (y = 0; y < src_height; ++y)
        {
          memcpy (dst_data + (size_t) y * dst_stride,
                  src_data + (size_t) y * src_stride,
                  row_bytes);
        }
    }

  g_rec_mutex_lock (view_creator_vaapi->va_mutex);
  va_status = vaUnmapBuffer (va_display, va_image.buf);
  vaDestroyImage (va_display, va_image.image_id);
  if (va_status != VA_STATUS_SUCCESS)
    {
      g_rec_mutex_unlock (view_creator_vaapi->va_mutex);
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                   "Failed to unmap VA BGRX image buffer: %s", vaErrorStr (va_status));
      return FALSE;
    }

  vpp_param.surface = view_creator_vaapi->bgrx_surface;
  vpp_param.surface_region = &region;
  vpp_param.output_region = &region;
  vpp_param.output_background_color = 0xff000000;
  vpp_param.surface_color_standard = VAProcColorStandardBT709;
  vpp_param.output_color_standard = VAProcColorStandardBT709;
  vpp_param.input_color_properties.color_range = VA_SOURCE_RANGE_FULL;
  vpp_param.output_color_properties.color_range = VA_SOURCE_RANGE_FULL;

  va_status = vaCreateBuffer (va_display, view_creator_vaapi->vpp_context,
                              VAProcPipelineParameterBufferType,
                              sizeof (vpp_param), 1, &vpp_param,
                              &vpp_param_buf);
  if (va_status != VA_STATUS_SUCCESS)
    {
      g_rec_mutex_unlock (view_creator_vaapi->va_mutex);
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                   "Failed to create VA VPP parameter buffer: %s",
                   vaErrorStr (va_status));
      return FALSE;
    }

  va_status = vaBeginPicture (va_display, view_creator_vaapi->vpp_context,
                              dst_va_surface);
  if (va_status != VA_STATUS_SUCCESS)
    {
      vaDestroyBuffer (va_display, vpp_param_buf);
      g_rec_mutex_unlock (view_creator_vaapi->va_mutex);
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                   "Failed to begin VA VPP picture: %s", vaErrorStr (va_status));
      return FALSE;
    }

  va_status = vaRenderPicture (va_display, view_creator_vaapi->vpp_context,
                               &vpp_param_buf, 1);
  if (va_status != VA_STATUS_SUCCESS)
    {
      vaEndPicture (va_display, view_creator_vaapi->vpp_context);
      vaDestroyBuffer (va_display, vpp_param_buf);
      g_rec_mutex_unlock (view_creator_vaapi->va_mutex);
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                   "Failed to render VA VPP picture: %s", vaErrorStr (va_status));
      return FALSE;
    }

  va_status = vaEndPicture (va_display, view_creator_vaapi->vpp_context);
  vaDestroyBuffer (va_display, vpp_param_buf);
  if (va_status != VA_STATUS_SUCCESS)
    {
      g_rec_mutex_unlock (view_creator_vaapi->va_mutex);
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                   "Failed to end VA VPP picture: %s", vaErrorStr (va_status));
      return FALSE;
    }

  va_status = vaSyncSurface (va_display, dst_va_surface);
  g_rec_mutex_unlock (view_creator_vaapi->va_mutex);
  if (va_status != VA_STATUS_SUCCESS)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                   "Failed to sync VA VPP surface: %s", vaErrorStr (va_status));
      return FALSE;
    }

  return TRUE;
}

static GrdRdpRenderState *
grd_rdp_view_creator_vaapi_finish_view (GrdRdpViewCreator  *view_creator,
                                        GError            **error)
{
  GrdRdpViewCreatorVaapi *view_creator_vaapi =
    GRD_RDP_VIEW_CREATOR_VAAPI (view_creator);
  GrdImageViewVaapi *image_view =
    g_steal_pointer (&view_creator_vaapi->pending_image_view);
  GrdRdpBuffer *src_buffer_new =
    g_steal_pointer (&view_creator_vaapi->pending_buffer_new);
  GrdRdpBuffer *src_buffer_old =
    g_steal_pointer (&view_creator_vaapi->pending_buffer_old);
  GrdLocalBuffer *local_buffer_new =
    GRD_LOCAL_BUFFER (view_creator_vaapi->buffer_wrapper_new);
  GrdLocalBuffer *local_buffer_old = NULL;
  uint32_t *damage_buffer;
  uint32_t damage_buffer_length;

  grd_local_buffer_wrapper_rdp_attach_rdp_buffer (view_creator_vaapi->buffer_wrapper_new,
                                                  src_buffer_new);
  if (src_buffer_old)
    {
      local_buffer_old = GRD_LOCAL_BUFFER (view_creator_vaapi->buffer_wrapper_old);
      grd_local_buffer_wrapper_rdp_attach_rdp_buffer (view_creator_vaapi->buffer_wrapper_old,
                                                      src_buffer_old);
    }

  grd_damage_detector_sw_compute_damage (view_creator_vaapi->damage_detector,
                                         local_buffer_new, local_buffer_old);

  damage_buffer =
    grd_damage_detector_sw_get_damage_buffer (view_creator_vaapi->damage_detector);
  damage_buffer_length =
    grd_damage_detector_sw_get_damage_buffer_length (view_creator_vaapi->damage_detector);

  if (has_any_damage (damage_buffer, damage_buffer_length))
    {
      VASurfaceID dst_va_surface = grd_image_view_vaapi_get_surface (image_view);

      if (!upload_bgrx_to_va_surface (view_creator_vaapi, dst_va_surface,
                                      local_buffer_new, error))
        return NULL;
    }

  return grd_rdp_render_state_new (damage_buffer, NULL, damage_buffer_length);
}

static gboolean
initialize_vpp (GrdRdpViewCreatorVaapi  *view_creator_vaapi,
                GError                 **error)
{
  VADisplay va_display = view_creator_vaapi->va_display;
  VASurfaceAttrib surface_attribs[2] = {};
  VAStatus va_status;

  g_rec_mutex_lock (view_creator_vaapi->va_mutex);
  va_status = vaCreateConfig (va_display, VAProfileNone,
                              VAEntrypointVideoProc, NULL, 0,
                              &view_creator_vaapi->vpp_config);
  if (va_status != VA_STATUS_SUCCESS)
    {
      g_rec_mutex_unlock (view_creator_vaapi->va_mutex);
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                   "Failed to create VA VPP config: %s", vaErrorStr (va_status));
      return FALSE;
    }

  surface_attribs[0].type = VASurfaceAttribPixelFormat;
  surface_attribs[0].flags = VA_SURFACE_ATTRIB_SETTABLE;
  surface_attribs[0].value.type = VAGenericValueTypeInteger;
  surface_attribs[0].value.value.i = VA_FOURCC_BGRX;

  surface_attribs[1].type = VASurfaceAttribUsageHint;
  surface_attribs[1].flags = VA_SURFACE_ATTRIB_SETTABLE;
  surface_attribs[1].value.type = VAGenericValueTypeInteger;
  surface_attribs[1].value.value.i = VA_SURFACE_ATTRIB_USAGE_HINT_VPP_READ;

  va_status = vaCreateSurfaces (va_display, VA_RT_FORMAT_RGB32,
                                view_creator_vaapi->source_width,
                                view_creator_vaapi->source_height,
                                &view_creator_vaapi->bgrx_surface, 1,
                                surface_attribs, G_N_ELEMENTS (surface_attribs));
  if (va_status != VA_STATUS_SUCCESS)
    {
      g_rec_mutex_unlock (view_creator_vaapi->va_mutex);
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                   "Failed to create VA BGRX upload surface: %s",
                   vaErrorStr (va_status));
      return FALSE;
    }

  va_status = vaCreateContext (va_display, view_creator_vaapi->vpp_config,
                               view_creator_vaapi->target_width,
                               view_creator_vaapi->target_height,
                               VA_PROGRESSIVE, NULL, 0,
                               &view_creator_vaapi->vpp_context);
  g_rec_mutex_unlock (view_creator_vaapi->va_mutex);
  if (va_status != VA_STATUS_SUCCESS)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_FAILED,
                   "Failed to create VA VPP context: %s",
                   vaErrorStr (va_status));
      return FALSE;
    }

  return TRUE;
}

GrdRdpViewCreatorVaapi *
grd_rdp_view_creator_vaapi_new (GrdHwAccelVaapi  *hwaccel_vaapi,
                                uint32_t          target_width,
                                uint32_t          target_height,
                                uint32_t          source_width,
                                uint32_t          source_height,
                                GError          **error)
{
  g_autoptr (GrdRdpViewCreatorVaapi) view_creator_vaapi = NULL;

  view_creator_vaapi = g_object_new (GRD_TYPE_RDP_VIEW_CREATOR_VAAPI, NULL);
  view_creator_vaapi->hwaccel_vaapi = g_object_ref (hwaccel_vaapi);
  view_creator_vaapi->va_display =
    grd_hwaccel_vaapi_get_va_display (hwaccel_vaapi);
  view_creator_vaapi->va_mutex =
    grd_hwaccel_vaapi_get_mutex (hwaccel_vaapi);
  view_creator_vaapi->target_width = target_width;
  view_creator_vaapi->target_height = target_height;
  view_creator_vaapi->source_width = source_width;
  view_creator_vaapi->source_height = source_height;

  view_creator_vaapi->damage_detector =
    grd_damage_detector_sw_new (source_width, source_height);
  view_creator_vaapi->buffer_wrapper_new = grd_local_buffer_wrapper_rdp_new ();
  view_creator_vaapi->buffer_wrapper_old = grd_local_buffer_wrapper_rdp_new ();

  if (!initialize_vpp (view_creator_vaapi, error))
    return NULL;

  return g_steal_pointer (&view_creator_vaapi);
}

static void
grd_rdp_view_creator_vaapi_dispose (GObject *object)
{
  GrdRdpViewCreatorVaapi *view_creator_vaapi =
    GRD_RDP_VIEW_CREATOR_VAAPI (object);

  g_clear_object (&view_creator_vaapi->buffer_wrapper_old);
  g_clear_object (&view_creator_vaapi->buffer_wrapper_new);
  g_clear_object (&view_creator_vaapi->damage_detector);

  if (view_creator_vaapi->hwaccel_vaapi)
    {
      VADisplay va_display = view_creator_vaapi->va_display;

      g_rec_mutex_lock (view_creator_vaapi->va_mutex);
      if (view_creator_vaapi->vpp_context != VA_INVALID_ID)
        {
          vaDestroyContext (va_display, view_creator_vaapi->vpp_context);
          view_creator_vaapi->vpp_context = VA_INVALID_ID;
        }
      if (view_creator_vaapi->bgrx_surface != VA_INVALID_SURFACE)
        {
          vaDestroySurfaces (va_display, &view_creator_vaapi->bgrx_surface, 1);
          view_creator_vaapi->bgrx_surface = VA_INVALID_SURFACE;
        }
      if (view_creator_vaapi->vpp_config != VA_INVALID_ID)
        {
          vaDestroyConfig (va_display, view_creator_vaapi->vpp_config);
          view_creator_vaapi->vpp_config = VA_INVALID_ID;
        }
      g_rec_mutex_unlock (view_creator_vaapi->va_mutex);

      g_clear_object (&view_creator_vaapi->hwaccel_vaapi);
    }

  G_OBJECT_CLASS (grd_rdp_view_creator_vaapi_parent_class)->dispose (object);
}

static void
grd_rdp_view_creator_vaapi_init (GrdRdpViewCreatorVaapi *view_creator_vaapi)
{
  view_creator_vaapi->vpp_config = VA_INVALID_ID;
  view_creator_vaapi->vpp_context = VA_INVALID_ID;
  view_creator_vaapi->bgrx_surface = VA_INVALID_SURFACE;
}

static void
grd_rdp_view_creator_vaapi_class_init (GrdRdpViewCreatorVaapiClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GrdRdpViewCreatorClass *view_creator_class =
    GRD_RDP_VIEW_CREATOR_CLASS (klass);

  object_class->dispose = grd_rdp_view_creator_vaapi_dispose;

  view_creator_class->create_view = grd_rdp_view_creator_vaapi_create_view;
  view_creator_class->finish_view = grd_rdp_view_creator_vaapi_finish_view;
}
