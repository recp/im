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
#include <zlib.h>

typedef struct png_pass_t {
  uint8_t x, y, dx, dy;
} png_pass_t;

typedef struct png_reader_t {
  z_stream       stream;
  const uint8_t *palette, *alpha;
  uint8_t       *line, *above, *pixels;
  size_t         stride;
  uint32_t       width, height, columns, rows, row, span, channels, depth;
  uint32_t       colors, keys, pass, step;
  uint8_t        type;
} png_reader_t;

static uint32_t
be32(const uint8_t *p) {
  return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

IM_HIDE
ImResult
png_header_mem(ImInfo *info, const uint8_t *data, size_t len) {
  static const uint8_t components[7] = {1, 0, 3, 1, 2, 0, 4};
  uint32_t             width, height;
  uint8_t              type, depth;

  if (len < 33u || be32(data + 8) != 13u || memcmp(data + 12, "IHDR", 4u)
      || crc32(0u, data + 12, 17u) != be32(data + 29))
    return IM_EBADF;

  width  = be32(data + 16);
  height = be32(data + 20);
  depth  = data[24];
  type   = data[25];
  if (!width || !height || width > 0x7fffffffu || height > 0x7fffffffu
      || type > 6u || !components[type] || data[26] || data[27] || data[28] > 1u
      || !(depth == 8u || (depth == 16u && type != 3u)
           || ((type == 0u || type == 3u) && (depth == 1u || depth == 2u || depth == 4u))))
    return IM_EBADF;

  info->fileFormatType   = IM_FILEFORMATTYPE_PNG;
  info->width            = width;
  info->height           = height;
  info->bitsPerComponent = depth;
  info->components       = components[type];
  info->opacity          = type == 4u || type == 6u;
  info->pages            = 1u;
  return IM_OK;
}

static const png_pass_t passes[] = {
  {0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4},
  {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}, {0, 0, 1, 1}
};

static void
begin_pass(png_reader_t *r) {
  const png_pass_t *p;

  while (r->pass < IM_ARRAY_LEN(passes)) {
    p = &passes[r->pass];
    if (r->width > p->x && r->height > p->y) {
      r->columns = (r->width - p->x + p->dx - 1u) / p->dx;
      r->rows    = (r->height - p->y + p->dy - 1u) / p->dy;
      r->span    = (r->columns * r->depth * r->channels + 7u) / 8u;
      r->row     = 0u;
      memset(r->above, 0, r->span);
      r->stream.next_out  = r->line;
      r->stream.avail_out = r->span + 1u;
      return;
    }
    r->pass++;
  }

  /* leave one byte to consume the stream trailer and detect excess data. */
  r->stream.next_out  = r->line;
  r->stream.avail_out = 1u;
}

static bool
finish_row(png_reader_t *r) {
  const png_pass_t *p;
  const uint8_t    *prev, *key;
  uint8_t          *row, *dst, *swap;
  uint32_t          i, k, j, mask, unit, value[4];
  int               a, b, c, l, u, ul;
  uint8_t           filter, alpha;

  if (r->pass >= IM_ARRAY_LEN(passes) || r->line[0] > 4u)
    return false;

  filter = r->line[0];
  row    = r->line + 1;
  prev   = r->above;
  for (i = 0u; filter && i < r->span; i++) {
    a = i < r->step ? 0 : row[i - r->step];
    b = prev[i];
    if (filter == 1u) {
      row[i] += a;
    } else if (filter == 2u) {
      row[i] += b;
    } else if (filter == 3u) {
      row[i] += (a + b) >> 1;
    } else {
      c  = i < r->step ? 0 : prev[i - r->step];
      l  = abs(b - c);
      u  = abs(a - c);
      ul = abs(a + b - 2 * c);
      row[i] += l <= u && l <= ul ? a : u <= ul ? b : c;
    }
  }

  p   = &passes[r->pass];
  dst = r->pixels + r->stride * (p->y + p->dy * r->row) + 4u * p->x;
  if (r->type == 6u && r->depth == 8u && p->dx == 1u) {
    memcpy(dst, row, r->span);
  } else if (r->type == 2u && r->depth == 8u && p->dx == 1u && !r->alpha) {
    for (i = 0u; i < r->columns; i++) {
      dst[4u * i]      = row[3u * i];
      dst[4u * i + 1u] = row[3u * i + 1u];
      dst[4u * i + 2u] = row[3u * i + 2u];
      dst[4u * i + 3u] = 255u;
    }
  } else {
    unit = r->depth == 16u ? 2u : 1u;
    mask = (1u << r->depth) - 1u;
    for (i = 0u; i < r->columns; i++) {
      key = r->alpha;
      alpha = 255u;
      if (r->depth < 8u) {
        k = i * r->depth;
        value[0] = (row[k >> 3u] >> (8u - r->depth - (k & 7u))) & mask;
      } else {
        for (j = 0u; j < r->channels; j++) {
          k = (i * r->channels + j) * unit;
          value[j] = unit == 2u ? (row[k] << 8u) | row[k + 1u] : row[k];
        }
      }

      if (r->type == 3u) {
        k = value[0];
        if (k >= r->colors)
          return false;

        memcpy(dst, r->palette + 3u * k, 3u);
        dst[3] = k < r->keys ? key[k] : 255u;
      } else {
        if (key) {
          for (j = 0u; j < r->channels; j++) {
            if (value[j] != ((uint32_t)key[2u * j] << 8u | key[2u * j + 1u]))
              break;
          }

          if (j == r->channels)
            alpha = 0u;
        }

        if (r->depth == 16u) {
          for (j = 0u; j < r->channels; j++)
            value[j] >>= 8u;
        } else if (r->depth < 8u) {
          value[0] *= 255u / mask;
        }

        dst[0] = value[0];
        dst[1] = r->channels < 3u ? value[0] : value[1];
        dst[2] = r->channels < 3u ? value[0] : value[2];
        dst[3] = r->type & 4u ? value[r->channels - 1u] : alpha;
      }

      if (i + 1u < r->columns)
        dst += 4u * p->dx;
    }
  }

  swap     = r->above;
  r->above = row;
  r->line  = swap - 1;
  if (++r->row == r->rows) {
    r->pass = r->pass == 6u ? 8u : r->pass + 1u;
    begin_pass(r);
  } else {
    r->stream.next_out  = r->line;
    r->stream.avail_out = r->span + 1u;
  }
  return true;
}

IM_HIDE
ImResult
png_dec_mem(ImImage **dest, const uint8_t *data, size_t len,
            const im_open_config_t *conf) {
  png_reader_t    r = {0};
  ImInfo          info = {0};
  ImImage        *im = NULL;
  const uint8_t  *tag, *part;
  uint8_t        *scratch = NULL;
  size_t          bytes, row, used = 33u;
  uint32_t        n, before;
  int             rc;
  ImResult        result = IM_EBADF;
  bool            ended = false, started = false, closed = false;

  if (png_header_mem(&info, data, len) != IM_OK || conf->region || conf->scale > 1u
      || conf->paletteIndexes || conf->rowPadding || conf->opacity || conf->page > 1u
      || conf->openIntent != IM_OPEN_INTENT_READONLY)
    return IM_EBADF;

  r.width    = info.width;
  r.height   = info.height;
  r.type     = data[25];
  r.channels = info.components;
  r.depth    = info.bitsPerComponent;
  r.step     = (r.channels * r.depth + 7u) / 8u;
  r.pass     = data[28] ? 0u : 7u;
  if (r.width > UINT32_MAX / 4u || r.width > (UINT32_MAX - 7u) / (r.channels * r.depth)
      || SIZE_MAX / r.width / 4u < r.height)
    return IM_ENOMEM;

  row      = 1u + (r.width * r.channels * r.depth + 7u) / 8u;
  r.stride = (size_t)r.width * 4u;
  bytes    = (size_t)r.height * r.stride;
  if (conf->dest) {
    if (conf->destStride < r.stride || conf->destSize < r.stride
        || (conf->destSize - r.stride) / conf->destStride < r.height - 1u
        || conf->destStride - r.stride > UINT32_MAX)
      return IM_EBADF;

    r.stride = conf->destStride;
    bytes    = 0u;
  }

  if ((conf->memoryLimit && (bytes > conf->memoryLimit
       || row > (conf->memoryLimit - bytes) / 2u)) || row > SIZE_MAX / 2u)
    return IM_ENOMEM;

  if (!(im = calloc(1, sizeof(*im))))
    return IM_ENOMEM;

  r.pixels = conf->dest;
  if (!r.pixels) {
    if (!(im->data.data = malloc(bytes))) {
      free(im);
      return IM_ENOMEM;
    }
    r.pixels = im->data.data;
  }

  if (!(scratch = malloc(2u * row)) || inflateInit(&r.stream) != Z_OK) {
    free(scratch);
    im_free(im);
    return IM_ENOMEM;
  }

  r.line  = scratch;
  r.above = scratch + row + 1u;
  begin_pass(&r);
  while (len - used >= 12u) {
    n    = be32(data + used);
    tag  = data + used + 4u;
    part = tag + 4u;
    if (n > 0x7fffffffu || n > len - used - 12u
        || crc32(0u, tag, n + 4u) != be32(part + n))
      goto cleanup;

    used += n + 12u;
    if (!memcmp(tag, "IDAT", 4u)) {
      if (closed || (r.type == 3u && !r.palette))
        goto cleanup;

      started = true;
      r.stream.next_in  = (Bytef *)part;
      r.stream.avail_in = n;
      while (r.stream.avail_in) {
        if (ended)
          goto cleanup;

        before = r.stream.avail_in;
        rc = inflate(&r.stream, Z_NO_FLUSH);
        if (rc == Z_MEM_ERROR) {
          result = IM_ENOMEM;
          goto cleanup;
        }

        if (rc != Z_OK && rc != Z_STREAM_END)
          goto cleanup;

        ended = rc == Z_STREAM_END;
        if (!r.stream.avail_out) {
          if (!finish_row(&r))
            goto cleanup;
        } else if (!ended && r.stream.avail_in == before) {
          goto cleanup;
        }
      }
      continue;
    }

    if (started)
      closed = true;

    if (!memcmp(tag, "IEND", 4u)) {
      if (n || !ended || r.pass != IM_ARRAY_LEN(passes))
        goto cleanup;

      im->fileFormatType     = IM_FILEFORMATTYPE_PNG;
      im->format             = IM_FORMAT_RGBA;
      im->alphaInfo          = IM_ALPHA_LAST;
      im->width              = r.width;
      im->height             = r.height;
      im->bitsPerComponent   = 8u;
      im->bitsPerPixel       = 32u;
      im->bytesPerPixel      = 4u;
      im->componentsPerPixel = 4u;
      im->row_pad_last       = (uint32_t)(r.stride - r.width * 4u);
      im->len                = (r.height - 1u) * r.stride + r.width * 4u;
      im->openIntent         = conf->openIntent;

      if (conf->bytesRead)
        *conf->bytesRead = used;

      *dest = im;
      result = IM_OK;
      break;
    }

    if (!memcmp(tag, "PLTE", 4u)) {
      if (started || r.palette || r.alpha || !n || n > 768u || n % 3u
          || r.type == 0u || r.type == 4u || (r.type == 3u && n / 3u > (1u << r.depth)))
        goto cleanup;

      r.palette = part;
      r.colors  = n / 3u;
    } else if (!memcmp(tag, "tRNS", 4u)) {
      if (started || r.alpha || !n || (r.type & 4u)
          || (r.type == 3u ? n > r.colors : n != r.channels * 2u))
        goto cleanup;

      r.alpha = part;
      r.keys  = n;
    } else if (!(tag[0] & 32u)) {
      goto cleanup;
    }
  }

cleanup:
  inflateEnd(&r.stream);
  free(scratch);
  if (result != IM_OK)
    im_free(im);

  return result;
}
