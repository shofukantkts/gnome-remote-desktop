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

#ifndef GRD_IMAGE_VIEW_VAAPI_H
#define GRD_IMAGE_VIEW_VAAPI_H

#include <va/va.h>

#include "grd-image-view.h"

#define GRD_TYPE_IMAGE_VIEW_VAAPI (grd_image_view_vaapi_get_type ())
G_DECLARE_FINAL_TYPE (GrdImageViewVaapi, grd_image_view_vaapi,
                      GRD, IMAGE_VIEW_VAAPI, GrdImageView)

GrdImageViewVaapi *grd_image_view_vaapi_new (VASurfaceID va_surface);

VASurfaceID grd_image_view_vaapi_get_surface (GrdImageViewVaapi *image_view_vaapi);

#endif /* GRD_IMAGE_VIEW_VAAPI_H */
