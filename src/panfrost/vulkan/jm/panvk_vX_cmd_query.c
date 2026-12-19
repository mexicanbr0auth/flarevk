/*
 * Copyright © 2024 Collabora Ltd. and Red Hat Inc.
 * SPDX-License-Identifier: MIT
 */

#include "util/os_time.h"

#include "libpan_dgc.h"
#include "nir_builder.h"

#include "vk_log.h"
#include "vk_meta.h"
#include "vk_pipeline.h"

#include "genxml/gen_macros.h"

#include "panvk_buffer.h"
#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_meta.h"
#include "panvk_cmd_precomp.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_macros.h"
#include "panvk_query_pool.h"

#include "libpan.h"

static nir_def *
panvk_nir_query_report_dev_addr(nir_builder *b, nir_def *pool_addr,
                                nir_def *query_stride, nir_def *query)
{
   return nir_iadd(b, pool_addr, nir_umul_2x32_64(b, query, query_stride));
}

static nir_def *
panvk_nir_available_dev_addr(nir_builder *b, nir_def *available_addr,
                             nir_def *query)
{
   nir_def *offset = nir_imul_imm(b, query, sizeof(uint32_t));
   return nir_iadd(b, available_addr, nir_u2u64(b, offset));
}

static void
panvk_emit_write_job(struct panvk_cmd_buffer *cmd, struct panvk_batch *batch,
                     enum mali_write_value_type type, uint64_t addr,
                     uint64_t value)
{
   struct pan_ptr job =
      pan_pool_alloc_desc(&cmd->desc_pool.base, WRITE_VALUE_JOB);

   pan_section_pack(job.cpu, WRITE_VALUE_JOB, PAYLOAD, payload) {
      payload.type = type;
      payload.address = addr;
      payload.immediate_value = value;
   };

#if PAN_ARCH < 9
   if (cmd->cur_batch == batch)
      panvk_per_arch(cmd_flush_pending_tilers)(cmd, 0);
#endif
   pan_jc_add_job(&batch->vtc_jc, MALI_JOB_TYPE_WRITE_VALUE, true, false, 0, 0,
                  &job, false);
   util_dynarray_append(&batch->jobs, job.cpu);
   batch->nr_write_jobs++;
}


/* Deferred query writes.
 *
 * EndQuery and WriteTimestamp used to close the open batch so their
 * WRITE_VALUE availability/timestamp job ran after the fragment work.
 * Inside a render pass that split costs a full framebuffer spill
 * store+load (~110 us at 720p on G57) plus a pipeline drain, per query.
 * Emulators that bracket every draw with an occlusion query (Switch
 * titles under Eden/Hokkaido) paid it hundreds of times per frame:
 * measured 104 us/draw against 4 us/draw on the stock driver.
 *
 * Instead, collect the writes on the batch and emit them from
 * cmd_close_batch in a write-only PANVK_BATCH_FRAG_ORDERED batch, the
 * same ordering timestamp batches already used: after this batch's
 * fragment atom, without holding back the next batch's vertex work.
 * Availability therefore still lands after the count is final, and a
 * timestamp still reads late, never early.
 *
 * The one case that must still split is reusing a slot whose write is
 * pending in the open batch: BeginQuery's zeroing write sits in the
 * vertex chain and would run before the fragment accumulation it is
 * supposed to precede, and a reset/copy must observe the finished
 * result. Those callers flush by closing the batch first.
 */
static void
panvk_defer_query_write(struct panvk_cmd_buffer *cmd, uint64_t addr,
                        uint64_t value, uint64_t report,
                        enum mali_write_value_type type)
{
   struct panvk_pending_query_write w = {
      .addr = addr, .value = value, .report = report, .type = type,
   };
   util_dynarray_append(&cmd->cur_batch->query_writes, w);
}

static bool
panvk_query_write_pending(struct panvk_cmd_buffer *cmd, uint64_t report)
{
   if (!cmd->cur_batch)
      return false;
   util_dynarray_foreach (&cmd->cur_batch->query_writes,
                          struct panvk_pending_query_write, w) {
      if (w->report == report)
         return true;
   }
   return false;
}

void
panvk_per_arch(cmd_flush_query_writes)(struct panvk_cmd_buffer *cmd,
                                       struct panvk_batch *batch)
{
   unsigned count = util_dynarray_num_elements(
      &batch->query_writes, struct panvk_pending_query_write);
   if (!count)
      return;

