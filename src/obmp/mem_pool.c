/******************************************************************************
 * Copyright (c) KylinSoft  Co., Ltd. 2021. All rights reserved.
 * lcr licensed under the Mulan PSL v2.

 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *     http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY OR FIT FOR A PARTICULAR
 * PURPOSE.
 * See the Mulan PSL v2 for more details.
 * Author: xiapin
 * Create: 2021-12-24
 * Description: provide memory pool implement.
 ******************************************************************************/
#include "obmp.h"
#include <string.h>
#include <unistd.h>
#include <malloc.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include "mem_block.h"
#include "obmp_type.h"

#define ALIGNED_TO_8(size)      ALIGN(size, 8)
#define OBMP_LOCK(m)            pthread_mutex_lock(m)
#define OBMP_UNLOCK(m)          pthread_mutex_unlock(m)

static pthread_key_t g_thread_key;
static pthread_once_t g_thread_once;
static mem_pool_t *g_mem_pool;

enum {
    BIG_BLK_LEVEL_L     = 0,
    BIG_BLK_LEVER_H,

    BIG_BLK_LEVER_NR,
};

static void *obmp_gc_thread(void *arg);

/**
 * @description: Allocate a thread cache and init it.
 * @param {U32} block_cnt
 * @param {U8} slice_size
 * @return {thread_cache_t *}
 */
static thread_cache_t *obmp_thread_cache_init(U32 block_cnt)
{
    thread_cache_t *thread_cache = clib_malloc(sizeof(thread_cache_t));
    MP_ASSERT(thread_cache != NULL);

    thread_cache->chunk = NULL;
    thread_cache->is_main_area = 0;
    thread_cache->block_cnt = block_cnt;
    thread_cache->big_blocks = mem_block_init(BIG_BLK_LEVER_NR);
    thread_cache->mem_blocks = mem_block_init(block_cnt);
    pthread_mutex_init(&thread_cache->t_mutex, NULL);

    return thread_cache;
}

/**
 * @description: Global object init. block count and slice size affect the max memory block size, for example,
 *               slice is 8, max block count is 128, so the max cache block memory size is 8*128 = 1024 byte
 * @param {U32} thread_count
 * @param {U32} small_block_cnt
 * @param {U32} small_slice_size
 * @return {mem_pool_t *}
 */
static mem_pool_t *obmp_global_init
(U32 thread_count, U32 block_cnt)
{
    U32 i = 0;

    mem_pool_t *mp = (mem_pool_t *)clib_malloc(sizeof(mem_pool_t));
    MP_ASSERT(mp != NULL);
    memset(mp, 0, sizeof(mem_pool_t));

    pthread_mutex_init(&mp->m_mutex, NULL);
    mp->used_caches_cnt = 0;
    mp->thread_cache_cnt = thread_count;
    mp->thread_caches = (thread_cache_t **)clib_malloc(thread_count * sizeof(void *));

    for (i = 0; i < thread_count; i++) {
        (mp->thread_caches)[i] = obmp_thread_cache_init(block_cnt);
    }

    return mp;
}

/**
 * @description: For pthread destroy callback.
 * @param {thread_cache_t} *thrd_cache
 * @return {*}
 */
static void on_thrd_cache_recycle(thread_cache_t *thrd_cache)
{
    MP_ASSERT(thrd_cache != NULL);

    if (1 == thrd_cache->is_main_area) {
        return;
    }
    OBMP_UNLOCK(&thrd_cache->t_mutex);

    OBMP_LOCK(&g_mem_pool->m_mutex);
    g_mem_pool->used_caches_cnt--;
    OBMP_UNLOCK(&g_mem_pool->m_mutex);
}

/**
 * @description: Each process call once, for global initialization.
 * @param {*}
 * @return {*}
 */
static void obmp_init(void)
{
    pthread_t gc;

    mallopt(M_ARENA_MAX, sysconf(_SC_NPROCESSORS_CONF));
    pthread_key_create(&g_thread_key, (void (*)(void *))on_thrd_cache_recycle);
    g_mem_pool = obmp_global_init(SUPPORT_THREAD_MAX, MAX_BLOCK_COUNT);

    pthread_create(&gc, NULL, obmp_gc_thread, NULL);
}

/**
 * @description: Obtain memory from thread specific cache.
 * @param {thread_cache_t} *thrd_cache
 * @param {size_t} size
 * @return {*}
 */
