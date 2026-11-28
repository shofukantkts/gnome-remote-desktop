/*
 * Copyright (C) 2024 Pascal Nowack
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

#include "grd-image-view-vaapi.h"

struct _GrdImageViewVaapi
{
  GrdImageView parent;

  VASurfaceID va_surface;
};

G_DEFINE_TYPE (GrdImageViewVaapi, grd_image_view_vaapi,
               GRD_TYPE_IMAGE_VIEW)

VASurfaceID
grd_image_view_vaapi_get_surface (GrdImageViewVaapi *image_view_vaapi)
{
  return image_view_vaapi->va_surface;
}

static void
grd_image_view_vaapi_notify_image_view_release (GrdImageView *image_view)
{
}

GrdImageViewVaapi *
grd_image_view_vaapi_new (VASurfaceID va_surface)
{
  GrdImageViewVaapi *image_view_vaapi;

  image_view_vaapi = g_object_new (GRD_TYPE_IMAGE_VIEW_VAAPI, NULL);
  image_view_vaapi->va_surface = va_surface;

  return image_view_vaapi;
}

static void
grd_image_view_vaapi_init (GrdImageViewVaapi *image_view_vaapi)
{
  image_view_vaapi->va_surface = VA_INVALID_SURFACE;
}

static void
grd_image_view_vaapi_class_init (GrdImageViewVaapiClass *klass)
{
  GrdImageViewClass *image_view_class = GRD_IMAGE_VIEW_CLASS (klass);

  image_view_class->notify_image_view_release =
    grd_image_view_vaapi_notify_image_view_release;
}