   assert(!cmd->cur_batch);
   struct panvk_batch *wb = panvk_per_arch(cmd_open_batch)(cmd);
   wb->order |= PANVK_BATCH_FRAG_ORDERED;
   util_dynarray_foreach (&batch->query_writes,
                          struct panvk_pending_query_write, w) {
      if (w->type == MALI_WRITE_VALUE_TYPE_SYSTEM_TIMESTAMP)
         wb->needs_permon = true;
      panvk_emit_write_job(cmd, wb, w->type, w->addr, w->value);
   }
   util_dynarray_clear(&batch->query_writes);
   panvk_per_arch(cmd_close_batch)(cmd);
}

static struct panvk_batch *
open_batch(struct panvk_cmd_buffer *cmd, bool *had_batch)
{
   bool res = cmd->cur_batch != NULL;

   if (!res)
      panvk_per_arch(cmd_open_batch)(cmd);

   *had_batch = res;

   return cmd->cur_batch;
}

static void
close_batch(struct panvk_cmd_buffer *cmd, bool had_batch)
{
   if (!had_batch)
      panvk_per_arch(cmd_close_batch)(cmd);
}

static void
panvk_emit_clear_queries(struct panvk_cmd_buffer *cmd,
                         struct panvk_query_pool *pool, bool availaible,
                         uint32_t first_query, uint32_t query_count)
{
   const struct panlib_clear_query_result_args push = {
      .pool_addr = panvk_priv_mem_dev_addr(pool->mem),
      .available_addr = panvk_priv_mem_dev_addr(pool->available_mem),
      .query_stride = pool->query_stride,
      .first_query = first_query,
      .query_count = query_count,
      .report_count = pool->reports_per_query,
      .availaible_value = availaible,
   };

   bool had_batch;
   struct panvk_batch *batch = open_batch(cmd, &had_batch);
   /* Every write to a timestamp pool is in line with the fragment atoms too, so a reset of one
    * need not hold back the next batch's geometry (a game resets its timer queries every
    * frame). */
   if (!had_batch && pool->vk.query_type == VK_QUERY_TYPE_TIMESTAMP) {
      batch->order |= PANVK_BATCH_FRAG_ORDERED;

      /* A few stamps: clearing their availability is all a reset needs (an unavailable value
       * is never returned), and WRITE_VALUE jobs alone let the atom take the fragment slot. */
      if (!availaible && query_count <= 16) {
         for (uint32_t i = 0; i < query_count; i++) {
            panvk_emit_write_job(cmd, batch, MALI_WRITE_VALUE_TYPE_IMMEDIATE_32,
                                 panvk_query_available_dev_addr(pool, first_query + i), 0);
         }
         close_batch(cmd, had_batch);
         return;
      }
   }
   struct panvk_precomp_ctx precomp_ctx = panvk_per_arch(precomp_cs)(cmd);
   panlib_clear_query_result_struct(&precomp_ctx, panlib_1d(query_count),
                                    PANLIB_BARRIER_NONE, push);
   close_batch(cmd, had_batch);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdResetQueryPool)(VkCommandBuffer commandBuffer,
                                  VkQueryPool queryPool, uint32_t firstQuery,
                                  uint32_t queryCount)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmd, commandBuffer);
   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);

   if (queryCount == 0)
      return;

   for (uint32_t i = 0; i < queryCount; i++) {
      if (panvk_query_write_pending(
             cmd, panvk_query_report_dev_addr(pool, firstQuery + i))) {
         panvk_per_arch(cmd_close_batch)(cmd);
         break;
      }
   }

   panvk_emit_clear_queries(cmd, pool, false, firstQuery, queryCount);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdWriteTimestamp2)(VkCommandBuffer commandBuffer,
                                   VkPipelineStageFlags2 stage,
                                   VkQueryPool queryPool, uint32_t query)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmd, commandBuffer);
   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);

   /* Deferred to a FRAG_ORDERED batch at close (see above): after all the work
    * recorded so far whatever the stage, without splitting the open batch or
    * holding back the next batch's geometry on kbase. A start of pipe stamp
    * can therefore land after the geometry that follows it has started: it
    * reads late, never early. */
   if (cmd->cur_batch) {
      uint64_t report = panvk_query_report_dev_addr(pool, query);
      if (panvk_query_write_pending(cmd, report))
         panvk_per_arch(cmd_close_batch)(cmd);
      else {
         panvk_defer_query_write(cmd, report, 0, report,
                                 MALI_WRITE_VALUE_TYPE_SYSTEM_TIMESTAMP);
         panvk_defer_query_write(cmd, panvk_query_available_dev_addr(pool, query),
                                 1, report, MALI_WRITE_VALUE_TYPE_IMMEDIATE_32);
         return;
      }
   }
   bool end_sync = false;

   bool had_batch;
   struct panvk_batch *batch = open_batch(cmd, &had_batch);
   had_batch |= end_sync;
   batch->needs_permon = true;
   batch->order |= PANVK_BATCH_FRAG_ORDERED;

   panvk_emit_write_job(cmd, batch, MALI_WRITE_VALUE_TYPE_SYSTEM_TIMESTAMP,
                        panvk_query_report_dev_addr(pool, query), 0);
   panvk_emit_write_job(cmd, batch, MALI_WRITE_VALUE_TYPE_IMMEDIATE_32,
                        panvk_query_available_dev_addr(pool, query), 1);

   close_batch(cmd, had_batch);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdBeginQueryIndexedEXT)(VkCommandBuffer commandBuffer,
                                        VkQueryPool queryPool, uint32_t query,
                                        VkQueryControlFlags flags,
                                        uint32_t index)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmd, commandBuffer);
   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);

   /* Transform feedback stream query: a zeroed pair of totals the capture scans of this stream
    * add to (panlib_xfb_scan), copied into the report at the end. */
   if (pool->vk.query_type == VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT) {
      struct pan_ptr stats = panvk_cmd_alloc_dev_mem(cmd, desc, 16, 8);
      if (!stats.gpu)
         return;
      memset(stats.cpu, 0, 16);
      cmd->state.gfx.xfb.query_stats[index & 3] = stats.gpu;
      return;
   }

   /* Pipeline statistics are counted on the CPU and written at the end. */
   if (pool->vk.query_type == VK_QUERY_TYPE_PIPELINE_STATISTICS) {
      memset(&cmd->state.gfx.stats, 0, sizeof(cmd->state.gfx.stats));
      cmd->state.gfx.stats.active = true;
      return;
   }

   assert(index == 0);

   if (panvk_query_write_pending(cmd, panvk_query_report_dev_addr(pool, query)))
      panvk_per_arch(cmd_close_batch)(cmd);

   bool had_batch;
   struct panvk_batch *batch = open_batch(cmd, &had_batch);
   uint64_t report_addr = panvk_query_report_dev_addr(pool, query);

   switch (pool->vk.query_type) {
   case VK_QUERY_TYPE_OCCLUSION: {
      cmd->state.gfx.occlusion_query.ptr = report_addr;
      cmd->state.gfx.occlusion_query.mode = flags & VK_QUERY_CONTROL_PRECISE_BIT
                                               ? MALI_OCCLUSION_MODE_COUNTER
                                               : MALI_OCCLUSION_MODE_PREDICATE;
      gfx_state_set_dirty(cmd, OQ);

      /* From the Vulkan spec:
       *
       *   "When an occlusion query begins, the count of passing samples
       *    always starts at zero."
       *
       */
      for (unsigned i = 0; i < pool->reports_per_query; i++) {
         panvk_emit_write_job(
            cmd, batch, MALI_WRITE_VALUE_TYPE_IMMEDIATE_64,
            report_addr + i * sizeof(struct panvk_query_report), 0);
      }
      break;
   }
   default:
      UNREACHABLE("Unsupported query type");
   }

   close_batch(cmd, had_batch);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdEndQueryIndexedEXT)(VkCommandBuffer commandBuffer,
                                      VkQueryPool queryPool, uint32_t query,
                                      uint32_t index)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmd, commandBuffer);
   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);

   const bool xfb = pool->vk.query_type == VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT;
   assert(xfb || index == 0);

   /* Occlusion/pipeline-statistics availability is deferred to batch close
    * instead of splitting the batch (see panvk_defer_query_write). The
    * stats report writes below are CPU-known constants, so they can ride
    * the open batch's vertex chain; only availability must wait for the
    * fragment atom. XFB keeps the old synchronizing path. */
   const bool defer = !xfb && cmd->cur_batch != NULL;
   bool end_sync = cmd->cur_batch != NULL && !defer;

   if (end_sync)
      panvk_per_arch(cmd_close_batch)(cmd);

   bool had_batch;
   struct panvk_batch *batch = open_batch(cmd, &had_batch);
   had_batch |= end_sync;

   /* The capture scans ran in earlier batches: copy their totals and set availability. */
   if (xfb) {
      const uint64_t stats = cmd->state.gfx.xfb.query_stats[index & 3];
      cmd->state.gfx.xfb.query_stats[index & 3] = 0;
      if (stats) {
         const struct panlib_xfb_query_end_args args = {
            .stats = stats,
            .report = panvk_query_report_dev_addr(pool, query),
            .available = panvk_query_available_dev_addr(pool, query),
         };
         struct panvk_precomp_ctx precomp_ctx = panvk_per_arch(precomp_cs)(cmd);
         panlib_xfb_query_end_struct(&precomp_ctx, panlib_1d(1), PANLIB_BARRIER_NONE, args);
      }
      close_batch(cmd, had_batch);
      return;
   }

   switch (pool->vk.query_type) {
   case VK_QUERY_TYPE_OCCLUSION: {
      cmd->state.gfx.occlusion_query.ptr = 0;
      cmd->state.gfx.occlusion_query.mode = MALI_OCCLUSION_MODE_DISABLED;
      gfx_state_set_dirty(cmd, OQ);
      break;
   }
   case VK_QUERY_TYPE_PIPELINE_STATISTICS: {
      uint64_t report = panvk_query_report_dev_addr(pool, query);
      u_foreach_bit(s, pool->vk.pipeline_statistics) {
         panvk_emit_write_job(cmd, batch, MALI_WRITE_VALUE_TYPE_IMMEDIATE_64, report,
                              s < PANVK_PIPELINE_STAT_COUNT ? cmd->state.gfx.stats.counts[s] : 0);
         report += sizeof(struct panvk_query_report);
      }
      cmd->state.gfx.stats.active = false;
      break;
   }
   default:
      UNREACHABLE("Unsupported query type");
   }

   uint64_t available_addr = panvk_query_available_dev_addr(pool, query);
   if (defer) {
      panvk_defer_query_write(cmd, available_addr, 1,
                              panvk_query_report_dev_addr(pool, query),
                              MALI_WRITE_VALUE_TYPE_IMMEDIATE_32);
   } else {
      panvk_emit_write_job(cmd, batch, MALI_WRITE_VALUE_TYPE_IMMEDIATE_32,
                           available_addr, 1);
   }

   close_batch(cmd, had_batch);
}