static void *obmp_get_mem_from_thread_cache(thread_cache_t *thrd_cache, size_t size)
{
    mem_block_info_t *mem_block;

    MP_ASSERT(thrd_cache != NULL);

    U32 block_index = (size >> SLICE_SHIFT) - !(size & SLICE_MASK);
    if (unlikely(thrd_cache->chunk == NULL)) { // after gc, realloc memory units
        alloc_tcache_chunk(&(thrd_cache->chunk), thrd_cache->is_main_area ? MAIN_AREA_SIZE : PER_CACHE_SIZE);
    }

    if (block_index < thrd_cache->block_cnt) {
        mem_block = thrd_cache->mem_blocks[block_index];
        return get_mem_from_block(thrd_cache->chunk, mem_block, SLICE_SIZE * (block_index + 1));
    } else {
        mem_block = (size <= 1024) ? thrd_cache->big_blocks[BIG_BLK_LEVEL_L] : thrd_cache->big_blocks[BIG_BLK_LEVER_H];
        return get_mem_from_block(thrd_cache->chunk, mem_block, ALIGNED_TO_8(size));
    }

    return NULL;
}

/**
 * @description: Called when a thread is created and call obmp_malloc, Get tcache from memory pool.
 * @param {mem_pool_t} *mp
 * @return {*} success return valid thread_cache_t *, or NULL pointer if here is no available tcache.
 */
static thread_cache_t *obmp_get_thread_cache(mem_pool_t *mp)
{
    U32 i = 0;
    thread_cache_t *thrd_cache = NULL;

    if (mp->used_caches_cnt >= mp->thread_cache_cnt) {
        return NULL;
    }

    for (i = 0; i < mp->thread_cache_cnt; i++) {
        if (pthread_mutex_trylock(&(mp->thread_caches[i]->t_mutex))) {
            continue;
        }

        thrd_cache = mp->thread_caches[i];
#ifdef OBMP_DEBUG
        thrd_cache->tid = syscall(SYS_gettid);
#endif
        thrd_cache->is_main_area = (i == 0);

        OBMP_LOCK(&mp->m_mutex);
        mp->used_caches_cnt++;
        OBMP_UNLOCK(&mp->m_mutex);
        return thrd_cache;
    }

    return NULL;
}

/**
 * @description: Free a address which from clibrary or memory pool.
 * @param {void} *ptr
 * @return {*}
 */
void obmp_free(void *ptr)
{
    if (unlikely(ptr == NULL)) {
        return;
    }

    mem_unit_t *unit_info = ptr_to_mem_unit(ptr);

    /* from mem pool */
    if (unit_info->ptr == ptr) {
        if (unit_info->info.belongs == 1) { /* free to memory pool */
            unit_info->info.is_free = 1;
        } else {
            clib_free(unit_info);
        }

        return;
    }

    /* not from mem pool, free imediately */
    clib_free(ptr);
}

/**
 * @description: Allocate memory from memory pool.
 * @param {size_t} size
 * @return {*} A pointer to the allocated memory, On error, return NULL
 */
void *obmp_malloc(size_t size)
{
    pthread_once(&g_thread_once, obmp_init);

    if (unlikely(size == 0)) {
        return clib_malloc(0);
    }

    thread_cache_t *thread_cache = (thread_cache_t *)pthread_getspecific(g_thread_key);
    if (unlikely(thread_cache == NULL)) {
        thread_cache = obmp_get_thread_cache(g_mem_pool);
        if (thread_cache == NULL) { // TODO: expand tcache count
            return get_mem_from_clib(size);
        }
        pthread_setspecific(g_thread_key, thread_cache);
    }

    return obmp_get_mem_from_thread_cache(thread_cache, size);
}

/**
 * @description: Release an idle tcache memory back to system.
 * @param {thread_cache_t} *thread_cache
 * @return {*}
 */
static void obmp_thread_cache_shrink(thread_cache_t *thread_cache)
{
    S32 i;
    block_stats_t blk_stat;

    for (i = 0; i < BIG_BLK_LEVER_NR; i++) {
        get_block_status(thread_cache->chunk->buffer, thread_cache->big_blocks[i], &blk_stat);
        if (blk_stat.used != 0) {
            return;
        }
    }

    for (i = 0; i < thread_cache->block_cnt; i++) {
        get_block_status(thread_cache->chunk->buffer, thread_cache->mem_blocks[i], &blk_stat);
        if (blk_stat.used != 0) {
            /* If some block is in used, cannot free all cache. */
            return;
        }
    }

    // clear all blocks
    for (i = 0; i < BIG_BLK_LEVER_NR; i++) {
        thread_cache->big_blocks[i]->mem_units = NULL;
    }

    for (i = 0; i < thread_cache->block_cnt; i++) {
        thread_cache->mem_blocks[i]->mem_units = NULL;
    }
    release_tcache_chunk(&thread_cache->chunk);
}

