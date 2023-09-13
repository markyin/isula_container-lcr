/******************************************************************************
 * lcr: utils library for iSula
 *
 * Copyright (c) Huawei Technologies Co., Ltd. 2020. All rights reserved.
 *
 * Authors:
 * Haozi007 <liuhao27@huawei.com>
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 ********************************************************************************/

#ifndef _ISULA_UTILS_BUFFER_H
#define _ISULA_UTILS_BUFFER_H

#include <stdlib.h>

#ifdef __cplusplus
extern "C" {
#endif

struct __isula_buffer;

typedef void (*clear_op)(struct __isula_buffer *buf);
typedef int (*nappend_op)(struct __isula_buffer *buf, size_t length, const char *format, ...);
typedef char *(*to_str_op)(const struct __isula_buffer *buf);
typedef size_t (*length_op)(const struct __isula_buffer *buf);

struct __isula_buffer {
    char *contents;
    size_t bytes_used;
    size_t total_size;
    clear_op clear;
    nappend_op nappend;
    to_str_op to_str;
    length_op length;
};
typedef struct __isula_buffer isula_buffer;

isula_buffer *isula_buffer_alloc(size_t initial_size);
void isula_buffer_free(isula_buffer *buf);

#ifdef __cplusplus
}
#endif

#endif