static void
panvk_meta_copy_query_pool_results(struct panvk_cmd_buffer *cmd,
                                   struct panvk_query_pool *pool,
                                   uint32_t first_query, uint32_t query_count,
                                   uint64_t dst_addr, uint64_t dst_stride,
                                   VkQueryResultFlags flags)
{
   const struct panlib_copy_query_result_args push = {
      .pool_addr = panvk_priv_mem_dev_addr(pool->mem),
      .available_addr = panvk_priv_mem_dev_addr(pool->available_mem),
      .query_stride = pool->query_stride,
      .first_query = first_query,
      .query_count = query_count,
      .dst_addr = dst_addr,
      .dst_stride = dst_stride,
      .query_type = pool->vk.query_type,
      .flags = flags,
      .report_count = pool->reports_per_query,
   };

   bool had_batch;
   open_batch(cmd, &had_batch);
   struct panvk_precomp_ctx precomp_ctx = panvk_per_arch(precomp_cs)(cmd);
   panlib_copy_query_result_struct(&precomp_ctx, panlib_1d(query_count),
                                   PANLIB_BARRIER_NONE, push);
   close_batch(cmd, had_batch);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdCopyQueryPoolResults)(
   VkCommandBuffer commandBuffer, VkQueryPool queryPool, uint32_t firstQuery,
   uint32_t queryCount, VkBuffer dstBuffer, VkDeviceSize dstOffset,
   VkDeviceSize stride, VkQueryResultFlags flags)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmd, commandBuffer);
   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);
   VK_FROM_HANDLE(panvk_buffer, dst_buffer, dstBuffer);

   /* The copy must observe finished results: flush deferred availability
    * (and, with WAIT, the fragment work itself) by closing the batch.
    * This used to call the no-op close_batch() helper by mistake. */
   if (cmd->cur_batch != NULL) {
      bool pending = flags & VK_QUERY_RESULT_WAIT_BIT;
      for (uint32_t i = 0; !pending && i < queryCount; i++)
         pending = panvk_query_write_pending(
            cmd, panvk_query_report_dev_addr(pool, firstQuery + i));
      if (pending)
         panvk_per_arch(cmd_close_batch)(cmd);
   }

   uint64_t dst_addr = panvk_buffer_gpu_ptr(dst_buffer, dstOffset);
   panvk_meta_copy_query_pool_results(cmd, pool, firstQuery, queryCount,
                                      dst_addr, stride, flags);
}