/**
 * @description: Scan memory pool and release idle tcache memory occupy.
 * @param {mem_pool_t} *mem_pool
 * @return {*}
 */
void obmp_shrink(mem_pool_t *mem_pool)
{
#define MEM_POOL_LOCK           OBMP_LOCK(&mem_pool->m_mutex)
#define MEM_POOL_UNLOCK         OBMP_UNLOCK(&mem_pool->m_mutex)
    U32 i = 0;

    for (i = 0; i < mem_pool->thread_cache_cnt; i++) {
        if (mem_pool->thread_caches[i]->chunk == NULL) {
            continue;
        }

        if (pthread_mutex_trylock(&mem_pool->thread_caches[i]->t_mutex)) {
            continue;
        }

        MEM_POOL_LOCK;
        mem_pool->used_caches_cnt++;
        MEM_POOL_UNLOCK;

        obmp_thread_cache_shrink(mem_pool->thread_caches[i]);
        OBMP_UNLOCK(&mem_pool->thread_caches[i]->t_mutex);

        MEM_POOL_LOCK;
        mem_pool->used_caches_cnt--;
        MEM_POOL_UNLOCK;
    }
}

/**
 * @description: memory global option set.
 * @param {MP_OPT} opt
 * @param {void} *value
 * @return {S32}
 */
S32 obmp_set(MP_OPT opt, void *value)
{
    OBMP_UNUSED_VAR(opt);
    OBMP_UNUSED_VAR(value);

    thread_cache_t *cache = pthread_getspecific(g_thread_key);

    if (cache != NULL) {
        OBMP_UNLOCK(&cache->t_mutex);

        OBMP_LOCK(&g_mem_pool->m_mutex);
        g_mem_pool->used_caches_cnt--;
        OBMP_UNLOCK(&g_mem_pool->m_mutex);
    }

    pthread_setspecific(g_thread_key, g_mem_pool->thread_caches[0]);

    return 0;
}

/**
 * @description: For debug, print each thread cache memory usage state to stderr.
 * @param {*}
 * @return {*}
 */
void obmp_print_cache_state(void)
{
#define DBG_CACHE   (g_mem_pool->thread_caches[i])
    U32 i, j;
    block_stats_t blk_stat = {0};

    for (i = 0; i < g_mem_pool->thread_cache_cnt; i++) {
        if (DBG_CACHE->chunk == NULL) {
            continue;
        }
        fprintf(stderr, "Cache:%u offset:%u\n", i, DBG_CACHE->chunk->offset);

        for (j = 0; j < BIG_BLK_LEVER_NR; j++) {
            get_block_status(DBG_CACHE->chunk->buffer, DBG_CACHE->big_blocks[j], &blk_stat);
            fprintf(stderr, "####big block:%u alloced:%d used:%d\n", j, blk_stat.alloced, blk_stat.used);
        }

        for (j = 0; j < DBG_CACHE->block_cnt; j++) {
            get_block_status(DBG_CACHE->chunk->buffer, DBG_CACHE->mem_blocks[j], &blk_stat);
            fprintf(stderr, "####block:%u alloced:%d used:%d\n", j, blk_stat.alloced, blk_stat.used);
        }
    }
}

/**
 * @description: Memory recycle thread.
 * @param {void} *arg
 * @return {*}
 */
static void *obmp_gc_thread(void *arg)
{
    OBMP_UNUSED_VAR(arg);
    pthread_detach(pthread_self());
    prctl(PR_SET_NAME, "mempool_gc");

    U16 count = 0;
    U16 last_used_cnt = 0;

    while (g_mem_pool) {
        if (last_used_cnt != g_mem_pool->used_caches_cnt) {
            last_used_cnt = g_mem_pool->used_caches_cnt;
            count = 0;
            sleep(10);
            continue;
        }

        if (g_mem_pool->used_caches_cnt <= (g_mem_pool->thread_cache_cnt >> 1)) {
            count++;
        } else {
            count = 0;
        }

#ifdef OBMP_DEBUG
        struct mallinfo info = mallinfo();
        fprintf(stderr, "library malloced:%d\n", info.uordblks);
        //malloc_stats();
#endif
        /* Detect every 15 seconds, if thread cache is stable, try to release idle memory chunk */
        if (count == 3) {
            malloc_trim(0);
            obmp_shrink(g_mem_pool);
            count = 0;
        }

        sleep(5);
    }

    return NULL;
}

/**
 * @description: For hook free function, as a result of some pointer probably freed by a third party library.
 * @param {*}
 * @return {*}
 */
void free(void *p)
{
    obmp_free(p);
}
