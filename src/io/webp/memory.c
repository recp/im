/*
 * Copyright (C) 2026 Recep Aslantas
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "memory.h"

#include <limits.h>
#include <webp/decode.h>

static inline uint32_t
webp_size(const uint8_t *data) {
  return (uint32_t)data[4] | (uint32_t)data[5] << 8
         | (uint32_t)data[6] << 16 | (uint32_t)data[7] << 24;
}

IM_HIDE
ImResult
webp_header_mem(ImInfo *info, const uint8_t *data, size_t len) {
  WebPBitstreamFeatures bits;
  uint32_t              size;

  if (len < 12u)
    return IM_EBADF;

  size = webp_size(data);
  if (size < 4u || size > len - 8u
      || WebPGetFeatures(data, (size_t)size + 8u, &bits) != VP8_STATUS_OK
      || bits.has_animation || bits.width <= 0 || bits.height <= 0)
    return IM_EBADF;

  info->fileFormatType   = IM_FILEFORMATTYPE_WEBP;
  info->width            = (uint32_t)bits.width;
  info->height           = (uint32_t)bits.height;
  info->bitsPerComponent = 8u;
  info->components       = bits.has_alpha ? 4u : 3u;
  info->opacity          = bits.has_alpha != 0;
  info->pages            = 1u;
  return IM_OK;
}

IM_HIDE
ImResult
webp_dec_mem(ImImage **dest, const uint8_t *data, size_t len,
             const im_open_config_t *conf) {
  ImInfo   info = {0};
  ImImage *im;
  uint8_t *pixels;
  size_t   row, stride, bytes;

  if (webp_header_mem(&info, data, len) != IM_OK || conf->region || conf->scale > 1u
      || conf->paletteIndexes || conf->rowPadding || conf->opacity || conf->page > 1u
      || conf->openIntent != IM_OPEN_INTENT_READONLY)
    return IM_EBADF;

  row    = (size_t)info.width * 4u;
  stride = conf->dest ? conf->destStride : row;
  if (stride < row || stride > INT_MAX || (SIZE_MAX - row) / stride < info.height - 1u)
    return IM_EBADF;

  bytes = (info.height - 1u) * stride + row;
  if (conf->dest && bytes > conf->destSize)
    return IM_EBADF;
  if (!conf->dest && conf->memoryLimit && bytes > conf->memoryLimit)
    return IM_ENOMEM;

  if (!(im = calloc(1, sizeof(*im))))
    return IM_ENOMEM;

  pixels = conf->dest;
  if (!pixels) {
    if (!(im->data.data = malloc(bytes))) {
      free(im);
      return IM_ENOMEM;
    }

    pixels = im->data.data;
  }

  len = (size_t)webp_size(data) + 8u;
  if (!WebPDecodeRGBAInto(data, len, pixels, bytes, (int)stride)) {
    im_free(im);
    return IM_EBADF;
  }

  im->fileFormatType     = IM_FILEFORMATTYPE_WEBP;
  im->format             = IM_FORMAT_RGBA;
  im->alphaInfo          = IM_ALPHA_LAST;
  im->width              = info.width;
  im->height             = info.height;
  im->bitsPerComponent   = 8u;
  im->bitsPerPixel       = 32u;
  im->bytesPerPixel      = 4u;
  im->componentsPerPixel = 4u;
  im->row_pad_last       = (uint32_t)(stride - row);
  im->len                = bytes;
  im->openIntent         = conf->openIntent;

  if (conf->bytesRead)
    *conf->bytesRead = len;

  *dest = im;
  return IM_OK;
}
